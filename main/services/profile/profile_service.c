/**
    profile_service.c : Hotspotter saved network profiles
    Description: Stores saved passwords and their learned access points as JSON in internal
                 LittleFS. Schema 2 adds the minimum security and learned BSSIDs; a schema 1
                 record is read and upgraded with no learned access points.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "profile_service.h"

#include "services/storage/persistent_store.h"

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PROFILE_STORE_KEY "profiles/networks"
#define PROFILE_QUARANTINE_KEY "profiles/networks.corrupt"
#define PROFILE_SCHEMA_VERSION 2
#define PROFILE_MAX_COUNT 32U

/* Profiles hold secrets; keep them out of internal RAM dumps' hot paths, in PSRAM. */
static hotspotter_network_profile_t *profiles;
static size_t profile_count;
static uint32_t generation;
static const char *TAG = "profile_service";

static void wipe( void *a_data, size_t a_length )
{
    volatile uint8_t *bytes = (volatile uint8_t *)a_data;
    while( a_length-- > 0U )
        *bytes++ = 0U;
}

profile_security_t profile_service_security( wifi_auth_mode_t a_auth_mode )
{
    switch( a_auth_mode )
    {
        case WIFI_AUTH_OPEN:
        case WIFI_AUTH_OWE:
            return PROFILE_SECURITY_NONE;
        case WIFI_AUTH_WEP:
            return PROFILE_SECURITY_WEP;
        case WIFI_AUTH_WPA_PSK:
        case WIFI_AUTH_WPA_WPA2_PSK:
            return PROFILE_SECURITY_WPA;
        case WIFI_AUTH_WPA2_PSK:
        case WIFI_AUTH_WPA2_WPA3_PSK:
            return PROFILE_SECURITY_WPA2;
        case WIFI_AUTH_WPA3_PSK:
            return PROFILE_SECURITY_WPA3;
        default:
            return PROFILE_SECURITY_UNSUPPORTED;
    }
}

const char *profile_service_security_label( profile_security_t a_security )
{
    switch( a_security )
    {
        case PROFILE_SECURITY_NONE:
            return "Open";
        case PROFILE_SECURITY_WEP:
            return "WEP";
        case PROFILE_SECURITY_WPA:
            return "WPA";
        case PROFILE_SECURITY_WPA2:
            return "WPA2";
        case PROFILE_SECURITY_WPA3:
            return "WPA3";
        case PROFILE_SECURITY_UNSUPPORTED:
        default:
            return "Unsupported";
    }
}

bool profile_service_compatible( const hotspotter_network_profile_t *a_profile,
                                 const char *a_ssid,
                                 wifi_auth_mode_t a_auth_mode )
{
    if( NULL == a_profile || NULL == a_ssid || 0 != strcmp( a_profile->ssid, a_ssid ) )
        return false;
    const profile_security_t security = profile_service_security( a_auth_mode );
    if( PROFILE_SECURITY_NONE == security || PROFILE_SECURITY_UNSUPPORTED == security )
        return false;
    /* A WEP key is not a WPA passphrase: WEP profiles serve WEP networks only. */
    if( PROFILE_SECURITY_WEP == a_profile->min_security || PROFILE_SECURITY_WEP == security )
        return a_profile->min_security == security;
    return security >= a_profile->min_security;
}

static bool parse_bssid( const char *a_text, uint8_t a_bssid[ 6 ] )
{
    if( NULL == a_text || 12U != strlen( a_text ) )
        return false;
    for( size_t index = 0U; index < 6U; ++index )
    {
        unsigned value = 0U;
        if( 1 != sscanf( &a_text[ index * 2U ], "%2x", &value ) )
            return false;
        a_bssid[ index ] = (uint8_t)value;
    }
    return true;
}

static esp_err_t persist_profiles( void )
{
    cJSON *root = cJSON_CreateObject();
    cJSON *array = cJSON_CreateArray();
    if( NULL == root || NULL == array )
    {
        cJSON_Delete( root );
        cJSON_Delete( array );
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddNumberToObject( root, "version", PROFILE_SCHEMA_VERSION );
    cJSON_AddItemToObject( root, "profiles", array );
    for( size_t index = 0U; index < profile_count; ++index )
    {
        const hotspotter_network_profile_t *profile = &profiles[ index ];
        cJSON *item = cJSON_CreateObject();
        cJSON *bssids = cJSON_CreateArray();
        if( NULL == item || NULL == bssids )
        {
            cJSON_Delete( item );
            cJSON_Delete( bssids );
            cJSON_Delete( root );
            return ESP_ERR_NO_MEM;
        }
        cJSON_AddStringToObject( item, "id", profile->id );
        cJSON_AddStringToObject( item, "ssid", profile->ssid );
        cJSON_AddNumberToObject( item, "auth", profile->auth_mode );
        cJSON_AddNumberToObject( item, "min_security", profile->min_security );
        cJSON_AddStringToObject( item, "password", profile->password );
        cJSON_AddBoolToObject( item, "user_added", profile->user_added );
        for( size_t bssid = 0U; bssid < profile->bssid_count; ++bssid )
        {
            char text[ 13 ];
            const uint8_t *mac = profile->bssids[ bssid ];
            snprintf( text,
                      sizeof( text ),
                      "%02X%02X%02X%02X%02X%02X",
                      mac[ 0 ],
                      mac[ 1 ],
                      mac[ 2 ],
                      mac[ 3 ],
                      mac[ 4 ],
                      mac[ 5 ] );
            cJSON_AddItemToArray( bssids, cJSON_CreateString( text ) );
        }
        cJSON_AddItemToObject( item, "bssids", bssids );
        cJSON_AddItemToArray( array, item );
    }
    char *serialized = cJSON_PrintUnformatted( root );
    cJSON_Delete( root );
    if( NULL == serialized )
        return ESP_ERR_NO_MEM;
    const size_t length = strlen( serialized );
    const esp_err_t result = system_store_write( PROFILE_STORE_KEY, serialized, length );
    wipe( serialized, length );
    cJSON_free( serialized );
    ++generation;
    return result;
}

static esp_err_t load_profiles( void )
{
    size_t length = 0U;
    esp_err_t result = system_store_read( PROFILE_STORE_KEY, NULL, 0U, &length );
    if( ESP_ERR_NOT_FOUND == result )
        return ESP_OK;
    if( ESP_OK != result )
        return result;
    char *serialized = malloc( length + 1U );
    if( NULL == serialized )
        return ESP_ERR_NO_MEM;
    result = system_store_read( PROFILE_STORE_KEY, serialized, length, &length );
    if( ESP_OK != result )
    {
        free( serialized );
        return result;
    }
    serialized[ length ] = '\0';
    cJSON *root = cJSON_ParseWithLength( serialized, length );
    const cJSON *version = cJSON_GetObjectItemCaseSensitive( root, "version" );
    const cJSON *array = cJSON_GetObjectItemCaseSensitive( root, "profiles" );
    if( NULL == root || !cJSON_IsNumber( version ) || version->valueint < 1 ||
        version->valueint > PROFILE_SCHEMA_VERSION || !cJSON_IsArray( array ) )
    {
        /*
         * Preserve the unreadable record for later inspection or recovery before the
         * next save overwrites it, then continue with no profiles instead of failing boot.
         */
        const esp_err_t quarantine =
            system_store_write( PROFILE_QUARANTINE_KEY, serialized, length );
        ESP_LOGE( TAG,
                  "stored network profiles unreadable; starting empty (copy %s: %s)",
                  ESP_OK == quarantine ? "preserved" : "not preserved",
                  esp_err_to_name( quarantine ) );
        cJSON_Delete( root );
        wipe( serialized, length );
        free( serialized );
        return ESP_ERR_INVALID_RESPONSE;
    }
    wipe( serialized, length );
    free( serialized );
    profile_count = 0U;
    const cJSON *item = NULL;
    cJSON_ArrayForEach( item, array )
    {
        if( profile_count >= PROFILE_MAX_COUNT )
            break;
        const cJSON *id = cJSON_GetObjectItemCaseSensitive( item, "id" );
        const cJSON *ssid = cJSON_GetObjectItemCaseSensitive( item, "ssid" );
        const cJSON *auth = cJSON_GetObjectItemCaseSensitive( item, "auth" );
        const cJSON *password = cJSON_GetObjectItemCaseSensitive( item, "password" );
        const cJSON *user_added = cJSON_GetObjectItemCaseSensitive( item, "user_added" );
        const cJSON *min_security = cJSON_GetObjectItemCaseSensitive( item, "min_security" );
        const cJSON *bssids = cJSON_GetObjectItemCaseSensitive( item, "bssids" );
        if( !cJSON_IsString( id ) || NULL == id->valuestring || !cJSON_IsString( ssid ) ||
            NULL == ssid->valuestring || !cJSON_IsNumber( auth ) || !cJSON_IsString( password ) ||
            NULL == password->valuestring )
            continue;
        hotspotter_network_profile_t *profile = &profiles[ profile_count ];
        memset( profile, 0, sizeof( *profile ) );
        snprintf( profile->id, sizeof( profile->id ), "%s", id->valuestring );
        snprintf( profile->ssid, sizeof( profile->ssid ), "%s", ssid->valuestring );
        profile->auth_mode = (wifi_auth_mode_t)auth->valueint;
        profile->min_security = cJSON_IsNumber( min_security )
                                    ? (profile_security_t)min_security->valueint
                                    : profile_service_security( profile->auth_mode );
        snprintf( profile->password, sizeof( profile->password ), "%s", password->valuestring );
        profile->user_added = cJSON_IsTrue( user_added );
        const cJSON *bssid = NULL;
        cJSON_ArrayForEach( bssid, bssids )
        {
            if( profile->bssid_count >= HOTSPOTTER_PROFILE_BSSID_MAX || !cJSON_IsString( bssid ) )
                continue;
            if( parse_bssid( bssid->valuestring, profile->bssids[ profile->bssid_count ] ) )
                ++profile->bssid_count;
        }
        ++profile_count;
    }
    cJSON_Delete( root );
    return ESP_OK;
}

static void generate_profile_id( char a_id[ HOTSPOTTER_PROFILE_ID_MAX_LENGTH + 1U ] )
{
    (void)snprintf( a_id,
                    HOTSPOTTER_PROFILE_ID_MAX_LENGTH + 1U,
                    "net-%08lx%08lx",
                    (unsigned long)esp_random(),
                    (unsigned long)esp_random() );
}

esp_err_t profile_service_init( void )
{
    if( NULL == profiles )
        profiles = heap_caps_calloc(
            PROFILE_MAX_COUNT, sizeof( *profiles ), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
    if( NULL == profiles )
        return ESP_ERR_NO_MEM;
    profile_count = 0U;
    /*
     * Profiles are optional user data. A missing, unreadable, or incompatible record must
     * never stop boot (platform_init treats a failure here as fatal), so degrade to an
     * empty profile set and report the problem.
     */
    const esp_err_t result = load_profiles();
    if( ESP_OK != result )
    {
        ESP_LOGE( TAG, "network profiles unavailable: %s", esp_err_to_name( result ) );
        wipe( profiles, PROFILE_MAX_COUNT * sizeof( *profiles ) );
        profile_count = 0U;
    }
    ++generation;
    return ESP_OK;
}

static hotspotter_network_profile_t *find_mutable( const char *a_profile_id )
{
    if( NULL == a_profile_id )
        return NULL;
    for( size_t index = 0U; index < profile_count; ++index )
        if( 0 == strcmp( profiles[ index ].id, a_profile_id ) )
            return &profiles[ index ];
    return NULL;
}

static esp_err_t
validate( const char *a_ssid, wifi_auth_mode_t a_auth_mode, const char *a_password )
{
    if( NULL == a_ssid || '\0' == a_ssid[ 0 ] || NULL == a_password )
        return ESP_ERR_INVALID_ARG;
    const profile_security_t security = profile_service_security( a_auth_mode );
    if( PROFILE_SECURITY_NONE == security || PROFILE_SECURITY_UNSUPPORTED == security )
        return ESP_ERR_NOT_SUPPORTED;
    if( strnlen( a_ssid, HOTSPOTTER_PROFILE_SSID_MAX_LENGTH + 1U ) >
            HOTSPOTTER_PROFILE_SSID_MAX_LENGTH ||
        strnlen( a_password, HOTSPOTTER_PROFILE_PASSWORD_MAX_LENGTH + 1U ) >
            HOTSPOTTER_PROFILE_PASSWORD_MAX_LENGTH )
        return ESP_ERR_INVALID_SIZE;
    return ESP_OK;
}

esp_err_t profile_service_create( const char *a_ssid,
                                  wifi_auth_mode_t a_auth_mode,
                                  const char *a_password,
                                  const hotspotter_network_profile_t **a_profile )
{
    esp_err_t result = validate( a_ssid, a_auth_mode, a_password );
    if( ESP_OK != result )
        return result;
    if( profile_count >= PROFILE_MAX_COUNT )
        return ESP_ERR_NO_MEM;
    hotspotter_network_profile_t *target = &profiles[ profile_count++ ];
    memset( target, 0, sizeof( *target ) );
    generate_profile_id( target->id );
    snprintf( target->ssid, sizeof( target->ssid ), "%s", a_ssid );
    target->auth_mode = a_auth_mode;
    target->min_security = profile_service_security( a_auth_mode );
    snprintf( target->password, sizeof( target->password ), "%s", a_password );
    target->user_added = true;
    result = persist_profiles();
    if( ESP_OK != result )
    {
        wipe( target, sizeof( *target ) );
        --profile_count;
        return result;
    }
    if( NULL != a_profile )
        *a_profile = target;
    return ESP_OK;
}

esp_err_t profile_service_set_password( const char *a_profile_id, const char *a_password )
{
    hotspotter_network_profile_t *profile = find_mutable( a_profile_id );
    if( NULL == profile )
        return ESP_ERR_NOT_FOUND;
    const esp_err_t valid = validate( profile->ssid, profile->auth_mode, a_password );
    if( ESP_OK != valid )
        return valid;
    char previous[ HOTSPOTTER_PROFILE_PASSWORD_MAX_LENGTH + 1U ];
    memcpy( previous, profile->password, sizeof( previous ) );
    snprintf( profile->password, sizeof( profile->password ), "%s", a_password );
    const esp_err_t result = persist_profiles();
    if( ESP_OK != result )
        memcpy( profile->password, previous, sizeof( previous ) );
    wipe( previous, sizeof( previous ) );
    return result;
}

esp_err_t profile_service_save( const char *a_ssid,
                                wifi_auth_mode_t a_auth_mode,
                                const char *a_password,
                                const hotspotter_network_profile_t **a_profile )
{
    const esp_err_t valid = validate( a_ssid, a_auth_mode, a_password );
    if( ESP_OK != valid )
        return valid;
    if( 1U == profile_service_count_for( a_ssid, a_auth_mode ) )
    {
        const hotspotter_network_profile_t *existing = profile_service_find( a_ssid, a_auth_mode );
        const esp_err_t result = profile_service_set_password( existing->id, a_password );
        if( ESP_OK == result && NULL != a_profile )
            *a_profile = existing;
        return result;
    }
    return profile_service_create( a_ssid, a_auth_mode, a_password, a_profile );
}

esp_err_t profile_service_learn( const char *a_profile_id, const uint8_t a_bssid[ 6 ] )
{
    hotspotter_network_profile_t *profile = find_mutable( a_profile_id );
    if( NULL == profile || NULL == a_bssid )
        return ESP_ERR_NOT_FOUND;
    bool changed = false;
    for( size_t index = 0U; index < profile_count; ++index )
    {
        hotspotter_network_profile_t *other = &profiles[ index ];
        for( size_t bssid = 0U; bssid < other->bssid_count; ++bssid )
        {
            if( 0 != memcmp( other->bssids[ bssid ], a_bssid, 6U ) )
                continue;
            if( other == profile )
            {
                /* Already known: move it to the newest position. */
                if( bssid + 1U == other->bssid_count )
                    return ESP_OK;
                memmove( other->bssids[ bssid ],
                         other->bssids[ bssid + 1U ],
                         ( other->bssid_count - bssid - 1U ) * 6U );
                --other->bssid_count;
            }
            else
            {
                memmove( other->bssids[ bssid ],
                         other->bssids[ bssid + 1U ],
                         ( other->bssid_count - bssid - 1U ) * 6U );
                --other->bssid_count;
                changed = true;
            }
            break;
        }
    }
    if( profile->bssid_count >= HOTSPOTTER_PROFILE_BSSID_MAX )
    {
        memmove( profile->bssids[ 0 ],
                 profile->bssids[ 1 ],
                 ( HOTSPOTTER_PROFILE_BSSID_MAX - 1U ) * 6U );
        profile->bssid_count = HOTSPOTTER_PROFILE_BSSID_MAX - 1U;
    }
    memcpy( profile->bssids[ profile->bssid_count++ ], a_bssid, 6U );
    (void)changed;
    return persist_profiles();
}

const hotspotter_network_profile_t *profile_service_for_bssid( const uint8_t a_bssid[ 6 ],
                                                               const char *a_ssid,
                                                               wifi_auth_mode_t a_auth_mode )
{
    if( NULL == a_bssid )
        return NULL;
    for( size_t index = 0U; index < profile_count; ++index )
    {
        const hotspotter_network_profile_t *profile = &profiles[ index ];
        if( !profile_service_compatible( profile, a_ssid, a_auth_mode ) )
            continue;
        for( size_t bssid = 0U; bssid < profile->bssid_count; ++bssid )
            if( 0 == memcmp( profile->bssids[ bssid ], a_bssid, 6U ) )
                return profile;
    }
    return NULL;
}

const hotspotter_network_profile_t *profile_service_find( const char *a_ssid,
                                                          wifi_auth_mode_t a_auth_mode )
{
    for( size_t index = 0U; index < profile_count; ++index )
        if( profile_service_compatible( &profiles[ index ], a_ssid, a_auth_mode ) )
            return &profiles[ index ];
    return NULL;
}

size_t profile_service_count_for( const char *a_ssid, wifi_auth_mode_t a_auth_mode )
{
    size_t count = 0U;
    for( size_t index = 0U; index < profile_count; ++index )
        if( profile_service_compatible( &profiles[ index ], a_ssid, a_auth_mode ) )
            ++count;
    return count;
}

const hotspotter_network_profile_t *profile_service_get( const char *a_profile_id )
{
    return find_mutable( a_profile_id );
}

esp_err_t profile_service_remove( const char *a_profile_id )
{
    if( NULL == a_profile_id )
        return ESP_ERR_INVALID_ARG;
    for( size_t index = 0U; index < profile_count; ++index )
    {
        if( 0 != strcmp( profiles[ index ].id, a_profile_id ) )
            continue;
        hotspotter_network_profile_t removed = profiles[ index ];
        for( size_t move = index + 1U; move < profile_count; ++move )
            profiles[ move - 1U ] = profiles[ move ];
        --profile_count;
        wipe( &profiles[ profile_count ], sizeof( profiles[ profile_count ] ) );
        const esp_err_t result = persist_profiles();
        if( ESP_OK != result )
        {
            /* Keep memory consistent with what is actually stored. */
            for( size_t move = profile_count; move > index; --move )
                profiles[ move ] = profiles[ move - 1U ];
            profiles[ index ] = removed;
            ++profile_count;
        }
        wipe( &removed, sizeof( removed ) );
        return result;
    }
    return ESP_ERR_NOT_FOUND;
}

size_t profile_service_count( void )
{
    return profile_count;
}

const hotspotter_network_profile_t *profile_service_at( size_t a_index )
{
    return a_index < profile_count ? &profiles[ a_index ] : NULL;
}

uint32_t profile_service_generation( void )
{
    return generation;
}
