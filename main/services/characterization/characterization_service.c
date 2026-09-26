/**
    characterization_service.c : Hotspotter characterization service
    Description: Owns persistent semantic AP state and active characterization orchestration.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "characterization_service.h"

#include "services/connectivity/connectivity_probe.h"
#include "services/connectivity/connectivity_service.h"
#include "services/memory/memory.h"
#include "services/profile/profile_service.h"
#include "services/wireless/wifi_service.h"
#include "esp_timer.h"

#include <stdio.h>
#include <string.h>

#define PASSIVE_SCAN_INTERVAL_US 5000000LL

static characterization_ap_view_t views[ HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS ];
static characterization_ap_view_t *previous_views;
static hotspotter_wifi_ap_t *scan_observations;
static size_t view_count;
static uint32_t scan_generation;
static int64_t last_scan_request_us;
static bool initialized;

static bool active_request;
static uint8_t active_bssid[ 6 ];
static bool probe_started;
static bool probe_invalidated;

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

static characterization_ap_view_t *find_view( const uint8_t a_bssid[ 6 ] )
{
    if( NULL == a_bssid )
        return NULL;

    for( size_t index = 0U; index < view_count; ++index )
        if( 0 == memcmp( views[ index ].bssid, a_bssid, sizeof( views[ index ].bssid ) ) )
            return &views[ index ];
    return NULL;
}

static const characterization_ap_view_t *find_previous_view(
    const characterization_ap_view_t *a_previous, size_t a_count, const uint8_t a_bssid[ 6 ] )
{
    for( size_t index = 0U; index < a_count; ++index )
        if( 0 == memcmp( a_previous[ index ].bssid, a_bssid, sizeof( a_previous[ index ].bssid ) ) )
            return &a_previous[ index ];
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

static void sort_views( void )
{
    for( size_t index = 1U; index < view_count; ++index )
    {
        characterization_ap_view_t item = views[ index ];
        size_t position = index;
        while( position > 0U && compare_views( &item, &views[ position - 1U ] ) < 0 )
        {
            views[ position ] = views[ position - 1U ];
            --position;
        }
        views[ position ] = item;
    }
}

static void apply_profile_metadata( characterization_ap_view_t *a_view )
{
    if( NULL == a_view )
        return;

    hotspotter_network_profile_t profile;
    const bool has_profile =
        ESP_OK == profile_service_find( a_view->ssid, a_view->auth_mode, &profile );

    a_view->eligible = is_open( a_view->auth_mode ) || has_profile;
    a_view->known = has_profile;
    a_view->user_added = has_profile && profile.user_added;
    memset( a_view->profile_id, 0, sizeof( a_view->profile_id ) );
    if( has_profile )
        snprintf( a_view->profile_id, sizeof( a_view->profile_id ), "%s", profile.id );
}

static void inherit_validated_state( characterization_ap_view_t *a_view,
                                     const characterization_ap_view_t *a_previous )
{
    if( NULL == a_view || NULL == a_previous )
        return;

    a_view->status = a_previous->status;
    a_view->characterized = a_previous->characterized;
    a_view->captive_portal = a_previous->captive_portal;
    a_view->characterization_pending = a_previous->characterization_pending;
    a_view->last_validated_age_seconds = a_previous->last_validated_age_seconds;
}

static void refresh_observations( void )
{
    hotspotter_wifi_status_t status;
    wifi_service_status( &status );
    if( status.scan_generation == scan_generation )
        return;

    scan_generation = status.scan_generation;

    if( NULL == previous_views || NULL == scan_observations )
        return;

    const size_t previous_count = view_count;
    memcpy( previous_views,
            views,
            HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS * sizeof( *previous_views ) );

    size_t count = wifi_service_scan_results( scan_observations, HOTSPOTTER_WIFI_SCAN_MAX_RESULTS );
    view_count = count < HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS
                     ? count
                     : HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS;

    for( size_t index = 0U; index < view_count; ++index )
    {
        const hotspotter_wifi_ap_t *observation = &scan_observations[ index ];
        characterization_ap_view_t *view = &views[ index ];
        const characterization_ap_view_t *old =
            find_previous_view( previous_views, previous_count, observation->bssid );

        memset( view, 0, sizeof( *view ) );
        memcpy( view->ssid, observation->ssid, HOTSPOTTER_CHARACTERIZATION_SSID_MAX_LENGTH );
        memcpy( view->bssid, observation->bssid, sizeof( view->bssid ) );
        view->rssi_dbm = observation->rssi_dbm;
        view->channel = observation->channel;
        view->auth_mode = observation->auth_mode;
        view->security_label = security_label( observation->auth_mode );
        inherit_validated_state( view, old );
        apply_profile_metadata( view );
    }

    sort_views();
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
    sort_views();
}

static void poll_active_request( void )
{
    if( !active_request )
        return;

    characterization_ap_view_t *view = find_view( active_bssid );
    if( NULL == view )
    {
        finish_active_request( NULL );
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
        view->last_validated_age_seconds = 0U;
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
        view->last_validated_age_seconds = 0U;
    }

    finish_active_request( view );
}

esp_err_t characterization_service_init( void )
{
    previous_views = memory_calloc( MEMORY_OWNER_CHARACTERIZATION,
                                    HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS,
                                    sizeof( *previous_views ) );
    scan_observations = memory_calloc( MEMORY_OWNER_CHARACTERIZATION,
                                       HOTSPOTTER_WIFI_SCAN_MAX_RESULTS,
                                       sizeof( *scan_observations ) );
    if( NULL == previous_views || NULL == scan_observations )
    {
        (void)memory_release_owner( MEMORY_OWNER_CHARACTERIZATION );
        previous_views = NULL;
        scan_observations = NULL;
        return ESP_ERR_NO_MEM;
    }

    memset( views, 0, sizeof( views ) );
    view_count = 0U;
    scan_generation = UINT32_MAX;
    active_request = false;
    probe_started = false;
    probe_invalidated = false;
    memset( active_bssid, 0, sizeof( active_bssid ) );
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

    refresh_observations();
    poll_active_request();

    const int64_t now = esp_timer_get_time();
    if( !active_request && !wifi_service_scan_active() &&
        now - last_scan_request_us >= PASSIVE_SCAN_INTERVAL_US )
    {
        if( ESP_OK == wifi_service_passive_scan_start() )
            last_scan_request_us = now;
    }
}

size_t characterization_service_access_points( characterization_ap_view_t *a_results,
                                               size_t a_capacity )
{
    const size_t copy_count = view_count < a_capacity ? view_count : a_capacity;
    if( NULL != a_results && copy_count > 0U )
        memcpy( a_results, views, copy_count * sizeof( *a_results ) );
    return view_count;
}

void characterization_service_profiles_changed( void )
{
    for( size_t index = 0U; index < view_count; ++index )
        apply_profile_metadata( &views[ index ] );
    sort_views();
}

esp_err_t characterization_service_request( const uint8_t a_bssid[ 6 ] )
{
    if( !initialized || NULL == a_bssid )
        return ESP_ERR_INVALID_ARG;
    if( active_request || connectivity_probe_active() )
        return ESP_ERR_INVALID_STATE;

    characterization_ap_view_t *view = find_view( a_bssid );
    if( NULL == view )
        return ESP_ERR_NOT_FOUND;
    if( !view->eligible )
        return ESP_ERR_INVALID_STATE;

    connectivity_target_t target;
    memset( &target, 0, sizeof( target ) );
    snprintf( target.ssid, sizeof( target.ssid ), "%s", view->ssid );
    memcpy( target.bssid, view->bssid, sizeof( target.bssid ) );
    snprintf( target.profile_id, sizeof( target.profile_id ), "%s", view->profile_id );
    target.rssi_dbm = view->rssi_dbm;
    target.user_added = view->user_added;

    const esp_err_t result =
        connectivity_service_request_target( CONNECTIVITY_CLIENT_CHARACTERIZATION, &target );
    if( ESP_OK != result )
        return result;

    active_request = true;
    probe_started = false;
    probe_invalidated = false;
    memcpy( active_bssid, view->bssid, sizeof( active_bssid ) );
    view->characterization_pending = true;
    return ESP_OK;
}

bool characterization_service_busy( void )
{
    return active_request || connectivity_probe_active();
}
