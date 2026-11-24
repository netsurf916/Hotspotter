/**
    ota_signature.h : Hotspotter release-key signature verification
    Description: Verifies DER ECDSA P-256 / SHA-256 signatures made by the CI release key, whose
                 public half is embedded at build time from tools/release-signing-public-key.pem.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#ifndef _HOTSPOTTER_OTA_SIGNATURE_H_
#define _HOTSPOTTER_OTA_SIGNATURE_H_

#include "esp_err.h"

#include <stddef.h>
#include <stdint.h>

/**
 * @brief Verify a DER ECDSA-SHA256 signature over a message with the embedded release key.
 * @return ESP_OK when it verifies, ESP_ERR_INVALID_CRC when the signature is malformed or does
 *         not match, or another error when the crypto service fails.
 */
esp_err_t ota_signature_verify( const uint8_t *a_message,
                                size_t a_message_length,
                                const uint8_t *a_signature,
                                size_t a_signature_length );

/** @brief SHA-256 of the embedded release public key (DER), as lower-case hex. */
const char *ota_signature_key_fingerprint( void );

#endif // _HOTSPOTTER_OTA_SIGNATURE_H_
