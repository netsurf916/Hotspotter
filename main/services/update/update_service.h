/**
    update_service.h : Hotspotter OTA update orchestration service
    Description: Owns stable checks, exact-build selection, download/install, and reboot orchestration.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "esp_err.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define UPDATE_BUILD_LABEL_MAX_LENGTH 95U
#define UPDATE_BUILD_VERSION_MAX_LENGTH 31U
#define UPDATE_BUILD_COMMIT_LENGTH 40U
#define UPDATE_MAX_BUILDS 32U

typedef enum
{
    UPDATE_STATE_IDLE = 0,
    UPDATE_STATE_WAITING_FOR_NETWORK,
    UPDATE_STATE_CHECKING,
    UPDATE_STATE_CURRENT,
    UPDATE_STATE_AVAILABLE,
    UPDATE_STATE_SIGNATURE, /* fetching and verifying the build's signed metadata */
    UPDATE_STATE_DOWNLOADING,
    UPDATE_STATE_VERIFYING,
    UPDATE_STATE_VALIDATED,
    UPDATE_STATE_REBOOTING,
    UPDATE_STATE_FAILED
} update_state_t;

/** Why the last install was refused or stopped on signing grounds. */
typedef enum
{
    UPDATE_SIGNATURE_OK = 0,
    UPDATE_SIGNATURE_UNSIGNED, /* the catalog lists no signed metadata for the build */
    UPDATE_SIGNATURE_INVALID,  /* missing, malformed, or not signed by the release key */
    UPDATE_SIGNATURE_MISMATCH  /* signed, but describes a different build */
} update_signature_t;

typedef enum
{
    UPDATE_BUILD_RELEASE = 0,
    UPDATE_BUILD_MAIN,
    UPDATE_BUILD_PULL_REQUEST
} update_build_kind_t;

typedef struct
{
    update_build_kind_t kind;
    const char *label;
    const char *version;
    const char *commit;
    int32_t pull_request;
    bool stable;
    bool draft;
    bool prerelease;
    bool signed_build; /* installable: the catalog names its signed metadata */
} update_build_info_t;

typedef struct
{
    update_state_t state;
    esp_err_t error;
    char current_version[ 32 ];
    char available_version[ 32 ];
    bool available_signed; /* the available release can be installed (it is signed) */
    bool using_user_added_network;
    bool catalog_ready;
    uint32_t bytes_downloaded;
    uint32_t expected_bytes;
    update_signature_t signature;
} update_status_t;

esp_err_t update_service_init( void );
void update_service_poll( void );

/** Check the catalog for a newer published non-prerelease release. Also refreshes the build list. */
esp_err_t update_service_check( void );

/**
 * Install the stable release selected by the most recent successful catalog check.
 * Only signed builds install: an unsigned one is refused with ESP_ERR_NOT_SUPPORTED. The build's
 * signed metadata is verified with the release key before any of the image is downloaded.
 */
esp_err_t update_service_install_available( void );

/** Install one exact compatible build from the current catalog, including main/PR/draft/prerelease.
    Signed builds only, as update_service_install_available(). */
esp_err_t update_service_install_build( size_t a_index );

/** Cancel catalog acquisition or an uncommitted install and release connectivity ownership. */
esp_err_t update_service_cancel( void );

void update_service_status( update_status_t *a_status );
size_t update_service_build_count( void );

/**
 * Return a lightweight borrowed view of one catalog build.
 *
 * String pointers remain valid until the catalog is refreshed or the update
 * service is reinitialized.
 */
bool update_service_build_at( size_t a_index, update_build_info_t *a_build );
