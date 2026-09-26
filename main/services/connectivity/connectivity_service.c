/**
    connectivity_service.c : Hotspotter connectivity arbitration service
    Description: Ranks visible characterized networks and arbitrates station ownership.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "connectivity_service.h"

#include "services/characterization/characterization_service.h"
#include "services/profile/profile_service.h"
#include "services/wireless/wifi_service.h"

#include <string.h>

static connectivity_status_t status;
static bool update_requested;
static bool characterization_requested;
static bool update_visible;
static bool characterization_visible;

static int client_priority( connectivity_client_t a_client )
{
    int priority = 0;

    switch( a_client )
    {
        case CONNECTIVITY_CLIENT_UPDATE:
            priority = 20;
            if( update_visible )
                priority += 100;
            break;
        case CONNECTIVITY_CLIENT_CHARACTERIZATION:
            priority = 10;
            if( characterization_visible )
                priority += 100;
            break;
        case CONNECTIVITY_CLIENT_NONE:
        default:
            break;
    }

    return priority;
}

static connectivity_client_t requested_client( void )
{
    connectivity_client_t selected = CONNECTIVITY_CLIENT_NONE;
    if( characterization_requested &&
        client_priority( CONNECTIVITY_CLIENT_CHARACTERIZATION ) > client_priority( selected ) )
        selected = CONNECTIVITY_CLIENT_CHARACTERIZATION;
    if( update_requested &&
        client_priority( CONNECTIVITY_CLIENT_UPDATE ) > client_priority( selected ) )
        selected = CONNECTIVITY_CLIENT_UPDATE;
    return selected;
}

static bool better_candidate( const characterization_ap_view_t *a_candidate,
                              const characterization_ap_view_t *a_current )
{
    if( NULL == a_current )
        return true;

    if( a_candidate->user_added != a_current->user_added )
        return a_candidate->user_added;

    if( a_candidate->status != a_current->status )
        return a_candidate->status > a_current->status;

    return a_candidate->rssi_dbm > a_current->rssi_dbm;
}

static const characterization_ap_view_t *
select_internet_candidate( characterization_ap_view_t *a_views, size_t a_count )
{
    const characterization_ap_view_t *selected = NULL;

    for( size_t index = 0U; index < a_count; ++index )
    {
        const characterization_ap_view_t *candidate = &a_views[ index ];

        /*
         * OTA and other internet consumers require a validated green result.
         * Yellow explicitly means unrestricted outbound connectivity is not
         * established and therefore is not suitable for update traffic.
         */
        if( !candidate->characterized || CHARACTERIZATION_STATUS_GREEN != candidate->status )
            continue;

        if( better_candidate( candidate, selected ) )
            selected = candidate;
    }

    return selected;
}

esp_err_t connectivity_service_init( void )
{
    memset( &status, 0, sizeof( status ) );
    status.state = CONNECTIVITY_IDLE;
    return ESP_OK;
}

void connectivity_service_poll( void )
{
    connectivity_client_t client = requested_client();
    if( CONNECTIVITY_CLIENT_NONE == client )
    {
        status.client = CONNECTIVITY_CLIENT_NONE;
        status.state = CONNECTIVITY_IDLE;
        return;
    }

    hotspotter_wifi_status_t wifi;
    wifi_service_status( &wifi );

    characterization_ap_view_t views[ HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS ];
    size_t count =
        characterization_service_access_points( views, HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS );
    if( count > HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS )
        count = HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS;

    const characterization_ap_view_t *candidate = select_internet_candidate( views, count );
    status.client = client;

    if( NULL == candidate )
    {
        status.state = CONNECTIVITY_UNAVAILABLE;
        status.error = ESP_ERR_NOT_FOUND;
        memset( status.bssid, 0, sizeof( status.bssid ) );
        status.rssi_dbm = 0;
        status.user_added = false;
        return;
    }

    memcpy( status.bssid, candidate->bssid, sizeof( status.bssid ) );
    status.rssi_dbm = candidate->rssi_dbm;
    status.user_added = candidate->user_added;

    if( HOTSPOTTER_WIFI_CONNECTED == wifi.state &&
        0 == memcmp( wifi.bssid, candidate->bssid, sizeof( wifi.bssid ) ) )
    {
        status.state = CONNECTIVITY_CONNECTED;
        status.error = ESP_OK;
        return;
    }

    if( HOTSPOTTER_WIFI_CONNECTED == wifi.state )
    {
        status.state = CONNECTIVITY_CONNECTING;
        status.error = wifi_service_disconnect();
        return;
    }

    if( HOTSPOTTER_WIFI_CONNECTING == wifi.state || HOTSPOTTER_WIFI_SCANNING == wifi.state )
    {
        status.state = CONNECTIVITY_CONNECTING;
        status.error = ESP_OK;
        return;
    }

    const char *password = "";
    hotspotter_network_profile_t profile;
    if( candidate->user_added )
    {
        const esp_err_t profile_result = profile_service_get( candidate->profile_id, &profile );
        if( ESP_OK != profile_result )
        {
            status.state = CONNECTIVITY_FAILED;
            status.error = profile_result;
            return;
        }
        password = profile.password;
    }

    status.state = CONNECTIVITY_CONNECTING;
    status.error = wifi_service_connect( candidate->ssid, candidate->bssid, password );
    if( ESP_OK != status.error )
        status.state = CONNECTIVITY_FAILED;
}

esp_err_t connectivity_service_request( connectivity_client_t a_client )
{
    switch( a_client )
    {
        case CONNECTIVITY_CLIENT_UPDATE:
            update_requested = true;
            break;
        case CONNECTIVITY_CLIENT_CHARACTERIZATION:
            characterization_requested = true;
            break;
        case CONNECTIVITY_CLIENT_NONE:
        default:
            return ESP_ERR_INVALID_ARG;
    }

    connectivity_service_poll();
    return ESP_OK;
}

void connectivity_service_set_visible( connectivity_client_t a_client, bool a_visible )
{
    if( CONNECTIVITY_CLIENT_UPDATE == a_client )
        update_visible = a_visible;
    else if( CONNECTIVITY_CLIENT_CHARACTERIZATION == a_client )
        characterization_visible = a_visible;

    connectivity_service_poll();
}

void connectivity_service_release( connectivity_client_t a_client )
{
    if( CONNECTIVITY_CLIENT_UPDATE == a_client )
        update_requested = false;
    else if( CONNECTIVITY_CLIENT_CHARACTERIZATION == a_client )
        characterization_requested = false;

    connectivity_service_poll();
}

void connectivity_service_status( connectivity_status_t *a_status )
{
    if( NULL != a_status )
        *a_status = status;
}

bool connectivity_service_ready_for( connectivity_client_t a_client )
{
    return a_client == status.client && CONNECTIVITY_CONNECTED == status.state;
}
