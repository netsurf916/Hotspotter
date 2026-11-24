/**
    update_service.c : Hotspotter OTA update orchestration service
    Description: Owns catalog selection, exact-build install, and OTA reboot flow.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "update_service.h"

#include "apps/ota/ota_catalog.h"
#include "firmware_identity.h"
#include "services/connectivity/connectivity_service.h"
#include "services/update/ota_acquisition.h"
#include "services/update/ota_installer.h"

#include "esp_system.h"
#include "esp_timer.h"

#include <stdio.h>
#include <string.h>

#define UPDATE_CATALOG_MAX_BYTES 32768U
#define UPDATE_VALIDATED_DISPLAY_US 1500000LL
#define UPDATE_REBOOTING_DISPLAY_US 500000LL

typedef enum
{
    UPDATE_OPERATION_NONE = 0,
    UPDATE_OPERATION_CHECK,
    UPDATE_OPERATION_INSTALL
} update_operation_t;

static update_status_t status;
static update_operation_t operation;
static char catalog[ UPDATE_CATALOG_MAX_BYTES ];
static ota_catalog_selection_t catalog_selection;
static ota_catalog_build_t catalog_builds[ UPDATE_MAX_BUILDS ];
static size_t catalog_build_count;
static ota_catalog_candidate_t pending_candidate;
static bool pending_candidate_valid;
static uint32_t last_acquisition_generation;
static uint32_t last_installer_generation;
static int64_t state_entered_us;

static void release_connectivity( void )
{
    connectivity_service_release( CONNECTIVITY_CLIENT_UPDATE );
}

static void clear_install_runtime( void )
{
    pending_candidate_valid = false;
    memset( &pending_candidate, 0, sizeof( pending_candidate ) );
}

static void set_failed( esp_err_t a_error )
{
    status.state = UPDATE_STATE_FAILED;
    status.error = a_error;
    operation = UPDATE_OPERATION_NONE;
    (void)ota_acquisition_stop();
    (void)ota_installer_abort();
    clear_install_runtime();
    release_connectivity();
}

static void refresh_progress( void )
{
    ota_installer_status_t installer;
    ota_installer_status( &installer );
    status.bytes_downloaded = installer.bytes_written;
    status.expected_bytes = installer.expected_size;
}

static esp_err_t request_connectivity( update_operation_t a_operation )
{
    if( UPDATE_OPERATION_NONE != operation || ota_acquisition_is_active() ||
        ota_installer_is_active() )
        return ESP_ERR_INVALID_STATE;

    operation = a_operation;
    status.state = UPDATE_STATE_WAITING_FOR_NETWORK;
    status.error = ESP_OK;
    status.bytes_downloaded = 0U;
    status.expected_bytes = 0U;
    status.signature = UPDATE_SIGNATURE_OK;

    const esp_err_t result = connectivity_service_request( CONNECTIVITY_CLIENT_UPDATE );
    if( ESP_OK != result )
    {
        operation = UPDATE_OPERATION_NONE;
        status.state = UPDATE_STATE_FAILED;
        status.error = result;
    }
    return result;
}

static esp_err_t begin_catalog_check( void )
{
    const esp_err_t result = ota_acquisition_begin_catalog();
    if( ESP_OK != result )
        return result;

    status.state = UPDATE_STATE_CHECKING;
    status.error = ESP_OK;
    return ESP_OK;
}

static esp_err_t process_catalog( void )
{
    size_t catalog_length = 0U;
    esp_err_t result = ota_acquisition_copy_catalog( catalog, sizeof( catalog ), &catalog_length );
    if( ESP_OK != result )
        return result;

    memset( &catalog_selection, 0, sizeof( catalog_selection ) );
    catalog_build_count = 0U;
    result = ota_catalog_select( catalog, catalog_length, firmware_identity(), &catalog_selection );
    if( ESP_OK == result )
        result = ota_catalog_list( catalog,
                                   catalog_length,
                                   firmware_identity(),
                                   catalog_builds,
                                   UPDATE_MAX_BUILDS,
                                   &catalog_build_count );
    if( ESP_OK != result )
        return result;

    status.catalog_ready = true;
    memset( status.available_version, 0, sizeof( status.available_version ) );
    if( OTA_CATALOG_UPDATE_AVAILABLE == catalog_selection.result )
    {
        status.state = UPDATE_STATE_AVAILABLE;
        snprintf( status.available_version,
                  sizeof( status.available_version ),
                  "%s",
                  catalog_selection.candidate.version );
        status.available_signed = catalog_selection.candidate.signed_metadata;
    }
    else
        status.state = UPDATE_STATE_CURRENT;

    status.error = ESP_OK;
    return ESP_OK;
}

static esp_err_t begin_install( void )
{
    if( !pending_candidate_valid )
        return ESP_ERR_INVALID_STATE;

    const hotspotter_firmware_identity_t *running = firmware_identity();
    if( NULL == running )
        return ESP_ERR_INVALID_STATE;
    const ota_signed_expectation_t expected = {
        .version = pending_candidate.version,
        .commit = pending_candidate.commit,
        .artifact_path = pending_candidate.artifact_path,
        .sha256 = pending_candidate.sha256,
        .artifact_size = pending_candidate.artifact_size,
        .project = running->project,
        .hardware_target = running->hardware_target,
        .idf_target = running->idf_target,
        .partition_layout = running->partition_layout,
    };

    /* The acquisition opens the installer itself, once the signed metadata has verified. */
    const esp_err_t result = ota_acquisition_begin_firmware( &expected );
    if( ESP_OK != result )
        return result;

    status.state = UPDATE_STATE_SIGNATURE;
    status.bytes_downloaded = 0U;
    status.expected_bytes = pending_candidate.artifact_size;
    status.error = ESP_OK;
    return ESP_OK;
}

static esp_err_t finish_install( void )
{
    status.state = UPDATE_STATE_VERIFYING;
    esp_err_t result = ota_installer_finish();
    if( ESP_OK == result )
        result = ota_installer_commit();
    if( ESP_OK != result )
        return result;

    status.state = UPDATE_STATE_VALIDATED;
    status.error = ESP_OK;
    state_entered_us = esp_timer_get_time();
    (void)ota_acquisition_stop();
    release_connectivity();
    return ESP_OK;
}

esp_err_t update_service_init( void )
{
    memset( &status, 0, sizeof( status ) );
    memset( &catalog_selection, 0, sizeof( catalog_selection ) );
    memset( catalog_builds, 0, sizeof( catalog_builds ) );
    clear_install_runtime();
    catalog_build_count = 0U;
    operation = UPDATE_OPERATION_NONE;
    last_acquisition_generation = 0U;
    last_installer_generation = 0U;
    state_entered_us = 0LL;
    status.state = UPDATE_STATE_IDLE;

    const hotspotter_firmware_identity_t *identity = firmware_identity();
    if( NULL != identity && NULL != identity->version )
        snprintf(
            status.current_version, sizeof( status.current_version ), "%s", identity->version );

    ota_acquisition_status_t acquisition;
    ota_acquisition_status( &acquisition );
    last_acquisition_generation = acquisition.generation;

    ota_installer_status_t installer;
    ota_installer_status( &installer );
    last_installer_generation = installer.generation;
    return ESP_OK;
}

esp_err_t update_service_check( void )
{
    if( UPDATE_OPERATION_NONE != operation || ota_acquisition_is_active() ||
        ota_installer_is_active() )
        return ESP_ERR_INVALID_STATE;

    memset( status.available_version, 0, sizeof( status.available_version ) );
    status.catalog_ready = false;
    status.error = ESP_OK;
    return request_connectivity( UPDATE_OPERATION_CHECK );
}

esp_err_t update_service_install_available( void )
{
    if( !status.catalog_ready || OTA_CATALOG_UPDATE_AVAILABLE != catalog_selection.result )
        return ESP_ERR_NOT_FOUND;

    if( !catalog_selection.candidate.signed_metadata )
    {
        status.signature = UPDATE_SIGNATURE_UNSIGNED;
        return ESP_ERR_NOT_SUPPORTED;
    }

    pending_candidate = catalog_selection.candidate;
    pending_candidate_valid = true;
    const esp_err_t result = request_connectivity( UPDATE_OPERATION_INSTALL );
    if( ESP_OK != result )
        clear_install_runtime();
    return result;
}

esp_err_t update_service_install_build( size_t a_index )
{
    if( !status.catalog_ready || a_index >= catalog_build_count )
        return ESP_ERR_NOT_FOUND;

    if( !catalog_builds[ a_index ].candidate.signed_metadata )
    {
        status.signature = UPDATE_SIGNATURE_UNSIGNED;
        return ESP_ERR_NOT_SUPPORTED;
    }

    pending_candidate = catalog_builds[ a_index ].candidate;
    pending_candidate_valid = true;
    const esp_err_t result = request_connectivity( UPDATE_OPERATION_INSTALL );
    if( ESP_OK != result )
        clear_install_runtime();
    return result;
}

esp_err_t update_service_cancel( void )
{
    if( UPDATE_STATE_VALIDATED == status.state || UPDATE_STATE_REBOOTING == status.state )
        return ESP_ERR_INVALID_STATE;

    if( UPDATE_OPERATION_NONE == operation && !ota_acquisition_is_active() &&
        !ota_installer_is_active() )
        return ESP_OK;

    esp_err_t result = ota_acquisition_stop();
    const esp_err_t installer_result = ota_installer_abort();
    if( ESP_OK == result )
        result = installer_result;

    operation = UPDATE_OPERATION_NONE;
    clear_install_runtime();
    release_connectivity();
    status.bytes_downloaded = 0U;
    status.expected_bytes = 0U;
    if( ESP_OK == result )
    {
        status.state = status.catalog_ready
                           ? ( OTA_CATALOG_UPDATE_AVAILABLE == catalog_selection.result
                                   ? UPDATE_STATE_AVAILABLE
                                   : UPDATE_STATE_CURRENT )
                           : UPDATE_STATE_IDLE;
        status.error = ESP_OK;
    }
    else
    {
        status.state = UPDATE_STATE_FAILED;
        status.error = result;
    }
    return result;
}

void update_service_poll( void )
{
    if( UPDATE_OPERATION_NONE == operation )
        return;

    const int64_t now = esp_timer_get_time();
    if( UPDATE_STATE_VALIDATED == status.state )
    {
        if( now - state_entered_us >= UPDATE_VALIDATED_DISPLAY_US )
        {
            status.state = UPDATE_STATE_REBOOTING;
            state_entered_us = now;
        }
        return;
    }
    if( UPDATE_STATE_REBOOTING == status.state )
    {
        if( now - state_entered_us >= UPDATE_REBOOTING_DISPLAY_US )
            esp_restart();
        return;
    }

    connectivity_status_t connectivity;
    connectivity_service_status( &connectivity );
    status.using_user_added_network = connectivity.user_added;

    if( UPDATE_STATE_WAITING_FOR_NETWORK == status.state )
    {
        if( !connectivity_service_ready_for( CONNECTIVITY_CLIENT_UPDATE ) )
        {
            if( CONNECTIVITY_UNAVAILABLE == connectivity.state ||
                CONNECTIVITY_FAILED == connectivity.state )
                status.error = connectivity.error;
            return;
        }

        const esp_err_t result =
            UPDATE_OPERATION_CHECK == operation ? begin_catalog_check() : begin_install();
        if( ESP_OK != result )
            set_failed( result );
        return;
    }

    ota_installer_status_t installer;
    ota_installer_status( &installer );
    if( installer.generation != last_installer_generation )
    {
        last_installer_generation = installer.generation;
        refresh_progress();
        if( OTA_INSTALLER_FAILED == installer.state )
        {
            set_failed( installer.error );
            return;
        }
    }
    else if( UPDATE_STATE_DOWNLOADING == status.state )
        refresh_progress();

    ota_acquisition_status_t acquisition;
    ota_acquisition_status( &acquisition );
    if( UPDATE_STATE_SIGNATURE == status.state &&
        OTA_ACQUISITION_SIGNATURE_VERIFIED == acquisition.signature )
    {
        status.state = UPDATE_STATE_DOWNLOADING;
        refresh_progress();
    }
    if( acquisition.generation == last_acquisition_generation )
        return;
    last_acquisition_generation = acquisition.generation;

    if( OTA_ACQUISITION_FAILED == acquisition.state )
    {
        set_failed( acquisition.error );
        if( OTA_ACQUISITION_SIGNATURE_INVALID == acquisition.signature )
            status.signature = UPDATE_SIGNATURE_INVALID;
        else if( OTA_ACQUISITION_SIGNATURE_MISMATCH == acquisition.signature )
            status.signature = UPDATE_SIGNATURE_MISMATCH;
        return;
    }
    if( OTA_ACQUISITION_READY != acquisition.state )
        return;

    if( UPDATE_OPERATION_CHECK == operation && OTA_ACQUISITION_KIND_CATALOG == acquisition.kind )
    {
        const esp_err_t result = process_catalog();
        (void)ota_acquisition_stop();
        operation = UPDATE_OPERATION_NONE;
        release_connectivity();
        if( ESP_OK != result )
        {
            status.state = UPDATE_STATE_FAILED;
            status.error = result;
        }
        return;
    }

    if( UPDATE_OPERATION_INSTALL == operation && OTA_ACQUISITION_KIND_FIRMWARE == acquisition.kind )
    {
        const esp_err_t result = finish_install();
        if( ESP_OK != result )
            set_failed( result );
    }
}

void update_service_status( update_status_t *a_status )
{
    if( NULL != a_status )
        *a_status = status;
}

size_t update_service_build_count( void )
{
    return status.catalog_ready ? catalog_build_count : 0U;
}

bool update_service_build_at( size_t a_index, update_build_info_t *a_build )
{
    if( NULL == a_build || !status.catalog_ready || a_index >= catalog_build_count )
        return false;

    const ota_catalog_build_t *source = &catalog_builds[ a_index ];
    memset( a_build, 0, sizeof( *a_build ) );
    switch( source->kind )
    {
        case OTA_CATALOG_BUILD_MAIN:
            a_build->kind = UPDATE_BUILD_MAIN;
            break;
        case OTA_CATALOG_BUILD_PULL_REQUEST:
            a_build->kind = UPDATE_BUILD_PULL_REQUEST;
            break;
        case OTA_CATALOG_BUILD_RELEASE:
        default:
            a_build->kind = UPDATE_BUILD_RELEASE;
            break;
    }
    a_build->label = source->label;
    a_build->version = source->candidate.version;
    a_build->commit = source->candidate.commit;
    a_build->pull_request = source->pull_request;
    a_build->stable = source->stable;
    a_build->draft = source->draft;
    a_build->prerelease = source->prerelease;
    a_build->signed_build = source->candidate.signed_metadata;
    return true;
}
