/**
    ota_acquisition.h : Hotspotter cancellable HTTPS OTA acquisition service
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#ifndef _HOTSPOTTER_OTA_ACQUISITION_H_
#define _HOTSPOTTER_OTA_ACQUISITION_H_

#include "ota_signed_metadata.h"

#include "esp_err.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum
{
    OTA_ACQUISITION_KIND_NONE = 0,
    OTA_ACQUISITION_KIND_CATALOG,
    OTA_ACQUISITION_KIND_FIRMWARE
} ota_acquisition_kind_t;

typedef enum
{
    OTA_ACQUISITION_IDLE = 0,
    OTA_ACQUISITION_FETCHING,
    OTA_ACQUISITION_READY,
    OTA_ACQUISITION_FAILED
} ota_acquisition_state_t;

/** How far a firmware acquisition has got in proving the build is signed. */
typedef enum
{
    OTA_ACQUISITION_SIGNATURE_NONE = 0, /* a catalog, or not started */
    OTA_ACQUISITION_SIGNATURE_CHECKING, /* fetching and verifying the signed metadata */
    OTA_ACQUISITION_SIGNATURE_VERIFIED, /* signed by the release key and matches the catalog */
    OTA_ACQUISITION_SIGNATURE_INVALID,  /* missing, malformed, or not the release key's */
    OTA_ACQUISITION_SIGNATURE_MISMATCH  /* signed, but describes another build */
} ota_acquisition_signature_t;

typedef struct
{
    ota_acquisition_kind_t kind;
    ota_acquisition_state_t state;
    esp_err_t error;
    int http_status;
    size_t length;
    uint32_t generation;
    ota_acquisition_signature_t signature;
} ota_acquisition_status_t;

esp_err_t ota_acquisition_begin_catalog( void );
/**
 * @brief Fetch a build's signed metadata, verify it with the release key and check it against
 *        @p a_expected, then open the OTA installer and stream the application image into it.
 * @details The installer is not opened (which erases the inactive partition) and no firmware
 *          byte is requested until the signature verifies and the signed metadata matches; the
 *          installer then checks the streamed image's size and SHA-256, which are the signed
 *          values. The caller must not open the installer itself, and aborts it on failure. The
 *          metadata and its signature are fetched from beside the artifact (see
 *          ota_signed_metadata_sibling()).
 */
esp_err_t ota_acquisition_begin_firmware( const ota_signed_expectation_t *a_expected );
void ota_acquisition_status( ota_acquisition_status_t *a_status );
esp_err_t ota_acquisition_copy_catalog( char *a_destination, size_t a_capacity, size_t *a_length );
esp_err_t ota_acquisition_stop( void );
bool ota_acquisition_is_active( void );

#endif // _HOTSPOTTER_OTA_ACQUISITION_H_
