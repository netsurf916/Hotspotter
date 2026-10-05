/**
    characterization_history.c : Hotspotter characterization history persistence
    Description: Human-readable JSONL journal with a PSRAM-backed runtime index.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "characterization_history.h"

#include "services/memory/memory.h"
#include "services/storage/storage.h"
#include "services/storage/storage_internal.h"

#include "cJSON.h"
#include "esp_log.h"
#include "esp_timer.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define HISTORY_DIRECTORY STORAGE_MOUNT_POINT "/history"
#define HISTORY_JOURNAL_PATH HISTORY_DIRECTORY "/hotspotter.jsonl"
#define HISTORY_FORMAT_VERSION 1
#define HISTORY_INITIAL_CAPACITY 32U
#define HISTORY_LINE_MAX_LENGTH 1536U
#define HISTORY_OPEN_RETRY_INTERVAL_US 5000000LL

typedef struct
{
    characterization_history_entry_t entry;
    characterization_network_config_t network;
    bool network_valid;
    double latitude_sum;
    double longitude_sum;
    uint32_t geo_count;
} history_row_t;

static const char *TAG = "characterization_history";
static history_row_t *rows;
static size_t row_count;
static size_t row_capacity;
static bool initialized;
static bool loaded;
static bool available;
static int64_t last_open_attempt_us;
static esp_err_t last_open_error = ESP_OK;

static bool network_materially_changed( const characterization_network_config_t *a_left,
                                        const characterization_network_config_t *a_right )
{
    return a_left->netmask != a_right->netmask || a_left->gateway != a_right->gateway ||
           a_left->dns_main != a_right->dns_main || a_left->dns_backup != a_right->dns_backup ||
           a_left->dns_fallback != a_right->dns_fallback;
}

static bool ensure_row_capacity( size_t a_required )
{
    if( a_required <= row_capacity )
        return true;

    size_t capacity = 0U == row_capacity ? HISTORY_INITIAL_CAPACITY : row_capacity;
    while( capacity < a_required )
    {
        if( capacity > SIZE_MAX / 2U )
            return false;
        capacity *= 2U;
    }

    history_row_t *resized =
        memory_resize( MEMORY_OWNER_CHARACTERIZATION, rows, capacity, sizeof( *rows ) );
    if( NULL == resized )
        return false;

    if( capacity > row_capacity )
        memset( &resized[ row_capacity ], 0, ( capacity - row_capacity ) * sizeof( *rows ) );

    rows = resized;
    row_capacity = capacity;
    return true;
}

static history_row_t *find_row( const uint8_t a_bssid[ 6 ] )
{
    for( size_t index = 0U; index < row_count; ++index )
        if( 0 == memcmp( rows[ index ].entry.bssid, a_bssid, sizeof( rows[ index ].entry.bssid ) ) )
            return &rows[ index ];
    return NULL;
}

static history_row_t *find_or_add_row( const uint8_t a_bssid[ 6 ] )
{
    history_row_t *row = find_row( a_bssid );
    if( NULL != row )
        return row;

    if( !ensure_row_capacity( row_count + 1U ) )
        return NULL;

    row = &rows[ row_count++ ];
    memset( row, 0, sizeof( *row ) );
    memcpy( row->entry.bssid, a_bssid, sizeof( row->entry.bssid ) );
    return row;
}

static void apply_record( const uint8_t a_bssid[ 6 ],
                          const char *a_ssid,
                          wifi_auth_mode_t a_auth_mode,
                          uint8_t a_status,
                          int8_t a_rssi_dbm,
                          const characterization_network_config_t *a_network,
                          int64_t a_validated_at,
                          bool a_location_valid,
                          double a_latitude_deg,
                          double a_longitude_deg )
{
    history_row_t *row = find_or_add_row( a_bssid );
    if( NULL == row )
        return;

    const bool identity_changed =
        '\0' != row->entry.ssid[ 0 ] &&
        ( 0 != strcmp( row->entry.ssid, a_ssid ) || row->entry.auth_mode != a_auth_mode );
    const bool network_changed =
        row->network_valid && network_materially_changed( &row->network, a_network );

    if( identity_changed || network_changed )
    {
        row->entry.status = 0U;
        row->entry.validated_at = 0LL;
        row->entry.success_count = 0U;
        row->entry.rssi_last = 0;
        row->latitude_sum = 0.0;
        row->longitude_sum = 0.0;
        row->geo_count = 0U;
        row->entry.location_valid = false;
        row->entry.centroid_latitude_deg = 0.0;
        row->entry.centroid_longitude_deg = 0.0;
    }

    /*
     * A check that could not read the gateway MAC keeps the previously recorded MAC for the
     * same gateway; the MAC is grouping evidence only and never starts a new epoch.
     */
    const bool keep_gateway_mac = !identity_changed && !network_changed && row->network_valid &&
                                  !a_network->gateway_mac_valid && row->network.gateway_mac_valid &&
                                  row->network.gateway == a_network->gateway;
    uint8_t kept_gateway_mac[ 6 ];
    memcpy( kept_gateway_mac, row->network.gateway_mac, sizeof( kept_gateway_mac ) );

    snprintf( row->entry.ssid, sizeof( row->entry.ssid ), "%s", a_ssid );
    row->entry.auth_mode = a_auth_mode;
    row->network = *a_network;
    if( keep_gateway_mac )
    {
        row->network.gateway_mac_valid = true;
        memcpy( row->network.gateway_mac, kept_gateway_mac, sizeof( kept_gateway_mac ) );
    }
    row->network_valid = true;
    characterization_history_network_evidence( &row->network, &row->entry.evidence );
    row->entry.status = a_status;
    row->entry.validated_at = a_validated_at;
    row->entry.last_seen = a_validated_at;
    ++row->entry.success_count;
    row->entry.rssi_last = a_rssi_dbm;
    snprintf( row->entry.public_ip, sizeof( row->entry.public_ip ), "%s", a_network->public_ip );
    snprintf( row->entry.cloudflare_colo,
              sizeof( row->entry.cloudflare_colo ),
              "%s",
              a_network->cloudflare_colo );

    if( a_location_valid )
    {
        row->latitude_sum += a_latitude_deg;
        row->longitude_sum += a_longitude_deg;
        ++row->geo_count;
        row->entry.location_valid = true;
        row->entry.centroid_latitude_deg = row->latitude_sum / row->geo_count;
        row->entry.centroid_longitude_deg = row->longitude_sum / row->geo_count;
    }
}

void characterization_history_network_evidence( const characterization_network_config_t *a_network,
                                                characterization_network_evidence_t *a_evidence )
{
    if( NULL == a_evidence )
        return;

    memset( a_evidence, 0, sizeof( *a_evidence ) );
    if( NULL == a_network )
        return;

    a_evidence->subnet_valid = 0U != a_network->gateway && 0U != a_network->netmask;
    a_evidence->gateway = a_network->gateway;
    a_evidence->netmask = a_network->netmask;
    a_evidence->gateway_mac_valid = a_network->gateway_mac_valid;
    memcpy( a_evidence->gateway_mac, a_network->gateway_mac, sizeof( a_evidence->gateway_mac ) );
}

static history_row_t *
find_matching_row( const uint8_t a_bssid[ 6 ], const char *a_ssid, wifi_auth_mode_t a_auth_mode )
{
    history_row_t *row = find_row( a_bssid );
    if( NULL == row || 0 != strcmp( row->entry.ssid, a_ssid ) ||
        row->entry.auth_mode != a_auth_mode )
        return NULL;
    return row;
}

static void apply_location( history_row_t *a_row, double a_latitude_deg, double a_longitude_deg )
{
    a_row->latitude_sum += a_latitude_deg;
    a_row->longitude_sum += a_longitude_deg;
    ++a_row->geo_count;
    a_row->entry.location_valid = true;
    a_row->entry.centroid_latitude_deg = a_row->latitude_sum / a_row->geo_count;
    a_row->entry.centroid_longitude_deg = a_row->longitude_sum / a_row->geo_count;
}

static bool parse_bssid( const char *a_text, uint8_t a_bssid[ 6 ] )
{
    if( NULL == a_text || NULL == a_bssid )
        return false;

    unsigned values[ 6 ];
    if( 6 != sscanf( a_text,
                     "%2x:%2x:%2x:%2x:%2x:%2x",
                     &values[ 0 ],
                     &values[ 1 ],
                     &values[ 2 ],
                     &values[ 3 ],
                     &values[ 4 ],
                     &values[ 5 ] ) )
        return false;

    for( size_t index = 0U; index < 6U; ++index )
        a_bssid[ index ] = (uint8_t)values[ index ];
    return true;
}

static bool json_number( const cJSON *a_object, const char *a_name, double *a_value )
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive( a_object, a_name );
    if( !cJSON_IsNumber( item ) )
        return false;
    *a_value = item->valuedouble;
    return true;
}

static bool replay_line( const char *a_line )
{
    cJSON *root = cJSON_Parse( a_line );
    if( NULL == root )
        return false;

    const cJSON *type = cJSON_GetObjectItemCaseSensitive( root, "type" );
    const cJSON *bssid_item = cJSON_GetObjectItemCaseSensitive( root, "bssid" );
    const cJSON *ssid_item = cJSON_GetObjectItemCaseSensitive( root, "ssid" );
    const cJSON *network = cJSON_GetObjectItemCaseSensitive( root, "network" );

    if( cJSON_IsString( type ) && 0 == strcmp( type->valuestring, "location" ) )
    {
        /* Location backfill for an earlier characterization captured without a GPS fix. */
        double location_format = 0.0;
        double location_auth_mode = 0.0;
        double latitude = 0.0;
        double longitude = 0.0;
        uint8_t location_bssid[ 6 ] = { 0 };
        const cJSON *location = cJSON_GetObjectItemCaseSensitive( root, "location" );
        const bool location_valid =
            json_number( root, "format", &location_format ) &&
            (int)location_format == HISTORY_FORMAT_VERSION && cJSON_IsString( bssid_item ) &&
            cJSON_IsString( ssid_item ) && json_number( root, "auth_mode", &location_auth_mode ) &&
            cJSON_IsObject( location ) && json_number( location, "latitude_deg", &latitude ) &&
            json_number( location, "longitude_deg", &longitude ) &&
            parse_bssid( bssid_item->valuestring, location_bssid );
        if( location_valid )
        {
            /*
             * Only applies to the configuration epoch it was recorded against; a row whose
             * identity changed since then has already reset its location state.
             */
            history_row_t *row = find_matching_row(
                location_bssid, ssid_item->valuestring, (wifi_auth_mode_t)(int)location_auth_mode );
            if( NULL != row )
                apply_location( row, latitude, longitude );
        }
        cJSON_Delete( root );
        return location_valid;
    }

    double format = 0.0;
    double auth_mode = 0.0;
    double status = 0.0;
    double rssi_dbm = 0.0;
    double validated_at = 0.0;

    bool valid = json_number( root, "format", &format ) && (int)format == HISTORY_FORMAT_VERSION &&
                 cJSON_IsString( type ) && 0 == strcmp( type->valuestring, "characterization" ) &&
                 cJSON_IsString( bssid_item ) && cJSON_IsString( ssid_item ) &&
                 cJSON_IsObject( network ) && json_number( root, "auth_mode", &auth_mode ) &&
                 json_number( root, "status", &status ) &&
                 json_number( root, "rssi_dbm", &rssi_dbm ) &&
                 json_number( root, "validated_at", &validated_at );

    uint8_t bssid[ 6 ] = { 0 };
    characterization_network_config_t config = { 0 };
    double client_ip = 0.0;
    double netmask = 0.0;
    double gateway = 0.0;
    double dns_main = 0.0;
    double dns_backup = 0.0;
    double dns_fallback = 0.0;

    valid = valid && parse_bssid( bssid_item->valuestring, bssid ) &&
            json_number( network, "client_ip", &client_ip ) &&
            json_number( network, "netmask", &netmask ) &&
            json_number( network, "gateway", &gateway ) &&
            json_number( network, "dns_main", &dns_main ) &&
            json_number( network, "dns_backup", &dns_backup ) &&
            json_number( network, "dns_fallback", &dns_fallback );

    if( valid )
    {
        config.client_ip = (uint32_t)client_ip;
        config.netmask = (uint32_t)netmask;
        config.gateway = (uint32_t)gateway;
        config.dns_main = (uint32_t)dns_main;
        config.dns_backup = (uint32_t)dns_backup;
        config.dns_fallback = (uint32_t)dns_fallback;

        const cJSON *public_ip = cJSON_GetObjectItemCaseSensitive( network, "public_ip" );
        if( cJSON_IsString( public_ip ) )
            snprintf( config.public_ip, sizeof( config.public_ip ), "%s", public_ip->valuestring );

        const cJSON *cloudflare_colo =
            cJSON_GetObjectItemCaseSensitive( network, "cloudflare_colo" );
        if( cJSON_IsString( cloudflare_colo ) )
            snprintf( config.cloudflare_colo,
                      sizeof( config.cloudflare_colo ),
                      "%s",
                      cloudflare_colo->valuestring );

        /* Optional; absent in records written before gateway MAC capture. */
        const cJSON *gateway_mac = cJSON_GetObjectItemCaseSensitive( network, "gateway_mac" );
        if( cJSON_IsString( gateway_mac ) &&
            parse_bssid( gateway_mac->valuestring, config.gateway_mac ) )
            config.gateway_mac_valid = true;

        bool location_valid = false;
        double latitude = 0.0;
        double longitude = 0.0;
        const cJSON *location = cJSON_GetObjectItemCaseSensitive( root, "location" );
        if( cJSON_IsObject( location ) && json_number( location, "latitude_deg", &latitude ) &&
            json_number( location, "longitude_deg", &longitude ) )
            location_valid = true;

        apply_record( bssid,
                      ssid_item->valuestring,
                      (wifi_auth_mode_t)(int)auth_mode,
                      (uint8_t)status,
                      (int8_t)rssi_dbm,
                      &config,
                      (int64_t)validated_at,
                      location_valid,
                      latitude,
                      longitude );
    }

    cJSON_Delete( root );
    return valid;
}

static esp_err_t load_journal_locked( void )
{
    if( 0 != mkdir( HISTORY_DIRECTORY, 0755 ) && EEXIST != errno )
    {
        ESP_LOGE( TAG, "failed to create %s: errno=%d", HISTORY_DIRECTORY, errno );
        return ESP_FAIL;
    }

    FILE *file = fopen( HISTORY_JOURNAL_PATH, "r" );
    if( NULL == file )
    {
        if( ENOENT != errno )
        {
            ESP_LOGE( TAG, "failed to open %s: errno=%d", HISTORY_JOURNAL_PATH, errno );
            return ESP_FAIL;
        }

        file = fopen( HISTORY_JOURNAL_PATH, "a" );
        if( NULL == file )
        {
            ESP_LOGE( TAG, "failed to create %s: errno=%d", HISTORY_JOURNAL_PATH, errno );
            return ESP_FAIL;
        }
        fclose( file );
        return ESP_OK;
    }

    char *line = memory_calloc( MEMORY_OWNER_CHARACTERIZATION, HISTORY_LINE_MAX_LENGTH, 1U );
    if( NULL == line )
    {
        fclose( file );
        return ESP_ERR_NO_MEM;
    }

    size_t line_number = 0U;
    size_t skipped = 0U;
    while( NULL != fgets( line, HISTORY_LINE_MAX_LENGTH, file ) )
    {
        ++line_number;
        const size_t length = strlen( line );
        if( 0U == length )
            continue;

        if( '\n' != line[ length - 1U ] && !feof( file ) )
        {
            int ch;
            while( '\n' != ( ch = fgetc( file ) ) && EOF != ch )
            {
            }
            ++skipped;
            continue;
        }

        if( !replay_line( line ) )
            ++skipped;
    }

    (void)memory_free( MEMORY_OWNER_CHARACTERIZATION, line );
    fclose( file );

    if( 0U < skipped )
        ESP_LOGW( TAG,
                  "ignored %u invalid/incomplete history record(s) while replaying %s",
                  (unsigned)skipped,
                  HISTORY_JOURNAL_PATH );

    ESP_LOGI(
        TAG, "replayed %u retained hotspot(s) from %s", (unsigned)row_count, HISTORY_JOURNAL_PATH );
    return ESP_OK;
}

static esp_err_t ensure_history_loaded( void )
{
    if( loaded && storage_is_available() )
    {
        available = true;
        return ESP_OK;
    }
    if( !storage_is_available() )
    {
        available = false;
        return ESP_ERR_INVALID_STATE;
    }

    const int64_t now = esp_timer_get_time();
    if( ESP_OK != last_open_error && 0LL < last_open_attempt_us &&
        now - last_open_attempt_us < HISTORY_OPEN_RETRY_INTERVAL_US )
        return last_open_error;

    last_open_attempt_us = now;
    if( !storage_io_acquire( STORAGE_WAIT_FOREVER ) )
        return ESP_ERR_NO_MEM;

    const esp_err_t result = load_journal_locked();
    storage_io_release();

    loaded = ESP_OK == result;
    available = loaded;
    if( available )
    {
        if( ESP_OK != last_open_error )
            ESP_LOGI( TAG, "history journal recovered at %s", HISTORY_JOURNAL_PATH );
        else
            ESP_LOGI( TAG, "history journal available at %s", HISTORY_JOURNAL_PATH );
        last_open_error = ESP_OK;
    }
    else
    {
        if( result != last_open_error )
            ESP_LOGE( TAG,
                      "history journal initialization failed: %s; retrying in %u ms",
                      esp_err_to_name( result ),
                      (unsigned)( HISTORY_OPEN_RETRY_INTERVAL_US / 1000LL ) );
        last_open_error = result;
    }

    return result;
}

static esp_err_t append_record_locked( const uint8_t a_bssid[ 6 ],
                                       const char *a_ssid,
                                       wifi_auth_mode_t a_auth_mode,
                                       uint8_t a_status,
                                       int8_t a_rssi_dbm,
                                       const characterization_network_config_t *a_network,
                                       int64_t a_validated_at,
                                       bool a_location_valid,
                                       double a_latitude_deg,
                                       double a_longitude_deg )
{
    char bssid[ 18 ];
    snprintf( bssid,
              sizeof( bssid ),
              "%02X:%02X:%02X:%02X:%02X:%02X",
              a_bssid[ 0 ],
              a_bssid[ 1 ],
              a_bssid[ 2 ],
              a_bssid[ 3 ],
              a_bssid[ 4 ],
              a_bssid[ 5 ] );

    cJSON *root = cJSON_CreateObject();
    cJSON *network = cJSON_CreateObject();
    if( NULL == root || NULL == network )
    {
        cJSON_Delete( network );
        cJSON_Delete( root );
        return ESP_ERR_NO_MEM;
    }

    cJSON_AddNumberToObject( root, "format", HISTORY_FORMAT_VERSION );
    cJSON_AddStringToObject( root, "type", "characterization" );
    cJSON_AddStringToObject( root, "bssid", bssid );
    cJSON_AddStringToObject( root, "ssid", a_ssid );
    cJSON_AddNumberToObject( root, "auth_mode", (int)a_auth_mode );
    cJSON_AddNumberToObject( root, "status", a_status );
    cJSON_AddNumberToObject( root, "rssi_dbm", a_rssi_dbm );
    cJSON_AddNumberToObject( root, "validated_at", (double)a_validated_at );

    cJSON_AddNumberToObject( network, "client_ip", a_network->client_ip );
    cJSON_AddNumberToObject( network, "netmask", a_network->netmask );
    cJSON_AddNumberToObject( network, "gateway", a_network->gateway );
    cJSON_AddNumberToObject( network, "dns_main", a_network->dns_main );
    cJSON_AddNumberToObject( network, "dns_backup", a_network->dns_backup );
    cJSON_AddNumberToObject( network, "dns_fallback", a_network->dns_fallback );
    if( '\0' != a_network->public_ip[ 0 ] )
        cJSON_AddStringToObject( network, "public_ip", a_network->public_ip );
    if( '\0' != a_network->cloudflare_colo[ 0 ] )
        cJSON_AddStringToObject( network, "cloudflare_colo", a_network->cloudflare_colo );
    if( a_network->gateway_mac_valid )
    {
        char gateway_mac[ 18 ];
        snprintf( gateway_mac,
                  sizeof( gateway_mac ),
                  "%02X:%02X:%02X:%02X:%02X:%02X",
                  a_network->gateway_mac[ 0 ],
                  a_network->gateway_mac[ 1 ],
                  a_network->gateway_mac[ 2 ],
                  a_network->gateway_mac[ 3 ],
                  a_network->gateway_mac[ 4 ],
                  a_network->gateway_mac[ 5 ] );
        cJSON_AddStringToObject( network, "gateway_mac", gateway_mac );
    }
    cJSON_AddItemToObject( root, "network", network );

    if( a_location_valid )
    {
        cJSON *location = cJSON_CreateObject();
        if( NULL == location )
        {
            cJSON_Delete( root );
            return ESP_ERR_NO_MEM;
        }
        cJSON_AddNumberToObject( location, "latitude_deg", a_latitude_deg );
        cJSON_AddNumberToObject( location, "longitude_deg", a_longitude_deg );
        cJSON_AddItemToObject( root, "location", location );
    }

    char *serialized = cJSON_PrintUnformatted( root );
    cJSON_Delete( root );
    if( NULL == serialized )
        return ESP_ERR_NO_MEM;

    FILE *file = fopen( HISTORY_JOURNAL_PATH, "a" );
    if( NULL == file )
    {
        ESP_LOGE( TAG, "failed to append %s: errno=%d", HISTORY_JOURNAL_PATH, errno );
        cJSON_free( serialized );
        return ESP_FAIL;
    }

    const bool written = 0 <= fprintf( file, "%s\n", serialized ) && 0 == fflush( file ) &&
                         0 == fsync( fileno( file ) );
    fclose( file );
    cJSON_free( serialized );
    return written ? ESP_OK : ESP_FAIL;
}

static int compare_entries( const void *a_left, const void *a_right )
{
    const characterization_history_entry_t *left = a_left;
    const characterization_history_entry_t *right = a_right;
    if( left->status != right->status )
        return left->status > right->status ? -1 : 1;
    if( left->validated_at != right->validated_at )
        return left->validated_at > right->validated_at ? -1 : 1;
    return memcmp( left->bssid, right->bssid, sizeof( left->bssid ) );
}

esp_err_t characterization_history_init( void )
{
    if( initialized )
        return ESP_OK;

    initialized = true;
    loaded = false;
    available = false;
    last_open_attempt_us = 0LL;
    last_open_error = ESP_OK;

    if( !storage_is_available() )
        return ESP_OK;
    return ensure_history_loaded();
}

void characterization_history_poll( void )
{
    if( !storage_is_available() )
    {
        available = false;
        return;
    }
    if( !available )
        (void)ensure_history_loaded();
}

bool characterization_history_is_available( void )
{
    return available && loaded && storage_is_available();
}

esp_err_t characterization_history_load( const uint8_t a_bssid[ 6 ],
                                         const char *a_ssid,
                                         wifi_auth_mode_t a_auth_mode,
                                         characterization_history_snapshot_t *a_snapshot )
{
    if( NULL == a_bssid || NULL == a_ssid || NULL == a_snapshot )
        return ESP_ERR_INVALID_ARG;
    memset( a_snapshot, 0, sizeof( *a_snapshot ) );

    const esp_err_t result = ensure_history_loaded();
    if( ESP_OK != result )
        return result;

    const history_row_t *row = find_row( a_bssid );
    if( NULL == row || 0 != strcmp( row->entry.ssid, a_ssid ) ||
        row->entry.auth_mode != a_auth_mode )
        return ESP_ERR_NOT_FOUND;

    a_snapshot->found = true;
    a_snapshot->status = row->entry.status;
    a_snapshot->validated_at = row->entry.validated_at;
    a_snapshot->evidence = row->entry.evidence;
    return ESP_OK;
}

esp_err_t characterization_history_record( const uint8_t a_bssid[ 6 ],
                                           const char *a_ssid,
                                           wifi_auth_mode_t a_auth_mode,
                                           uint8_t a_status,
                                           int8_t a_rssi_dbm,
                                           const characterization_network_config_t *a_network,
                                           int64_t a_validated_at,
                                           bool a_location_valid,
                                           double a_latitude_deg,
                                           double a_longitude_deg )
{
    if( NULL == a_bssid || NULL == a_ssid || '\0' == a_ssid[ 0 ] || NULL == a_network )
        return ESP_ERR_INVALID_ARG;
    if( 1U != a_status && 2U != a_status )
        return ESP_ERR_INVALID_ARG;

    esp_err_t result = ensure_history_loaded();
    if( ESP_OK != result )
        return result;
    if( !storage_io_acquire( STORAGE_WAIT_FOREVER ) )
        return ESP_ERR_NO_MEM;

    result = append_record_locked( a_bssid,
                                   a_ssid,
                                   a_auth_mode,
                                   a_status,
                                   a_rssi_dbm,
                                   a_network,
                                   a_validated_at,
                                   a_location_valid,
                                   a_latitude_deg,
                                   a_longitude_deg );
    storage_io_release();
    if( ESP_OK != result )
        return result;

    apply_record( a_bssid,
                  a_ssid,
                  a_auth_mode,
                  a_status,
                  a_rssi_dbm,
                  a_network,
                  a_validated_at,
                  a_location_valid,
                  a_latitude_deg,
                  a_longitude_deg );
    return ESP_OK;
}

esp_err_t characterization_history_backfill_location( const uint8_t a_bssid[ 6 ],
                                                      const char *a_ssid,
                                                      wifi_auth_mode_t a_auth_mode,
                                                      double a_latitude_deg,
                                                      double a_longitude_deg )
{
    if( NULL == a_bssid || NULL == a_ssid || '\0' == a_ssid[ 0 ] )
        return ESP_ERR_INVALID_ARG;

    esp_err_t result = ensure_history_loaded();
    if( ESP_OK != result )
        return result;

    history_row_t *row = find_matching_row( a_bssid, a_ssid, a_auth_mode );
    if( NULL == row || ( 1U != row->entry.status && 2U != row->entry.status ) )
        return ESP_ERR_NOT_FOUND;
    if( row->entry.location_valid )
        return ESP_OK;

    char bssid[ 18 ];
    snprintf( bssid,
              sizeof( bssid ),
              "%02X:%02X:%02X:%02X:%02X:%02X",
              a_bssid[ 0 ],
              a_bssid[ 1 ],
              a_bssid[ 2 ],
              a_bssid[ 3 ],
              a_bssid[ 4 ],
              a_bssid[ 5 ] );

    cJSON *root = cJSON_CreateObject();
    cJSON *location = cJSON_CreateObject();
    if( NULL == root || NULL == location )
    {
        cJSON_Delete( location );
        cJSON_Delete( root );
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddNumberToObject( root, "format", HISTORY_FORMAT_VERSION );
    cJSON_AddStringToObject( root, "type", "location" );
    cJSON_AddStringToObject( root, "bssid", bssid );
    cJSON_AddStringToObject( root, "ssid", a_ssid );
    cJSON_AddNumberToObject( root, "auth_mode", (int)a_auth_mode );
    cJSON_AddNumberToObject( location, "latitude_deg", a_latitude_deg );
    cJSON_AddNumberToObject( location, "longitude_deg", a_longitude_deg );
    cJSON_AddItemToObject( root, "location", location );

    char *serialized = cJSON_PrintUnformatted( root );
    cJSON_Delete( root );
    if( NULL == serialized )
        return ESP_ERR_NO_MEM;

    if( !storage_io_acquire( STORAGE_WAIT_FOREVER ) )
    {
        cJSON_free( serialized );
        return ESP_ERR_NO_MEM;
    }
    FILE *file = fopen( HISTORY_JOURNAL_PATH, "a" );
    bool written = false;
    if( NULL != file )
    {
        written = 0 <= fprintf( file, "%s\n", serialized ) && 0 == fflush( file ) &&
                  0 == fsync( fileno( file ) );
        fclose( file );
    }
    else
        ESP_LOGE( TAG, "failed to append %s: errno=%d", HISTORY_JOURNAL_PATH, errno );
    storage_io_release();
    cJSON_free( serialized );
    if( !written )
        return ESP_FAIL;

    apply_location( row, a_latitude_deg, a_longitude_deg );
    return ESP_OK;
}

esp_err_t characterization_history_list( characterization_history_entry_t *a_entries,
                                         size_t a_capacity,
                                         size_t *a_count )
{
    if( NULL == a_entries || 0U == a_capacity || NULL == a_count )
        return ESP_ERR_INVALID_ARG;

    *a_count = 0U;
    const esp_err_t result = ensure_history_loaded();
    if( ESP_OK != result )
        return result;

    for( size_t index = 0U; index < row_count && *a_count < a_capacity; ++index )
    {
        if( 1U != rows[ index ].entry.status && 2U != rows[ index ].entry.status )
            continue;
        a_entries[ *a_count ] = rows[ index ].entry;
        ++( *a_count );
    }

    qsort( a_entries, *a_count, sizeof( *a_entries ), compare_entries );
    return ESP_OK;
}

esp_err_t characterization_history_detail( const uint8_t a_bssid[ 6 ],
                                           const char *a_ssid,
                                           wifi_auth_mode_t a_auth_mode,
                                           characterization_history_entry_t *a_entry,
                                           characterization_network_config_t *a_network )
{
    if( NULL == a_bssid || NULL == a_ssid || NULL == a_entry || NULL == a_network )
        return ESP_ERR_INVALID_ARG;

    const esp_err_t result = ensure_history_loaded();
    if( ESP_OK != result )
        return result;

    const history_row_t *row = find_row( a_bssid );
    if( NULL == row || !row->network_valid || 0 != strcmp( row->entry.ssid, a_ssid ) ||
        row->entry.auth_mode != a_auth_mode )
        return ESP_ERR_NOT_FOUND;

    *a_entry = row->entry;
    *a_network = row->network;
    return ESP_OK;
}
