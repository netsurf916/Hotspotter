/**
    profile_service.c : Hotspotter user network profile service
    Description: Stores user-added network mappings and credentials as JSON in internal LittleFS.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "profile_service.h"

#include "services/storage/persistent_store.h"

#include "cJSON.h"
#include "esp_log.h"
#include "esp_random.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PROFILE_STORE_KEY "profiles/networks"
#define PROFILE_QUARANTINE_KEY "profiles/networks.corrupt"
#define PROFILE_SCHEMA_VERSION 2
#define PROFILE_MAX_COUNT 32U

static hotspotter_network_profile_t profiles[ PROFILE_MAX_COUNT ];
static size_t profile_count;
static bool migration_needed;
static const char *TAG = "profile_service";

static bool profile_matches( const hotspotter_network_profile_t *a_profile,
                             const char *a_ssid,
                             wifi_auth_mode_t a_auth_mode )
{
    return NULL != a_profile && NULL != a_ssid && a_profile->auth_mode == a_auth_mode &&
           0 == strcmp( a_profile->ssid, a_ssid );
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
        if( NULL == item )
        {
            cJSON_Delete( root );
            return ESP_ERR_NO_MEM;
        }

        cJSON_AddStringToObject( item, "id", profile->id );
        cJSON_AddStringToObject( item, "ssid", profile->ssid );
        cJSON_AddNumberToObject( item, "auth", profile->auth_mode );
        cJSON_AddBoolToObject( item, "user_added", profile->user_added );

        cJSON *credentials = cJSON_CreateArray();
        if( NULL == credentials )
        {
            cJSON_Delete( root );
            return ESP_ERR_NO_MEM;
        }
        cJSON_AddItemToObject( item, "credentials", credentials );
        for( size_t credential_index = 0U; credential_index < profile->credential_count;
             ++credential_index )
        {
            const hotspotter_network_credential_t *credential =
                &profile->credentials[ credential_index ];
            cJSON *credential_item = cJSON_CreateObject();
            if( NULL == credential_item )
            {
                cJSON_Delete( root );
                return ESP_ERR_NO_MEM;
            }
            cJSON_AddStringToObject( credential_item, "id", credential->id );
            cJSON_AddStringToObject( credential_item, "password", credential->password );
            cJSON_AddItemToArray( credentials, credential_item );
        }

        cJSON_AddItemToArray( array, item );
    }

    char *serialized = cJSON_PrintUnformatted( root );
    cJSON_Delete( root );
    if( NULL == serialized )
        return ESP_ERR_NO_MEM;

    const size_t length = strlen( serialized );
    const esp_err_t result = system_store_write( PROFILE_STORE_KEY, serialized, length );
    cJSON_free( serialized );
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
    const cJSON *version =
        NULL != root ? cJSON_GetObjectItemCaseSensitive( root, "version" ) : NULL;
    const cJSON *array =
        NULL != root ? cJSON_GetObjectItemCaseSensitive( root, "profiles" ) : NULL;
    if( NULL == root || !cJSON_IsNumber( version ) ||
        ( 1 != version->valueint && PROFILE_SCHEMA_VERSION != version->valueint ) ||
        !cJSON_IsArray( array ) )
    {
        const esp_err_t quarantine =
            system_store_write( PROFILE_QUARANTINE_KEY, serialized, length );
        ESP_LOGE( TAG,
                  "stored network profiles unreadable; starting empty (copy %s: %s)",
                  ESP_OK == quarantine ? "preserved" : "not preserved",
                  esp_err_to_name( quarantine ) );
        cJSON_Delete( root );
        free( serialized );
        return ESP_ERR_INVALID_RESPONSE;
    }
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
        const cJSON *user_added = cJSON_GetObjectItemCaseSensitive( item, "user_added" );

        if( !cJSON_IsString( id ) || NULL == id->valuestring || !cJSON_IsString( ssid ) ||
            NULL == ssid->valuestring || !cJSON_IsNumber( auth ) )
            continue;

        hotspotter_network_profile_t *profile = &profiles[ profile_count ];
        memset( profile, 0, sizeof( *profile ) );
        snprintf( profile->id, sizeof( profile->id ), "%s", id->valuestring );
        snprintf( profile->ssid, sizeof( profile->ssid ), "%s", ssid->valuestring );
        profile->auth_mode = (wifi_auth_mode_t)auth->valueint;
        profile->user_added = cJSON_IsTrue( user_added );

        if( 1 == version->valueint )
        {
            const cJSON *password = cJSON_GetObjectItemCaseSensitive( item, "password" );
            if( cJSON_IsString( password ) && NULL != password->valuestring )
            {
                hotspotter_network_credential_t *credential = &profile->credentials[ 0 ];
                snprintf( credential->id,
                          sizeof( credential->id ),
                          "cred-%08lx%08lx",
                          (unsigned long)esp_random(),
                          (unsigned long)esp_random() );
                snprintf( credential->password,
                          sizeof( credential->password ),
                          "%s",
                          password->valuestring );
                profile->credential_count = 1U;
                migration_needed = true;
            }
        }
        else
        {
            const cJSON *credentials = cJSON_GetObjectItemCaseSensitive( item, "credentials" );
            if( cJSON_IsArray( credentials ) )
            {
                const cJSON *credential_item = NULL;
                cJSON_ArrayForEach( credential_item, credentials )
                {
                    if( profile->credential_count >= HOTSPOTTER_PROFILE_CREDENTIAL_MAX_COUNT )
                        break;
                    const cJSON *credential_id =
                        cJSON_GetObjectItemCaseSensitive( credential_item, "id" );
                    const cJSON *password =
                        cJSON_GetObjectItemCaseSensitive( credential_item, "password" );
                    if( !cJSON_IsString( credential_id ) || NULL == credential_id->valuestring ||
                        !cJSON_IsString( password ) || NULL == password->valuestring )
                        continue;

                    hotspotter_network_credential_t *credential =
                        &profile->credentials[ profile->credential_count++ ];
                    snprintf( credential->id,
                              sizeof( credential->id ),
                              "%s",
                              credential_id->valuestring );
                    snprintf( credential->password,
                              sizeof( credential->password ),
                              "%s",
                              password->valuestring );
                }
            }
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
    memset( profiles, 0, sizeof( profiles ) );
    profile_count = 0U;
    migration_needed = false;
    esp_err_t result = load_profiles();
    if( ESP_OK != result )
    {
        ESP_LOGE( TAG, "network profiles unavailable: %s", esp_err_to_name( result ) );
        memset( profiles, 0, sizeof( profiles ) );
        profile_count = 0U;
        return ESP_OK;
    }

    if( migration_needed )
    {
        result = persist_profiles();
        if( ESP_OK != result )
            ESP_LOGE( TAG, "failed to persist migrated network profiles: %s", esp_err_to_name( result ) );
    }
    return ESP_OK;
}

esp_err_t profile_service_save_credential( const char *a_ssid,
                                           wifi_auth_mode_t a_auth_mode,
                                           const char *a_password,
                                           const hotspotter_network_profile_t **a_profile,
                                           const hotspotter_network_credential_t **a_credential )
{
    if( NULL == a_ssid || '\0' == a_ssid[ 0 ] || NULL == a_password )
        return ESP_ERR_INVALID_ARG;

    const size_t ssid_length = strnlen( a_ssid, HOTSPOTTER_PROFILE_SSID_MAX_LENGTH + 1U );
    const size_t password_length =
        strnlen( a_password, HOTSPOTTER_PROFILE_PASSWORD_MAX_LENGTH + 1U );
    if( ssid_length > HOTSPOTTER_PROFILE_SSID_MAX_LENGTH ||
        password_length > HOTSPOTTER_PROFILE_PASSWORD_MAX_LENGTH )
        return ESP_ERR_INVALID_SIZE;

    hotspotter_network_profile_t *target = NULL;
    bool target_created = false;
    hotspotter_network_profile_t previous_target = { 0 };
    for( size_t index = 0U; index < profile_count; ++index )
    {
        if( profile_matches( &profiles[ index ], a_ssid, a_auth_mode ) )
        {
            target = &profiles[ index ];
            break;
        }
    }

    if( NULL == target )
    {
        if( profile_count >= PROFILE_MAX_COUNT )
            return ESP_ERR_NO_MEM;
        target = &profiles[ profile_count++ ];
        target_created = true;
        memset( target, 0, sizeof( *target ) );
        generate_profile_id( target->id );
        snprintf( target->ssid, sizeof( target->ssid ), "%s", a_ssid );
        target->auth_mode = a_auth_mode;
        target->user_added = true;
    }
    else
        previous_target = *target;

    hotspotter_network_credential_t *credential = NULL;
    for( size_t index = 0U; index < target->credential_count; ++index )
    {
        if( 0 == strcmp( target->credentials[ index ].password, a_password ) )
        {
            credential = &target->credentials[ index ];
            break;
        }
    }

    if( NULL == credential )
    {
        if( target->credential_count >= HOTSPOTTER_PROFILE_CREDENTIAL_MAX_COUNT )
            return ESP_ERR_NO_MEM;

        credential = &target->credentials[ target->credential_count++ ];
        memset( credential, 0, sizeof( *credential ) );
        (void)snprintf( credential->id,
                        sizeof( credential->id ),
                        "cred-%08lx%08lx",
                        (unsigned long)esp_random(),
                        (unsigned long)esp_random() );
        snprintf( credential->password, sizeof( credential->password ), "%s", a_password );
    }

    const esp_err_t result = persist_profiles();
    if( ESP_OK != result )
    {
        if( target_created )
        {
            --profile_count;
            memset( &profiles[ profile_count ], 0, sizeof( profiles[ profile_count ] ) );
        }
        else
            *target = previous_target;
        return result;
    }

    if( NULL != a_profile )
        *a_profile = target;
    if( NULL != a_credential )
        *a_credential = credential;
    return ESP_OK;
}

esp_err_t profile_service_save( const char *a_ssid,
                                wifi_auth_mode_t a_auth_mode,
                                const char *a_password,
                                const hotspotter_network_profile_t **a_profile )
{
    return profile_service_save_credential( a_ssid, a_auth_mode, a_password, a_profile, NULL );
}

const hotspotter_network_profile_t *profile_service_find( const char *a_ssid,
                                                          wifi_auth_mode_t a_auth_mode )
{
    if( NULL == a_ssid )
        return NULL;

    for( size_t index = 0U; index < profile_count; ++index )
        if( profile_matches( &profiles[ index ], a_ssid, a_auth_mode ) )
            return &profiles[ index ];

    return NULL;
}

const hotspotter_network_profile_t *profile_service_get( const char *a_profile_id )
{
    if( NULL == a_profile_id )
        return NULL;

    for( size_t index = 0U; index < profile_count; ++index )
        if( 0 == strcmp( profiles[ index ].id, a_profile_id ) )
            return &profiles[ index ];

    return NULL;
}

const hotspotter_network_credential_t *
profile_service_credential_at( const hotspotter_network_profile_t *a_profile, size_t a_index )
{
    if( NULL == a_profile || a_index >= a_profile->credential_count )
        return NULL;
    return &a_profile->credentials[ a_index ];
}

const hotspotter_network_credential_t *
profile_service_credential_find( const hotspotter_network_profile_t *a_profile,
                                 const char *a_credential_id )
{
    if( NULL == a_profile || NULL == a_credential_id )
        return NULL;

    for( size_t index = 0U; index < a_profile->credential_count; ++index )
        if( 0 == strcmp( a_profile->credentials[ index ].id, a_credential_id ) )
            return &a_profile->credentials[ index ];
    return NULL;
}

esp_err_t profile_service_remove( const char *a_profile_id )
{
    if( NULL == a_profile_id )
        return ESP_ERR_INVALID_ARG;

    for( size_t index = 0U; index < profile_count; ++index )
    {
        if( 0 != strcmp( profiles[ index ].id, a_profile_id ) )
            continue;

        for( size_t move = index + 1U; move < profile_count; ++move )
            profiles[ move - 1U ] = profiles[ move ];
        --profile_count;
        memset( &profiles[ profile_count ], 0, sizeof( profiles[ profile_count ] ) );
        return persist_profiles();
    }

    return ESP_ERR_NOT_FOUND;
}

size_t profile_service_count( void )
{
    return profile_count;
}
