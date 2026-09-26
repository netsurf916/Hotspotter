/**
    update_service.c : Hotspotter OTA update orchestration service
    Description: Uses connectivity arbitration plus RFScout-derived OTA catalog/acquisition services.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "update_service.h"

#include "apps/ota/ota_catalog.h"
#include "firmware_identity.h"
#include "services/connectivity/connectivity_service.h"
#include "services/update/ota_acquisition.h"

#include <stdio.h>
#include <string.h>

#define UPDATE_CATALOG_MAX_BYTES 32768U

static update_status_t status;
static bool check_requested;
static char catalog[ UPDATE_CATALOG_MAX_BYTES ];

static void set_failed( esp_err_t a_error )
{
    status.state = UPDATE_STATE_FAILED;
    status.error = a_error;
    connectivity_service_release( CONNECTIVITY_CLIENT_UPDATE );
}

esp_err_t update_service_init( void )
{
    memset( &status, 0, sizeof( status ) );
    status.state = UPDATE_STATE_IDLE;

    const hotspotter_firmware_identity_t *identity = firmware_identity();
    if( NULL != identity && NULL != identity->version )
        snprintf( status.current_version, sizeof( status.current_version ), "%s", identity->version );

    return ESP_OK;
}

esp_err_t update_service_check( void )
{
    if( UPDATE_STATE_CHECKING == status.state || UPDATE_STATE_DOWNLOADING == status.state )
        return ESP_ERR_INVALID_STATE;

    if( ota_acquisition_is_active() )
        return ESP_ERR_INVALID_STATE;

    memset( status.available_version, 0, sizeof( status.available_version ) );
    status.error = ESP_OK;
    status.state = UPDATE_STATE_WAITING_FOR_NETWORK;
    check_requested = true;

    return connectivity_service_request( CONNECTIVITY_CLIENT_UPDATE );
}

void update_service_poll( void )
{
    if( !check_requested )
        return;

    connectivity_status_t connectivity;
    connectivity_service_status( &connectivity );
    status.using_user_added_network = connectivity.user_added;

    if( !connectivity_service_ready_for( CONNECTIVITY_CLIENT_UPDATE ) )
    {
        status.state = UPDATE_STATE_WAITING_FOR_NETWORK;
        if( CONNECTIVITY_UNAVAILABLE == connectivity.state ||
            CONNECTIVITY_FAILED == connectivity.state )
            status.error = connectivity.error;
        return;
    }

    ota_acquisition_status_t acquisition;
    ota_acquisition_status( &acquisition );

    if( UPDATE_STATE_WAITING_FOR_NETWORK == status.state )
    {
        const esp_err_t result = ota_acquisition_begin_catalog();
        if( ESP_OK != result )
        {
            set_failed( result );
            check_requested = false;
            return;
        }

        status.state = UPDATE_STATE_CHECKING;
        status.error = ESP_OK;
        return;
    }

    if( UPDATE_STATE_CHECKING != status.state )
        return;

    if( OTA_ACQUISITION_FETCHING == acquisition.state ||
        OTA_ACQUISITION_IDLE == acquisition.state )
        return;

    if( OTA_ACQUISITION_FAILED == acquisition.state )
    {
        set_failed( acquisition.error );
        check_requested = false;
        return;
    }

    if( OTA_ACQUISITION_READY == acquisition.state )
    {
        size_t catalog_length = 0U;
        esp_err_t result =
            ota_acquisition_copy_catalog( catalog, sizeof( catalog ), &catalog_length );
        if( ESP_OK != result )
        {
            set_failed( result );
            check_requested = false;
            return;
        }

        ota_catalog_selection_t selection;
        memset( &selection, 0, sizeof( selection ) );
        result = ota_catalog_select(
            catalog, catalog_length, firmware_identity(), &selection );
        if( ESP_OK != result )
        {
            set_failed( result );
            check_requested = false;
            return;
        }

        if( OTA_CATALOG_UPDATE_AVAILABLE == selection.result )
        {
            status.state = UPDATE_STATE_AVAILABLE;
            snprintf( status.available_version,
                      sizeof( status.available_version ),
                      "%s",
                      selection.candidate.version );
        }
        else
        {
            status.state = UPDATE_STATE_CURRENT;
        }

        status.error = ESP_OK;
        check_requested = false;
        connectivity_service_release( CONNECTIVITY_CLIENT_UPDATE );
        (void)ota_acquisition_stop();
    }
}

void update_service_status( update_status_t *a_status )
{
    if( NULL != a_status )
        *a_status = status;
}
