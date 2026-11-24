/**
    ota_signature.c : Hotspotter release-key signature verification
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "ota_signature.h"

#include "ota_signed_metadata.h"
#include "release_public_key.h"

#include "esp_log.h"
#include "psa/crypto.h"

static const char *TAG = "ota_signature";

esp_err_t ota_signature_verify( const uint8_t *a_message,
                                size_t a_message_length,
                                const uint8_t *a_signature,
                                size_t a_signature_length )
{
    if( NULL == a_message || NULL == a_signature )
    {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t raw[ OTA_SIGNATURE_RAW_BYTES ];
    if( !ota_signature_der_to_raw( a_signature, a_signature_length, raw ) )
    {
        ESP_LOGW(
            TAG, "Signature is not DER ECDSA P-256 (%u bytes)", (unsigned)a_signature_length );
        return ESP_ERR_INVALID_CRC;
    }
    if( PSA_SUCCESS != psa_crypto_init() )
    {
        return ESP_FAIL;
    }

    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type( &attributes, PSA_KEY_TYPE_ECC_PUBLIC_KEY( PSA_ECC_FAMILY_SECP_R1 ) );
    psa_set_key_bits( &attributes, 256U );
    psa_set_key_algorithm( &attributes, PSA_ALG_ECDSA( PSA_ALG_SHA_256 ) );
    psa_set_key_usage_flags( &attributes, PSA_KEY_USAGE_VERIFY_MESSAGE );
    psa_key_id_t key = PSA_KEY_ID_NULL;
    psa_status_t status = psa_import_key(
        &attributes, hotspotter_release_key_point, sizeof( hotspotter_release_key_point ), &key );
    psa_reset_key_attributes( &attributes );
    if( PSA_SUCCESS != status )
    {
        ESP_LOGE( TAG, "Release key import failed: %d", (int)status );
        return ESP_FAIL;
    }

    status = psa_verify_message(
        key, PSA_ALG_ECDSA( PSA_ALG_SHA_256 ), a_message, a_message_length, raw, sizeof( raw ) );
    (void)psa_destroy_key( key );
    if( PSA_SUCCESS == status )
    {
        return ESP_OK;
    }
    ESP_LOGW( TAG,
              "Signature does not verify with release key %.16s: %d",
              HOTSPOTTER_RELEASE_KEY_FINGERPRINT,
              (int)status );
    return PSA_ERROR_INVALID_SIGNATURE == status ? ESP_ERR_INVALID_CRC : ESP_FAIL;
}

const char *ota_signature_key_fingerprint( void )
{
    return HOTSPOTTER_RELEASE_KEY_FINGERPRINT;
}
