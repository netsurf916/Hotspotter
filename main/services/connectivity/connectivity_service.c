/**
    connectivity_service.c : Hotspotter connectivity arbitration service
    Description: Ranks visible characterized networks and arbitrates station ownership.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "connectivity_service.h"

#include "services/characterization/characterization_service.h"
#include "services/memory/memory.h"
#include "services/profile/profile_service.h"
#include "services/wireless/wifi_service.h"

#include <stdio.h>
#include <string.h>

static connectivity_status_t status;
static bool update_requested;
static bool characterization_requested;
static bool update_visible;
static bool characterization_visible;
static bool characterization_target_valid;
static connectivity_target_t characterization_target;
static bool association_started;
static uint8_t association_bssid[ 6 ];
static characterization_ap_view_t *candidate_views;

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
        if( !candidate->characterized || CHARACTERIZATION_STATUS_GREEN != candidate->status )
            continue;
        if( better_candidate( candidate, selected ) )
            selected = candidate;
    }

    return selected;
}

static void reset_association_attempt( void )
{
    association_started = false;
    memset( association_bssid, 0, sizeof( association_bssid ) );
}

static void select_status_target( const connectivity_target_t *a_target )
{
    if( NULL == a_target )
        return;

    const bool changed = 0 != memcmp( status.bssid, a_target->bssid, sizeof( status.bssid ) );
    memcpy( status.bssid, a_target->bssid, sizeof( status.bssid ) );
    status.rssi_dbm = a_target->rssi_dbm;
    status.user_added = a_target->user_added;
    if( changed )
        reset_association_attempt();
}

static esp_err_t resolve_password( const connectivity_target_t *a_target,
                                   hotspotter_network_profile_t *a_profile,
                                   const char **a_password )
{
    if( NULL == a_target || NULL == a_profile || NULL == a_password )
        return ESP_ERR_INVALID_ARG;

    *a_password = "";
    if( '\0' == a_target->profile_id[ 0 ] )
        return ESP_OK;

    const esp_err_t result = profile_service_get( a_target->profile_id, a_profile );
    if( ESP_OK == result )
        *a_password = a_profile->password;
    return result;
}

static void drive_target_connection( connectivity_client_t a_client,
                                     const connectivity_target_t *a_target,
                                     const hotspotter_wifi_status_t *a_wifi )
{
    status.client = a_client;
    select_status_target( a_target );

    if( HOTSPOTTER_WIFI_CONNECTED == a_wifi->state &&
        0 == memcmp( a_wifi->bssid, a_target->bssid, sizeof( a_wifi->bssid ) ) )
    {
        status.state = CONNECTIVITY_CONNECTED;
        status.error = ESP_OK;
        return;
    }

    if( HOTSPOTTER_WIFI_CONNECTED == a_wifi->state )
    {
        reset_association_attempt();
        status.state = CONNECTIVITY_CONNECTING;
        status.error = wifi_service_disconnect();
        return;
    }

    if( HOTSPOTTER_WIFI_CONNECTING == a_wifi->state || HOTSPOTTER_WIFI_SCANNING == a_wifi->state )
    {
        status.state = CONNECTIVITY_CONNECTING;
        status.error = ESP_OK;
        return;
    }

    if( association_started )
    {
        status.state = CONNECTIVITY_FAILED;
        status.error = ESP_FAIL;
        return;
    }

    hotspotter_network_profile_t profile;
    const char *password = "";
    const esp_err_t profile_result = resolve_password( a_target, &profile, &password );
    if( ESP_OK != profile_result )
    {
        status.state = CONNECTIVITY_FAILED;
        status.error = profile_result;
        return;
    }

    association_started = true;
    memcpy( association_bssid, a_target->bssid, sizeof( association_bssid ) );
    status.state = CONNECTIVITY_CONNECTING;
    status.error = wifi_service_connect( a_target->ssid, a_target->bssid, password );
    if( ESP_OK != status.error )
        status.state = CONNECTIVITY_FAILED;
}

static bool build_update_target( connectivity_target_t *a_target )
{
    if( NULL == a_target )
        return false;

    if( NULL == candidate_views )
        return false;

    size_t count = characterization_service_access_points(
        candidate_views, HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS );
    if( count > HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS )
        count = HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS;

    const characterization_ap_view_t *candidate =
        select_internet_candidate( candidate_views, count );
    if( NULL == candidate )
        return false;

    memset( a_target, 0, sizeof( *a_target ) );
    snprintf( a_target->ssid, sizeof( a_target->ssid ), "%s", candidate->ssid );
    memcpy( a_target->bssid, candidate->bssid, sizeof( a_target->bssid ) );
    snprintf( a_target->profile_id, sizeof( a_target->profile_id ), "%s", candidate->profile_id );
    a_target->rssi_dbm = candidate->rssi_dbm;
    a_target->user_added = candidate->user_added;
    return true;
}

esp_err_t connectivity_service_init( void )
{
    candidate_views = memory_calloc( MEMORY_OWNER_CONNECTIVITY,
                                     HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS,
                                     sizeof( *candidate_views ) );
    if( NULL == candidate_views )
        return ESP_ERR_NO_MEM;

    memset( &status, 0, sizeof( status ) );
    memset( &characterization_target, 0, sizeof( characterization_target ) );
    status.state = CONNECTIVITY_IDLE;
    reset_association_attempt();
    return ESP_OK;
}

void connectivity_service_poll( void )
{
    const connectivity_client_t client = requested_client();

    hotspotter_wifi_status_t wifi;
    wifi_service_status( &wifi );

    if( CONNECTIVITY_CLIENT_NONE == client )
    {
        if( HOTSPOTTER_WIFI_CONNECTED == wifi.state || HOTSPOTTER_WIFI_CONNECTING == wifi.state )
            (void)wifi_service_disconnect();

        status.client = CONNECTIVITY_CLIENT_NONE;
        status.state = CONNECTIVITY_IDLE;
        status.error = ESP_OK;
        reset_association_attempt();
        return;
    }

    connectivity_target_t target;
    memset( &target, 0, sizeof( target ) );

    if( CONNECTIVITY_CLIENT_CHARACTERIZATION == client )
    {
        if( !characterization_target_valid )
        {
            status.client = client;
            status.state = CONNECTIVITY_UNAVAILABLE;
            status.error = ESP_ERR_NOT_FOUND;
            return;
        }
        target = characterization_target;
    }
    else if( !build_update_target( &target ) )
    {
        status.client = client;
        status.state = CONNECTIVITY_UNAVAILABLE;
        status.error = ESP_ERR_NOT_FOUND;
        reset_association_attempt();
        return;
    }

    drive_target_connection( client, &target, &wifi );
}

esp_err_t connectivity_service_request( connectivity_client_t a_client )
{
    if( CONNECTIVITY_CLIENT_UPDATE == a_client )
        update_requested = true;
    else if( CONNECTIVITY_CLIENT_CHARACTERIZATION == a_client )
        characterization_requested = true;
    else
        return ESP_ERR_INVALID_ARG;

    reset_association_attempt();
    connectivity_service_poll();
    return ESP_OK;
}

esp_err_t connectivity_service_request_target( connectivity_client_t a_client,
                                               const connectivity_target_t *a_target )
{
    if( CONNECTIVITY_CLIENT_CHARACTERIZATION != a_client || NULL == a_target ||
        '\0' == a_target->ssid[ 0 ] )
        return ESP_ERR_INVALID_ARG;

    characterization_target = *a_target;
    characterization_target_valid = true;
    characterization_requested = true;
    reset_association_attempt();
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
    {
        characterization_requested = false;
        characterization_target_valid = false;
        memset( &characterization_target, 0, sizeof( characterization_target ) );
    }

    reset_association_attempt();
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
