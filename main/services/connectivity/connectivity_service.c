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
static bool upload_requested;
static bool upload_target_valid;
static uint8_t upload_bssid[ 6 ];
static bool characterization_requested;
static bool update_visible;
static bool characterization_visible;
static bool characterization_target_valid;
static uint8_t characterization_bssid[ 6 ];
static bool association_started;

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
        case CONNECTIVITY_CLIENT_UPLOAD:
            /* An upload is an explicit or Home-triggered action and holds the radio. */
            priority = 300;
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
    if( upload_requested &&
        client_priority( CONNECTIVITY_CLIENT_UPLOAD ) > client_priority( selected ) )
        selected = CONNECTIVITY_CLIENT_UPLOAD;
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

static const characterization_ap_view_t *select_internet_candidate( void )
{
    const characterization_ap_view_t *selected = NULL;
    const size_t count = characterization_service_access_point_count();

    for( size_t index = 0U; index < count; ++index )
    {
        const characterization_ap_view_t *candidate =
            characterization_service_access_point_at( index );
        if( NULL == candidate || !candidate->characterized ||
            CHARACTERIZATION_STATUS_GREEN != candidate->status )
            continue;

        if( better_candidate( candidate, selected ) )
            selected = candidate;
    }

    return selected;
}

static void reset_association_attempt( void )
{
    association_started = false;
}

static void select_status_target( const characterization_ap_view_t *a_target )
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

static esp_err_t resolve_password( const characterization_ap_view_t *a_target,
                                   const char **a_password )
{
    if( NULL == a_target || NULL == a_password )
        return ESP_ERR_INVALID_ARG;

    *a_password = "";
    if( '\0' == a_target->profile_id[ 0 ] )
        return ESP_OK;

    const hotspotter_network_profile_t *profile = profile_service_get( a_target->profile_id );
    if( NULL == profile )
        return ESP_ERR_NOT_FOUND;

    *a_password = profile->password;
    return ESP_OK;
}

static void drive_target_connection( connectivity_client_t a_client,
                                     const characterization_ap_view_t *a_target,
                                     const hotspotter_wifi_status_t *a_wifi )
{
    status.client = a_client;
    select_status_target( a_target );

    if( HOTSPOTTER_WIFI_CONNECTED == a_wifi->state &&
        0 == memcmp( a_wifi->bssid, a_target->bssid, sizeof( a_wifi->bssid ) ) &&
        0 == strncmp( a_wifi->ssid, a_target->ssid, sizeof( a_wifi->ssid ) ) )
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

    const char *password = "";
    const esp_err_t profile_result = resolve_password( a_target, &password );
    if( ESP_OK != profile_result )
    {
        status.state = CONNECTIVITY_FAILED;
        status.error = profile_result;
        return;
    }

    association_started = true;
    status.state = CONNECTIVITY_CONNECTING;
    status.error = wifi_service_connect( a_target->ssid,
                                         a_target->bssid,
                                         password,
                                         a_target->auth_mode,
                                         CONNECTIVITY_CLIENT_CHARACTERIZATION == a_client );
    if( ESP_OK != status.error )
        status.state = CONNECTIVITY_FAILED;
}

esp_err_t connectivity_service_init( void )
{
    memset( &status, 0, sizeof( status ) );
    memset( characterization_bssid, 0, sizeof( characterization_bssid ) );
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

    const characterization_ap_view_t *target = NULL;
    if( CONNECTIVITY_CLIENT_CHARACTERIZATION == client )
    {
        if( characterization_target_valid )
            target = characterization_service_access_point_find( characterization_bssid );
    }
    else if( CONNECTIVITY_CLIENT_UPLOAD == client && upload_target_valid )
        target = characterization_service_access_point_find( upload_bssid );
    else
        target = select_internet_candidate();

    if( NULL == target )
    {
        status.client = client;
        status.state = CONNECTIVITY_UNAVAILABLE;
        status.error = ESP_ERR_NOT_FOUND;
        reset_association_attempt();
        return;
    }

    drive_target_connection( client, target, &wifi );
}

esp_err_t connectivity_service_request( connectivity_client_t a_client )
{
    if( CONNECTIVITY_CLIENT_UPDATE == a_client )
        update_requested = true;
    else if( CONNECTIVITY_CLIENT_CHARACTERIZATION == a_client )
        characterization_requested = true;
    else if( CONNECTIVITY_CLIENT_UPLOAD == a_client )
    {
        upload_requested = true;
        upload_target_valid = false;
    }
    else
        return ESP_ERR_INVALID_ARG;

    reset_association_attempt();
    connectivity_service_poll();
    return ESP_OK;
}

esp_err_t connectivity_service_request_target( connectivity_client_t a_client,
                                               const uint8_t a_bssid[ 6 ] )
{
    if( NULL == a_bssid )
        return ESP_ERR_INVALID_ARG;
    if( CONNECTIVITY_CLIENT_UPLOAD == a_client )
    {
        memcpy( upload_bssid, a_bssid, sizeof( upload_bssid ) );
        upload_target_valid = true;
        upload_requested = true;
        reset_association_attempt();
        connectivity_service_poll();
        return ESP_OK;
    }
    if( CONNECTIVITY_CLIENT_CHARACTERIZATION != a_client )
        return ESP_ERR_INVALID_ARG;

    memcpy( characterization_bssid, a_bssid, sizeof( characterization_bssid ) );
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
    else if( CONNECTIVITY_CLIENT_UPLOAD == a_client )
    {
        upload_requested = false;
        upload_target_valid = false;
        memset( upload_bssid, 0, sizeof( upload_bssid ) );
    }
    else if( CONNECTIVITY_CLIENT_CHARACTERIZATION == a_client )
    {
        characterization_requested = false;
        characterization_target_valid = false;
        memset( characterization_bssid, 0, sizeof( characterization_bssid ) );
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
