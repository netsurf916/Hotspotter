/**
    ota_signed_metadata.h : Hotspotter signed OTA metadata parsing and matching
    Description: Pure checks shared by the device and the host tests: where a build's signed
                 metadata lives, whether a DER ECDSA signature is well formed, and whether the
                 signed metadata describes exactly the build the catalog offered.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#ifndef _HOTSPOTTER_OTA_SIGNED_METADATA_H_
#define _HOTSPOTTER_OTA_SIGNED_METADATA_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Packaged beside the application image by tools/package_release.py and signed in CI by
   tools/sign_release.py. */
#define OTA_SIGNED_METADATA_NAME "ota-image.json"
#define OTA_SIGNED_METADATA_SIGNATURE_NAME "ota-image.json.sig"
#define OTA_SIGNED_METADATA_MAX_BYTES 2048U
/* DER ECDSA P-256: a SEQUENCE of two INTEGERs of 1 to 33 bytes. */
#define OTA_SIGNATURE_DER_MIN_BYTES 8U
#define OTA_SIGNATURE_DER_MAX_BYTES 72U
#define OTA_SIGNATURE_RAW_BYTES 64U

typedef enum
{
    OTA_SIGNED_METADATA_OK = 0,
    OTA_SIGNED_METADATA_MALFORMED,
    OTA_SIGNED_METADATA_MISMATCH
} ota_signed_metadata_result_t;

/** @brief What the catalog offered and the running device needs; the signed metadata must
           agree with all of it. */
typedef struct
{
    const char *version;
    const char *commit;
    const char *artifact_path;
    const char *sha256;
    uint32_t artifact_size;
    const char *project;
    const char *hardware_target;
    const char *idf_target;
    const char *partition_layout;
} ota_signed_expectation_t;

/**
 * @brief Build the path of a file packaged beside an artifact.
 * @return false when the artifact path has no directory or the result does not fit.
 */
bool ota_signed_metadata_sibling( const char *a_artifact_path,
                                  const char *a_name,
                                  char *a_destination,
                                  size_t a_capacity );

/**
 * @brief Check signed `ota-image.json` text against the build the catalog offered.
 * @details Every field that decides what is installed must match: schema, project, hardware,
 *          ESP-IDF target, partition layout, version, commit, and the artifact's file name, size
 *          and SHA-256. Run this only on metadata whose signature has verified.
 */
ota_signed_metadata_result_t ota_signed_metadata_check(
    const char *a_json, size_t a_length, const ota_signed_expectation_t *a_expected );

/**
 * @brief Convert a strict DER ECDSA P-256 signature to the 64-byte r || s form PSA verifies.
 * @return false for anything but a minimal DER SEQUENCE of two positive INTEGERs of up to 32
 *         value bytes, with nothing after it.
 */
bool ota_signature_der_to_raw( const uint8_t *a_der,
                               size_t a_length,
                               uint8_t a_raw[ OTA_SIGNATURE_RAW_BYTES ] );

#endif // _HOTSPOTTER_OTA_SIGNED_METADATA_H_
