/**
    characterization_service.c : Hotspotter characterization service
    Description: Owns persistent semantic AP state and active characterization orchestration.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "characterization_service.h"

#include "characterization_history.h"

#include "services/connectivity/connectivity_probe.h"
#include "services/connectivity/connectivity_service.h"
#include "services/memory/memory.h"
#include "services/gps/gps.h"
#include "services/profile/profile_service.h"
#include "services/wireless/wifi_service.h"
#include "esp_log.h"
#include "esp_timer.h"

#include <stdio.h>
#include <string.h>

#define PASSIVE_SCAN_INTERVAL_US 5000000LL
#define OBSERVATION_MISS_GRACE_SCANS 2U

typedef struct
{
    characterization_ap_view_t view;
    bool occupied;
    bool present;
    bool session_active;
    uint8_t missed_scans;
    bool attempted_in_session;
    bool history_checked;
} characterization_entry_t;

static const char *TAG = "characterization";
static characterization_entry_t *entries;
static uint8_t view_order[ HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS ];
static size_t view_count;
static uint32_t scan_generation;
static int64_t last_scan_request_us;
static bool initialized;

static bool active_request;
static uint8_t active_bssid[ 6 ];
static bool probe_started;
static bool probe_invalidated;
static bool manual_request_pending;
static uint8_t manual_bssid[ 6 ];

static const char *security_label( wifi_auth_mode_t a_mode )
{
    switch( a_mode )
    {
        case WIFI_AUTH_OPEN:
            return "OPEN";
        case WIFI_AUTH_WEP:
            return "WEP";
        case WIFI_AUTH_WPA_PSK:
            return "WPA";
        case WIFI_AUTH_WPA2_PSK:
            return "WPA2";
        case WIFI_AUTH_WPA_WPA2_PSK:
            return "WPA1/2";
        case WIFI_AUTH_WPA3_PSK:
        case WIFI_AUTH_WPA2_WPA3_PSK:
            return "WPA3";
        default:
            return "SECURE";
    }
}

static bool is_open( wifi_auth_mode_t a_mode )
{
    return WIFI_AUTH_OPEN == a_mode;
}

static characterization_entry_t *find_entry( const uint8_t a_bssid[ 6 ] )
{
    if( NULL == entries || NULL == a_bssid )
        return NULL;

    for( size_t index = 0U; index < HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS; ++index )
        if( entries[ index ].occupied && 0 == memcmp( entries[ index ].view.bssid,
                                                      a_bssid,
                                                      sizeof( entries[ index ].view.bssid ) ) )
            return &entries[ index ];

    return NULL;
}

static characterization_entry_t *find_reusable_entry( void )
{
    if( NULL == entries )
        return NULL;

    for( size_t index = 0U; index < HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS; ++index )
        if( !entries[ index ].occupied )
            return &entries[ index ];

    for( size_t index = 0U; index < HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS; ++index )
        if( !entries[ index ].session_active )
            return &entries[ index ];

    return NULL;
}

static int compare_views( const characterization_ap_view_t *a_left,
                          const characterization_ap_view_t *a_right )
{
    if( a_left->status != a_right->status )
        return a_left->status > a_right->status ? -1 : 1;
    if( a_left->rssi_dbm != a_right->rssi_dbm )
        return a_left->rssi_dbm > a_right->rssi_dbm ? -1 : 1;
    return memcmp( a_left->bssid, a_right->bssid, sizeof( a_left->bssid ) );
}

static void rebuild_order( void )
{
    view_count = 0U;
    for( size_t index = 0U; index < HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS; ++index )
    {
        if( entries[ index ].occupied && entries[ index ].present )
            view_order[ view_count++ ] = (uint8_t)index;
    }

    for( size_t index = 1U; index < view_count; ++index )
    {
        const uint8_t item = view_order[ index ];
        size_t position = index;
        while( position > 0U && compare_views( &entries[ item ].view,
                                               &entries[ view_order[ position - 1U ] ].view ) < 0 )
        {
            view_order[ position ] = view_order[ position - 1U ];
            --position;
        }
        view_order[ position ] = item;
    }
}

static void apply_profile_metadata( characterization_ap_view_t *a_view )
{
    if( NULL == a_view )
        return;

    const hotspotter_network_profile_t *profile =
        profile_service_find( a_view->ssid, a_view->auth_mode );
    a_view->eligible =
        '\0' != a_view->ssid[ 0 ] && ( is_open( a_view->auth_mode ) || NULL != profile );
    a_view->known = NULL != profile;
    a_view->user_added = NULL != profile && profile->user_added;
    memset( a_view->profile_id, 0, sizeof( a_view->profile_id ) );
    if( NULL != profile )
        snprintf( a_view->profile_id, sizeof( a_view->profile_id ), "%s", profile->id );
}

static void update_observation( characterization_entry_t *a_entry,
                                const hotspotter_wifi_ap_t *a_observation,
                                bool a_new_entry )
{
    if( NULL == a_entry || NULL == a_observation )
        return;

    characterization_ap_view_t *view = &a_entry->view;
    const bool identity_changed =
        !a_new_entry &&
        ( a_observation->auth_mode != view->auth_mode ||
          0 != strncmp(
                   view->ssid, a_observation->ssid, HOTSPOTTER_CHARACTERIZATION_SSID_MAX_LENGTH ) );
    if( a_new_entry )
    {
        memset( view, 0, sizeof( *view ) );
        a_entry->session_active = true;
        a_entry->missed_scans = 0U;
        a_entry->attempted_in_session = false;
        a_entry->history_checked = false;
    }
    else if( identity_changed )
    {
        view->status = CHARACTERIZATION_STATUS_RED;
        view->characterized = false;
        view->captive_portal = false;
        view->characterization_queued = false;
        view->characterization_pending = false;
        a_entry->attempted_in_session = false;
        a_entry->history_checked = false;
    }

    memset( view->ssid, 0, sizeof( view->ssid ) );
    memcpy( view->ssid, a_observation->ssid, HOTSPOTTER_CHARACTERIZATION_SSID_MAX_LENGTH );
    memcpy( view->bssid, a_observation->bssid, sizeof( view->bssid ) );
    view->rssi_dbm = a_observation->rssi_dbm;
    view->channel = a_observation->channel;
    view->auth_mode = a_observation->auth_mode;
    view->security_label = security_label( a_observation->auth_mode );
    apply_profile_metadata( view );

    if( !a_entry->history_checked && view->characterized )
        a_entry->history_checked = true;
    else if( !a_entry->history_checked && characterization_history_is_available() )
    {
        characterization_history_snapshot_t historical;
        const esp_err_t history_result =
            characterization_history_load( view->bssid, view->ssid, view->auth_mode, &historical );
        if( ESP_OK == history_result || ESP_ERR_NOT_FOUND == history_result )
            a_entry->history_checked = true;

        if( ESP_OK == history_result && historical.found )
        {
            view->status = (characterization_status_t)historical.status;
            view->characterized = true;
            view->captive_portal = false;
        }
    }

    gps_snapshot_t gps;
    if( gps_snapshot_get( &gps ) && gps.location_valid )
    {
        view->last_observed_location_valid = true;
        view->last_observed_latitude_deg = gps.latitude_deg;
        view->last_observed_longitude_deg = gps.longitude_deg;
    }
    view->last_observed_us = esp_timer_get_time();
    view->currently_observed = true;
    a_entry->occupied = true;
    a_entry->present = true;
}

static void refresh_observations( void )
{
    hotspotter_wifi_status_t status;
    wifi_service_status( &status );
    if( status.scan_generation == scan_generation )
        return;

    scan_generation = status.scan_generation;
    if( NULL == entries )
        return;

    for( size_t index = 0U; index < HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS; ++index )
        if( entries[ index ].occupied )
        {
            entries[ index ].present = false;
            entries[ index ].view.currently_observed = false;
        }

    bool matched[ HOTSPOTTER_WIFI_SCAN_MAX_RESULTS ] = { false };
    size_t count = wifi_service_scan_count();
    if( count > HOTSPOTTER_WIFI_SCAN_MAX_RESULTS )
        count = HOTSPOTTER_WIFI_SCAN_MAX_RESULTS;

    for( size_t index = 0U; index < count; ++index )
    {
        const hotspotter_wifi_ap_t *observation = wifi_service_scan_at( index );
        if( NULL == observation )
            continue;

        characterization_entry_t *entry = find_entry( observation->bssid );
        if( NULL == entry )
            continue;

        if( !entry->session_active )
        {
            entry->session_active = true;
            entry->attempted_in_session = false;
        }
        entry->missed_scans = 0U;
        update_observation( entry, observation, false );
        matched[ index ] = true;
    }

    for( size_t index = 0U; index < count; ++index )
    {
        if( matched[ index ] )
            continue;

        const hotspotter_wifi_ap_t *observation = wifi_service_scan_at( index );
        if( NULL == observation )
            continue;

        characterization_entry_t *entry = find_reusable_entry();
        if( NULL == entry )
            break;

        update_observation( entry, observation, true );
    }

    for( size_t index = 0U; index < HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS; ++index )
    {
        characterization_entry_t *entry = &entries[ index ];
        if( !entry->occupied )
            continue;

        if( !entry->present && entry->session_active )
        {
            if( entry->missed_scans < UINT8_MAX )
                ++entry->missed_scans;
            if( entry->missed_scans > OBSERVATION_MISS_GRACE_SCANS )
            {
                entry->session_active = false;
                entry->missed_scans = 0U;
            }
        }

        entry->view.characterization_queued = entry->present && entry->view.eligible &&
                                              !entry->attempted_in_session &&
                                              !entry->view.characterization_pending;
    }

    rebuild_order();
}

static characterization_ap_view_t *find_present_view( const uint8_t a_bssid[ 6 ] )
{
    characterization_entry_t *entry = find_entry( a_bssid );
    return NULL != entry && entry->present ? &entry->view : NULL;
}

static characterization_entry_t *find_next_queued_entry( void )
{
    characterization_entry_t *selected = NULL;
    for( size_t index = 0U; index < HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS; ++index )
    {
        characterization_entry_t *entry = &entries[ index ];
        if( !entry->occupied || !entry->present || !entry->view.characterization_queued )
            continue;

        if( NULL == selected )
        {
            selected = entry;
            continue;
        }

        const bool better = entry->view.user_added != selected->view.user_added
                                ? entry->view.user_added
                                : entry->view.rssi_dbm > selected->view.rssi_dbm;
        if( better )
            selected = entry;
    }
    return selected;
}

static esp_err_t start_request( characterization_entry_t *a_entry )
{
    if( NULL == a_entry || !a_entry->present || !a_entry->view.eligible )
        return ESP_ERR_INVALID_STATE;
    if( active_request || connectivity_probe_active() )
        return ESP_ERR_INVALID_STATE;

    const esp_err_t result = connectivity_service_request_target(
        CONNECTIVITY_CLIENT_CHARACTERIZATION, a_entry->view.bssid );
    if( ESP_OK != result )
        return result;

    active_request = true;
    probe_started = false;
    probe_invalidated = false;
    memcpy( active_bssid, a_entry->view.bssid, sizeof( active_bssid ) );
    a_entry->attempted_in_session = true;
    a_entry->view.characterization_queued = false;
    a_entry->view.characterization_pending = true;
    return ESP_OK;
}

static void finish_active_request( characterization_ap_view_t *a_view )
{
    if( NULL != a_view )
        a_view->characterization_pending = false;

    connectivity_service_release( CONNECTIVITY_CLIENT_CHARACTERIZATION );
    if( !connectivity_probe_active() )
        (void)connectivity_probe_reset();

    active_request = false;
    probe_started = false;
    probe_invalidated = false;
    memset( active_bssid, 0, sizeof( active_bssid ) );
    rebuild_order();
}

static void poll_active_request( void )
{
    if( !active_request )
        return;

    characterization_entry_t *entry = find_entry( active_bssid );
    characterization_ap_view_t *view = NULL != entry && entry->present ? &entry->view : NULL;
    if( NULL == view )
    {
        finish_active_request( NULL != entry ? &entry->view : NULL );
        return;
    }

    connectivity_status_t connectivity;
    connectivity_service_status( &connectivity );

    if( CONNECTIVITY_CLIENT_CHARACTERIZATION != connectivity.client )
    {
        if( probe_started )
            probe_invalidated = true;
        return;
    }

    if( probe_invalidated )
    {
        if( connectivity_probe_active() )
            return;

        (void)connectivity_probe_reset();
        probe_started = false;
        probe_invalidated = false;
    }

    if( CONNECTIVITY_FAILED == connectivity.state ||
        CONNECTIVITY_UNAVAILABLE == connectivity.state )
    {
        /*
         * Association failure is attempt evidence only. Preserve any prior
         * validated green/yellow state and simply end this attempt.
         */
        finish_active_request( view );
        return;
    }

    if( CONNECTIVITY_CONNECTED != connectivity.state )
        return;

    if( !probe_started )
    {
        (void)connectivity_probe_reset();
        if( ESP_OK != connectivity_probe_start() )
        {
            finish_active_request( view );
            return;
        }
        probe_started = true;
        return;
    }

    connectivity_probe_status_t probe;
    connectivity_probe_status( &probe );
    if( CONNECTIVITY_PROBE_RUNNING == probe.state || CONNECTIVITY_PROBE_IDLE == probe.state )
        return;

    if( CONNECTIVITY_PROBE_SUCCEEDED == probe.state )
    {
        view->status = CHARACTERIZATION_STATUS_GREEN;
        view->characterized = true;
        view->captive_portal = false;
    }
    else if( CONNECTIVITY_PROBE_FAILED == probe.state )
    {
        /*
         * Association + DHCP succeeded, but verified normal HTTPS did not.
         * This is a meaningful restricted/limited characterization.
         */
        view->status = CHARACTERIZATION_STATUS_YELLOW;
        view->characterized = true;
        view->captive_portal = false;
    }

    if( view->characterized )
    {
        hotspotter_wifi_status_t wifi;
        wifi_service_status( &wifi );
        const characterization_network_config_t network = {
            .client_ip = wifi.ipv4_address,
            .netmask = wifi.ipv4_netmask,
            .gateway = wifi.ipv4_gateway,
            .dns_main = wifi.dns_main,
            .dns_backup = wifi.dns_backup,
            .dns_fallback = wifi.dns_fallback,
        };
        const esp_err_t history_result =
            characterization_history_record( view->bssid,
                                             view->ssid,
                                             view->auth_mode,
                                             (uint8_t)view->status,
                                             view->rssi_dbm,
                                             &network );
        if( ESP_OK != history_result )
            ESP_LOGW( TAG,
                      "history record failed for %02X:%02X:%02X:%02X:%02X:%02X: %s",
                      view->bssid[ 0 ],
                      view->bssid[ 1 ],
                      view->bssid[ 2 ],
                      view->bssid[ 3 ],
                      view->bssid[ 4 ],
                      view->bssid[ 5 ],
                      esp_err_to_name( history_result ) );
    }

    finish_active_request( view );
}

esp_err_t characterization_service_init( void )
{
    entries = memory_calloc( MEMORY_OWNER_CHARACTERIZATION,
                             HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS,
                             sizeof( *entries ) );
    if( NULL == entries )
        return ESP_ERR_NO_MEM;

    memset( view_order, 0, sizeof( view_order ) );
    view_count = 0U;
    scan_generation = UINT32_MAX;
    active_request = false;
    probe_started = false;
    probe_invalidated = false;
    memset( active_bssid, 0, sizeof( active_bssid ) );
    manual_request_pending = false;
    memset( manual_bssid, 0, sizeof( manual_bssid ) );
    (void)characterization_history_init();
    initialized = true;

    const esp_err_t result = wifi_service_passive_scan_start();
    if( ESP_OK == result )
        last_scan_request_us = esp_timer_get_time();
    return ESP_OK == result || ESP_ERR_INVALID_STATE == result ? ESP_OK : result;
}

void characterization_service_poll( void )
{
    if( !initialized )
        return;

    characterization_history_poll();
    refresh_observations();
    poll_active_request();

    const int64_t now = esp_timer_get_time();
    if( !active_request && !wifi_service_scan_active() &&
        now - last_scan_request_us >= PASSIVE_SCAN_INTERVAL_US )
    {
        last_scan_request_us = now;
        (void)wifi_service_passive_scan_start();
        return;
    }

    if( !active_request && !wifi_service_scan_active() && manual_request_pending )
    {
        characterization_entry_t *entry = find_entry( manual_bssid );
        manual_request_pending = false;
        memset( manual_bssid, 0, sizeof( manual_bssid ) );
        if( NULL != entry && entry->present && entry->view.eligible )
        {
            (void)start_request( entry );
            return;
        }
    }

    if( !active_request && !wifi_service_scan_active() )
    {
        characterization_entry_t *next = find_next_queued_entry();
        if( NULL != next )
            (void)start_request( next );
    }
}

size_t characterization_service_access_point_count( void )
{
    return view_count;
}

const characterization_ap_view_t *characterization_service_access_point_at( size_t a_index )
{
    if( NULL == entries || a_index >= view_count )
        return NULL;
    return &entries[ view_order[ a_index ] ].view;
}

const characterization_ap_view_t *
characterization_service_access_point_find( const uint8_t a_bssid[ 6 ] )
{
    return find_present_view( a_bssid );
}

size_t characterization_service_known_access_point_count( void )
{
    size_t count = 0U;
    if( NULL == entries )
        return count;

    for( size_t index = 0U; index < HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS; ++index )
        if( entries[ index ].occupied )
            ++count;
    return count;
}

const characterization_ap_view_t *characterization_service_known_access_point_at( size_t a_index )
{
    if( NULL == entries )
        return NULL;

    size_t found = 0U;
    for( size_t index = 0U; index < HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS; ++index )
    {
        if( !entries[ index ].occupied )
            continue;
        if( found == a_index )
            return &entries[ index ].view;
        ++found;
    }
    return NULL;
}

const characterization_ap_view_t *
characterization_service_known_access_point_find( const uint8_t a_bssid[ 6 ] )
{
    characterization_entry_t *entry = find_entry( a_bssid );
    return NULL != entry ? &entry->view : NULL;
}

void characterization_service_profiles_changed( void )
{
    if( NULL == entries )
        return;

    for( size_t index = 0U; index < HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS; ++index )
        if( entries[ index ].occupied )
            apply_profile_metadata( &entries[ index ].view );
    rebuild_order();
}

esp_err_t characterization_service_request( const uint8_t a_bssid[ 6 ] )
{
    if( !initialized || NULL == a_bssid )
        return ESP_ERR_INVALID_ARG;

    characterization_entry_t *entry = find_entry( a_bssid );
    if( NULL == entry || !entry->present )
        return ESP_ERR_NOT_FOUND;
    if( !entry->view.eligible )
        return ESP_ERR_INVALID_STATE;

    if( active_request || connectivity_probe_active() )
    {
        if( 0 == memcmp( active_bssid, a_bssid, sizeof( active_bssid ) ) )
            return ESP_OK;

        manual_request_pending = true;
        memcpy( manual_bssid, a_bssid, sizeof( manual_bssid ) );
        entry->view.characterization_queued = true;
        return ESP_OK;
    }

    return start_request( entry );
}

bool characterization_service_busy( void )
{
    return active_request || connectivity_probe_active();
}
