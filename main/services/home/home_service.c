/**
    home_service.c : Home networks and automatic upload on arrival
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "home_service.h"

#include "services/characterization/characterization_service.h"
#include "services/control/serial_control.h"
#include "services/gps/gps.h"
#include "services/power/battery.h"
#include "services/storage/persistent_store.h"
#include "services/upload/upload_service.h"
#include "services/wireless/wifi_service.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "sdkconfig.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HOME_NETWORKS_KEY "home/networks"
#define HOME_SETTINGS_KEY "home/settings"
#define HOME_RECORD_VERSION 1U
#define HOME_POLL_INTERVAL_US 1000000LL
#define HOME_LEAVE_AFTER_US 90000000LL
#define HOME_SAME_VISIT_US 300000000LL
#define HOME_GPS_VETO_M 300.0
#define HOME_GPS_FRESH_MS 10000U
#define HOME_MIN_RSSI_DBM -85

typedef struct
{
    uint32_t version;
    uint32_t count;
    home_network_t networks[ HOME_MAX_NETWORKS ];
} home_record_t;

typedef struct
{
    uint32_t version;
    home_settings_t settings;
} home_settings_record_t;

static const char *TAG = "home";
static home_network_t homes[ HOME_MAX_NETWORKS ];
static size_t home_count;
static home_settings_t settings;
static int64_t last_poll_us;
static int present_index = -1;
static int64_t last_seen_us;
static int last_left_index = -1;
static int64_t left_at_us;
static bool visit_uploaded;
static bool visit_started;
static int64_t visit_synced_utc;
static bool waiting_battery;
static int64_t away_until_us;
static uint8_t seen_bssid[ 6 ];

static void save_homes( void )
{
    static home_record_t record;
    memset( &record, 0, sizeof( record ) );
    record.version = HOME_RECORD_VERSION;
    record.count = (uint32_t)home_count;
    memcpy( record.networks, homes, sizeof( homes ) );
    const esp_err_t result = system_store_write( HOME_NETWORKS_KEY, &record, sizeof( record ) );
    if( ESP_OK != result )
        ESP_LOGW( TAG, "saving Homes failed: %s", esp_err_to_name( result ) );
}

static void load( void )
{
    static home_record_t record;
    size_t length = 0U;
    home_count = 0U;
    memset( homes, 0, sizeof( homes ) );
    if( ESP_OK == system_store_read( HOME_NETWORKS_KEY, &record, sizeof( record ), &length ) &&
        sizeof( record ) == length && HOME_RECORD_VERSION == record.version &&
        record.count <= HOME_MAX_NETWORKS )
    {
        home_count = record.count;
        memcpy( homes, record.networks, sizeof( homes ) );
        for( size_t index = 0U; index < home_count; ++index )
        {
            homes[ index ].ssid[ sizeof( homes[ index ].ssid ) - 1U ] = '\0';
            if( homes[ index ].bssid_count > HOME_MAX_BSSIDS )
                homes[ index ].bssid_count = HOME_MAX_BSSIDS;
        }
    }
    settings = ( home_settings_t ){ .auto_upload = true, .battery_floor = 20U };
    home_settings_record_t settings_record;
    if( ESP_OK == system_store_read(
                      HOME_SETTINGS_KEY, &settings_record, sizeof( settings_record ), &length ) &&
        sizeof( settings_record ) == length && HOME_RECORD_VERSION == settings_record.version &&
        settings_record.settings.battery_floor <= 90U )
        settings = settings_record.settings;
}

static double distance_m( double a_lat1, double a_lon1, double a_lat2, double a_lon2 )
{
    const double to_rad = 0.017453292519943295;
    const double dlat = ( a_lat2 - a_lat1 ) * to_rad;
    const double dlon = ( a_lon2 - a_lon1 ) * to_rad;
    const double a =
        sin( dlat / 2.0 ) * sin( dlat / 2.0 ) +
        cos( a_lat1 * to_rad ) * cos( a_lat2 * to_rad ) * sin( dlon / 2.0 ) * sin( dlon / 2.0 );
    return 6371000.0 * 2.0 * atan2( sqrt( a ), sqrt( 1.0 - a ) );
}

static bool has_bssid( const home_network_t *a_home, const uint8_t a_bssid[ 6 ] )
{
    for( size_t index = 0U; index < a_home->bssid_count; ++index )
        if( 0 == memcmp( a_home->bssids[ index ], a_bssid, 6U ) )
            return true;
    return false;
}

static bool learn_bssid( home_network_t *a_home, const uint8_t a_bssid[ 6 ] )
{
    if( has_bssid( a_home, a_bssid ) )
        return false;
    if( a_home->bssid_count >= HOME_MAX_BSSIDS )
    {
        /* Keep the newest: drop the oldest learned access point. */
        memmove( a_home->bssids[ 0 ], a_home->bssids[ 1 ], ( HOME_MAX_BSSIDS - 1U ) * 6U );
        a_home->bssid_count = HOME_MAX_BSSIDS - 1U;
    }
    memcpy( a_home->bssids[ a_home->bssid_count++ ], a_bssid, 6U );
    return true;
}

static bool gps_rules_out( const home_network_t *a_home )
{
    if( !a_home->location_valid )
        return false;
    gps_snapshot_t gps = { 0 };
    if( !gps_snapshot_get( &gps ) || !gps.location_valid ||
        gps.location_age_ms > HOME_GPS_FRESH_MS )
        return false;
    return distance_m(
               gps.latitude_deg, gps.longitude_deg, a_home->latitude_deg, a_home->longitude_deg ) >
           HOME_GPS_VETO_M;
}

static bool gps_confirms( const home_network_t *a_home )
{
    if( !a_home->location_valid )
        return false;
    gps_snapshot_t gps = { 0 };
    return gps_snapshot_get( &gps ) && gps.location_valid &&
           gps.location_age_ms <= HOME_GPS_FRESH_MS &&
           distance_m(
               gps.latitude_deg, gps.longitude_deg, a_home->latitude_deg, a_home->longitude_deg ) <=
               HOME_GPS_VETO_M;
}

/* The Home heard now and its strongest access point, or -1. */
static int sighted_home( uint8_t a_bssid[ 6 ] )
{
    hotspotter_wifi_status_t wifi;
    wifi_service_status( &wifi );
    for( size_t home = 0U; home < home_count; ++home )
    {
        if( HOTSPOTTER_WIFI_CONNECTED == wifi.state && has_bssid( &homes[ home ], wifi.bssid ) )
        {
            memcpy( a_bssid, wifi.bssid, 6U );
            return (int)home;
        }
    }
    int best_home = -1;
    int best_rssi = -128;
    const size_t count = characterization_service_access_point_count();
    for( size_t index = 0U; index < count; ++index )
    {
        const characterization_ap_view_t *ap = characterization_service_access_point_at( index );
        if( NULL == ap || !ap->currently_observed || ap->rssi_dbm < HOME_MIN_RSSI_DBM )
            continue;
        for( size_t home = 0U; home < home_count; ++home )
        {
            const home_network_t *candidate = &homes[ home ];
            if( candidate->auth_mode != ap->auth_mode || 0 != strcmp( candidate->ssid, ap->ssid ) )
                continue;
            /* A listed access point, or the same name where GPS puts us at Home. */
            const bool listed = has_bssid( candidate, ap->bssid );
            if( ( listed || gps_confirms( candidate ) ) && !gps_rules_out( candidate ) &&
                ap->rssi_dbm > best_rssi )
            {
                best_rssi = ap->rssi_dbm;
                best_home = (int)home;
                memcpy( a_bssid, ap->bssid, 6U );
            }
        }
    }
    return best_home;
}

static bool battery_allows( void )
{
    if( 0U == settings.battery_floor )
        return true;
    battery_status_t battery = { 0 };
    if( !battery_get_status( &battery ) || !battery.available )
        return true;
    /* Above 4.15 V the pack is on the charger or full. */
    return battery.percentage >= settings.battery_floor || battery.voltage_mv >= 4150U;
}

void home_service_poll( void )
{
    const int64_t now = esp_timer_get_time();
    if( now - last_poll_us < HOME_POLL_INTERVAL_US )
        return;
    last_poll_us = now;

    uint8_t bssid[ 6 ] = { 0 };
    const int sighted = now < away_until_us ? -1 : sighted_home( bssid );
    if( sighted >= 0 )
    {
        if( present_index != sighted )
        {
            const bool same_visit =
                sighted == last_left_index && now - left_at_us < HOME_SAME_VISIT_US;
            if( !same_visit )
            {
                upload_status_t previous;
                upload_service_status( &previous );
                visit_uploaded = false;
                visit_started = false;
                visit_synced_utc = previous.last_success_utc;
            }
            present_index = sighted;
            ESP_LOGI( TAG,
                      "Home \"%s\" present%s",
                      homes[ sighted ].ssid,
                      same_visit ? " (same visit)" : "" );
        }
        last_seen_us = now;
        memcpy( seen_bssid, bssid, sizeof( seen_bssid ) );
    }
    else if( present_index >= 0 && now - last_seen_us >= HOME_LEAVE_AFTER_US )
    {
        ESP_LOGI( TAG, "Home \"%s\" left", homes[ present_index ].ssid );
        last_left_index = present_index;
        left_at_us = now;
        present_index = -1;
        waiting_battery = false;
        upload_status_t upload;
        upload_service_status( &upload );
        if( upload.automatic && upload_service_active() )
            upload_service_stop();
    }

    if( present_index < 0 )
        return;

    upload_status_t upload;
    upload_service_status( &upload );
    /* Any run that finished while here counts, including Upload now. */
    if( !upload_service_active() && UPLOAD_STATE_DONE == upload.state &&
        UPLOAD_ENROLLMENT_APPROVED == upload.enrollment &&
        upload.last_success_utc > visit_synced_utc )
    {
        visit_synced_utc = upload.last_success_utc;
        visit_uploaded = true;
        visit_started = true;
    }
    if( visit_started && upload.automatic && !upload_service_active() &&
        UPLOAD_STATE_FAILED == upload.state )
        visit_uploaded = false;
    if( !settings.auto_upload || visit_started || upload_service_active() )
        return;
    waiting_battery = !battery_allows();
    if( waiting_battery )
        return;
    static int64_t last_start_us;
    if( 0 != last_start_us && now - last_start_us < 30000000LL )
        return;
    last_start_us = now;
    const esp_err_t result = upload_service_start( true, seen_bssid );
    /* A start that could not begin (no card, worker still stopping) is tried again. */
    visit_started = ESP_OK == result;
    ESP_LOGI( TAG, "Home arrival: automatic upload %s", esp_err_to_name( result ) );
}

esp_err_t home_service_add_known( const char *a_ssid,
                                  wifi_auth_mode_t a_auth_mode,
                                  const uint8_t ( *a_bssids )[ 6 ],
                                  size_t a_bssid_count,
                                  const characterization_network_evidence_t *a_evidence,
                                  bool a_location_valid,
                                  double a_latitude_deg,
                                  double a_longitude_deg )
{
    if( NULL == a_ssid || '\0' == a_ssid[ 0 ] )
        return ESP_ERR_INVALID_ARG;
    int index = home_service_find( a_ssid, a_auth_mode );
    if( index < 0 )
    {
        if( home_count >= HOME_MAX_NETWORKS )
            return ESP_ERR_NO_MEM;
        index = (int)home_count++;
        memset( &homes[ index ], 0, sizeof( homes[ index ] ) );
        snprintf( homes[ index ].ssid, sizeof( homes[ index ].ssid ), "%s", a_ssid );
        homes[ index ].auth_mode = a_auth_mode;
    }
    home_network_t *home = &homes[ index ];
    for( size_t bssid = 0U; NULL != a_bssids && bssid < a_bssid_count; ++bssid )
        (void)learn_bssid( home, a_bssids[ bssid ] );
    if( NULL != a_evidence && a_evidence->subnet_valid && !home->subnet_valid )
    {
        home->subnet_valid = true;
        home->gateway = a_evidence->gateway;
        home->netmask = a_evidence->netmask;
    }
    if( NULL != a_evidence && a_evidence->gateway_mac_valid && !home->gateway_mac_valid )
    {
        home->gateway_mac_valid = true;
        memcpy( home->gateway_mac, a_evidence->gateway_mac, 6U );
    }
    if( a_location_valid )
    {
        home->location_valid = true;
        home->latitude_deg = a_latitude_deg;
        home->longitude_deg = a_longitude_deg;
    }
    save_homes();
    last_poll_us = 0;
    return ESP_OK;
}

esp_err_t home_service_add( const char *a_ssid, wifi_auth_mode_t a_auth_mode )
{
    if( NULL == a_ssid || '\0' == a_ssid[ 0 ] )
        return ESP_ERR_INVALID_ARG;
    int index = home_service_find( a_ssid, a_auth_mode );
    if( index < 0 )
    {
        if( home_count >= HOME_MAX_NETWORKS )
            return ESP_ERR_NO_MEM;
        index = (int)home_count++;
        memset( &homes[ index ], 0, sizeof( homes[ index ] ) );
        snprintf( homes[ index ].ssid, sizeof( homes[ index ].ssid ), "%s", a_ssid );
        homes[ index ].auth_mode = a_auth_mode;
    }
    home_network_t *home = &homes[ index ];
    const size_t count = characterization_service_known_access_point_count();
    for( size_t ap_index = 0U; ap_index < count; ++ap_index )
    {
        const characterization_ap_view_t *ap =
            characterization_service_known_access_point_at( ap_index );
        if( NULL == ap || ap->auth_mode != a_auth_mode || 0 != strcmp( ap->ssid, a_ssid ) )
            continue;
        (void)learn_bssid( home, ap->bssid );
        if( ap->network_evidence.subnet_valid && !home->subnet_valid )
        {
            home->subnet_valid = true;
            home->gateway = ap->network_evidence.gateway;
            home->netmask = ap->network_evidence.netmask;
        }
        if( ap->network_evidence.gateway_mac_valid && !home->gateway_mac_valid )
        {
            home->gateway_mac_valid = true;
            memcpy( home->gateway_mac, ap->network_evidence.gateway_mac, 6U );
        }
        if( !home->location_valid && ap->last_observed_location_valid )
        {
            home->location_valid = true;
            home->latitude_deg = ap->last_observed_latitude_deg;
            home->longitude_deg = ap->last_observed_longitude_deg;
        }
    }
    gps_snapshot_t gps = { 0 };
    if( gps_snapshot_get( &gps ) && gps.location_valid && gps.location_age_ms <= HOME_GPS_FRESH_MS )
    {
        home->location_valid = true;
        home->latitude_deg = gps.latitude_deg;
        home->longitude_deg = gps.longitude_deg;
    }
    save_homes();
    /* Marking the network you are at counts as this visit's arrival. */
    last_poll_us = 0;
    return ESP_OK;
}

esp_err_t home_service_remove( size_t a_index )
{
    if( a_index >= home_count )
        return ESP_ERR_INVALID_ARG;
    memmove( &homes[ a_index ],
             &homes[ a_index + 1U ],
             ( home_count - a_index - 1U ) * sizeof( homes[ 0 ] ) );
    --home_count;
    memset( &homes[ home_count ], 0, sizeof( homes[ 0 ] ) );
    if( present_index == (int)a_index )
    {
        present_index = -1;
        upload_status_t upload;
        upload_service_status( &upload );
        if( upload.automatic && upload_service_active() )
            upload_service_stop();
    }
    else if( present_index > (int)a_index )
        --present_index;
    last_left_index = -1;
    save_homes();
    return ESP_OK;
}

int home_service_find( const char *a_ssid, wifi_auth_mode_t a_auth_mode )
{
    if( NULL == a_ssid )
        return -1;
    for( size_t index = 0U; index < home_count; ++index )
        if( homes[ index ].auth_mode == a_auth_mode && 0 == strcmp( homes[ index ].ssid, a_ssid ) )
            return (int)index;
    return -1;
}

bool home_service_is_home_bssid( const uint8_t a_bssid[ 6 ] )
{
    for( size_t index = 0U; NULL != a_bssid && index < home_count; ++index )
        if( has_bssid( &homes[ index ], a_bssid ) )
            return true;
    return false;
}

bool home_service_verify_joined( int a_index )
{
    if( a_index < 0 || (size_t)a_index >= home_count )
        return false;
    home_network_t *home = &homes[ a_index ];
    hotspotter_wifi_status_t wifi;
    wifi_service_status( &wifi );
    if( HOTSPOTTER_WIFI_CONNECTED != wifi.state || 0 != strcmp( wifi.ssid, home->ssid ) )
        return false;
    if( home->subnet_valid &&
        ( wifi.ipv4_gateway != home->gateway || wifi.ipv4_netmask != home->netmask ) )
    {
        ESP_LOGW( TAG, "\"%s\": gateway/subnet differ from the Home", home->ssid );
        return false;
    }
    uint8_t mac[ 6 ];
    const bool mac_known = ESP_OK == wifi_service_get_gateway_mac( mac );
    if( home->gateway_mac_valid && mac_known && 0 != memcmp( mac, home->gateway_mac, 6U ) )
    {
        ESP_LOGW( TAG, "\"%s\": gateway MAC differs from the Home", home->ssid );
        return false;
    }
    bool changed = learn_bssid( home, wifi.bssid );
    if( !home->subnet_valid && 0U != wifi.ipv4_gateway )
    {
        home->subnet_valid = true;
        home->gateway = wifi.ipv4_gateway;
        home->netmask = wifi.ipv4_netmask;
        changed = true;
    }
    if( !home->gateway_mac_valid && mac_known )
    {
        home->gateway_mac_valid = true;
        memcpy( home->gateway_mac, mac, 6U );
        changed = true;
    }
    if( changed )
        save_homes();
    return true;
}

size_t home_service_count( void )
{
    return home_count;
}

const home_network_t *home_service_at( size_t a_index )
{
    return a_index < home_count ? &homes[ a_index ] : NULL;
}

bool home_service_present( void )
{
    return present_index >= 0;
}

void home_service_status( home_status_t *a_status )
{
    if( NULL == a_status )
        return;
    memset( a_status, 0, sizeof( *a_status ) );
    a_status->present = present_index >= 0;
    a_status->index = present_index;
    a_status->visit_uploaded = visit_uploaded;
    a_status->waiting_battery = waiting_battery;
    if( present_index >= 0 )
    {
        a_status->seen_age_s = ( esp_timer_get_time() - last_seen_us ) / 1000000LL;
        upload_status_t upload;
        upload_service_status( &upload );
        if( waiting_battery )
            snprintf( a_status->text,
                      sizeof( a_status->text ),
                      "Here - battery below %u%%",
                      settings.battery_floor );
        else if( upload_service_active() )
            snprintf( a_status->text, sizeof( a_status->text ), "Here - syncing" );
        else if( visit_uploaded )
            snprintf( a_status->text, sizeof( a_status->text ), "Here - synced" );
        else if( visit_started && UPLOAD_ENROLLMENT_PENDING == upload.enrollment )
            snprintf( a_status->text, sizeof( a_status->text ), "Here - awaiting approval" );
        else if( visit_started && UPLOAD_STATE_FAILED == upload.state )
            snprintf( a_status->text, sizeof( a_status->text ), "Here - sync failed" );
        else
            snprintf( a_status->text, sizeof( a_status->text ), "Here" );
    }
    else if( 0U == home_count )
        snprintf( a_status->text, sizeof( a_status->text ), "None set" );
    else
        snprintf( a_status->text, sizeof( a_status->text ), "Away" );
}

void home_service_settings( home_settings_t *a_settings )
{
    if( NULL != a_settings )
        *a_settings = settings;
}

esp_err_t home_service_set_settings( const home_settings_t *a_settings )
{
    if( NULL == a_settings || a_settings->battery_floor > 90U )
        return ESP_ERR_INVALID_ARG;
    const home_settings_record_t record = { .version = HOME_RECORD_VERSION,
                                            .settings = *a_settings };
    const esp_err_t result = system_store_write( HOME_SETTINGS_KEY, &record, sizeof( record ) );
    if( ESP_OK == result )
        settings = *a_settings;
    return result;
}

void home_service_simulate_away( uint32_t a_seconds )
{
    away_until_us = esp_timer_get_time() + (int64_t)a_seconds * 1000000LL;
    last_seen_us = esp_timer_get_time() - HOME_LEAVE_AFTER_US;
    last_poll_us = 0;
}

#if CONFIG_HOTSPOTTER_SERIAL_CONTROL
static void home_command( int a_argc, char *const a_argv[] )
{
    const char *verb = a_argc >= 2 ? a_argv[ 1 ] : "list";
    if( 0 == strcmp( verb, "add" ) && a_argc >= 3 )
    {
        /* SSIDs with spaces arrive as several words; join them back. */
        char ssid[ 33 ] = "";
        for( int word = 2; word < a_argc; ++word )
        {
            if( word > 2 )
                strlcat( ssid, " ", sizeof( ssid ) );
            strlcat( ssid, a_argv[ word ], sizeof( ssid ) );
        }
        const size_t count = characterization_service_known_access_point_count();
        for( size_t index = 0U; index < count; ++index )
        {
            const characterization_ap_view_t *ap =
                characterization_service_known_access_point_at( index );
            if( NULL != ap && 0 == strcmp( ap->ssid, ssid ) )
            {
                serial_control_reply( "%s",
                                      esp_err_to_name( home_service_add( ssid, ap->auth_mode ) ) );
                return;
            }
        }
        serial_control_reply( "no known network \"%s\"", ssid );
        return;
    }
    if( 0 == strcmp( verb, "remove" ) && a_argc >= 3 )
    {
        serial_control_reply(
            "%s", esp_err_to_name( home_service_remove( (size_t)atoi( a_argv[ 2 ] ) ) ) );
        return;
    }
    if( 0 == strcmp( verb, "auto" ) && a_argc >= 3 )
    {
        home_settings_t updated = settings;
        updated.auto_upload = 0 == strcmp( a_argv[ 2 ], "on" );
        serial_control_reply( "%s", esp_err_to_name( home_service_set_settings( &updated ) ) );
        return;
    }
    if( 0 == strcmp( verb, "floor" ) && a_argc >= 3 )
    {
        home_settings_t updated = settings;
        updated.battery_floor = (uint8_t)atoi( a_argv[ 2 ] );
        serial_control_reply( "%s", esp_err_to_name( home_service_set_settings( &updated ) ) );
        return;
    }
    if( 0 == strcmp( verb, "away" ) && a_argc >= 3 )
    {
        home_service_simulate_away( (uint32_t)atoi( a_argv[ 2 ] ) );
        serial_control_reply( "away for %s s", a_argv[ 2 ] );
        return;
    }
    for( size_t index = 0U; index < home_count; ++index )
    {
        const home_network_t *home = &homes[ index ];
        serial_control_reply(
            "home id=%u ssid=\"%s\" auth=%d bssids=%u subnet=%d gw_mac=%d location=%d%s",
            (unsigned)index,
            home->ssid,
            (int)home->auth_mode,
            (unsigned)home->bssid_count,
            home->subnet_valid ? 1 : 0,
            home->gateway_mac_valid ? 1 : 0,
            home->location_valid ? 1 : 0,
            present_index == (int)index ? " (present)" : "" );
    }
    home_status_t status;
    home_service_status( &status );
    serial_control_reply( "present=%d index=%d seen_s=%lld uploaded=%d started=%d auto=%d floor=%u "
                          "battery_wait=%d \"%s\"",
                          status.present ? 1 : 0,
                          status.index,
                          (long long)status.seen_age_s,
                          visit_uploaded ? 1 : 0,
                          visit_started ? 1 : 0,
                          settings.auto_upload ? 1 : 0,
                          (unsigned)settings.battery_floor,
                          waiting_battery ? 1 : 0,
                          status.text );
}
#endif

esp_err_t home_service_init( void )
{
    load();
#if CONFIG_HOTSPOTTER_SERIAL_CONTROL
    (void)serial_control_register(
        "home", "[list|add <ssid>|remove <id>|auto on|off|floor <pct>|away <s>]", home_command );
#endif
    return ESP_OK;
}
