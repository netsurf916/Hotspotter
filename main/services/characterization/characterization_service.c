/**
    characterization_service.c : Hotspotter characterization service
    Description: Adapts Wi-Fi observations into semantic AP state; active probing is added here.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "characterization_service.h"

#include "services/profile/profile_service.h"
#include "services/wireless/wifi_service.h"
#include "esp_timer.h"

#include <stdio.h>
#include <string.h>

#define PASSIVE_SCAN_INTERVAL_US 5000000LL

static characterization_ap_view_t views[ HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS ];
static size_t view_count;
static uint32_t scan_generation;
static int64_t last_scan_request_us;
static bool initialized;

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

static void refresh_observations( void )
{
    hotspotter_wifi_status_t status;
    wifi_service_status( &status );
    if( status.scan_generation == scan_generation )
        return;

    scan_generation = status.scan_generation;

    hotspotter_wifi_ap_t observations[ HOTSPOTTER_WIFI_SCAN_MAX_RESULTS ];
    size_t count = wifi_service_scan_results( observations, HOTSPOTTER_WIFI_SCAN_MAX_RESULTS );
    view_count = count < HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS
                     ? count
                     : HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS;

    for( size_t index = 0U; index < view_count; ++index )
    {
        const hotspotter_wifi_ap_t *observation = &observations[ index ];
        characterization_ap_view_t *view = &views[ index ];
        memset( view, 0, sizeof( *view ) );

        memcpy( view->ssid, observation->ssid, HOTSPOTTER_CHARACTERIZATION_SSID_MAX_LENGTH );
        memcpy( view->bssid, observation->bssid, sizeof( view->bssid ) );
        view->rssi_dbm = observation->rssi_dbm;
        view->channel = observation->channel;
        view->auth_mode = observation->auth_mode;
        view->security_label = security_label( observation->auth_mode );
        apply_profile_metadata( view );

        /*
         * Until persistence/probes land, the service deliberately exposes
         * uncharacterized eligible APs as red. UI code never derives this.
         */
        view->status = CHARACTERIZATION_STATUS_RED;
        view->characterized = false;
    }

    sort_views();
}

esp_err_t characterization_service_init( void )
{
    memset( views, 0, sizeof( views ) );
    view_count = 0U;
    scan_generation = UINT32_MAX;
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

    const int64_t now = esp_timer_get_time();
    if( !wifi_service_scan_active() && now - last_scan_request_us >= PASSIVE_SCAN_INTERVAL_US )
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
    for( size_t index = 0U; index < view_count; ++index )
    {
        if( 0 == memcmp( views[ index ].bssid, a_bssid, sizeof( views[ index ].bssid ) ) )
        {
            if( !views[ index ].eligible )
                return ESP_ERR_INVALID_STATE;

            /*
             * The request enters the service here. Association/probe execution
             * will be implemented behind this boundary, never in the UI.
             */
            return ESP_ERR_NOT_SUPPORTED;
        }
    }

    return ESP_ERR_NOT_FOUND;
}

bool characterization_service_busy( void )
{
    return false;
}
