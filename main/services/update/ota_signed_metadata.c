/**
    ota_signed_metadata.c : Hotspotter signed OTA metadata parsing and matching
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "ota_signed_metadata.h"

#include "cJSON.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#define DER_SEQUENCE 0x30U
#define DER_INTEGER 0x02U
#define P256_SCALAR_BYTES 32U

bool ota_signed_metadata_sibling( const char *a_artifact_path,
                                  const char *a_name,
                                  char *a_destination,
                                  size_t a_capacity )
{
    if( NULL == a_artifact_path || NULL == a_name || NULL == a_destination || 0U == a_capacity )
    {
        return false;
    }
    const char *slash = strrchr( a_artifact_path, '/' );
    if( NULL == slash || slash == a_artifact_path )
    {
        return false;
    }
    const size_t directory = (size_t)( slash - a_artifact_path ) + 1U;
    const int written =
        snprintf( a_destination, a_capacity, "%.*s%s", (int)directory, a_artifact_path, a_name );
    return written > 0 && (size_t)written < a_capacity;
}

static const char *json_string( const cJSON *a_object, const char *a_name )
{
    const cJSON *value = cJSON_GetObjectItemCaseSensitive( a_object, a_name );
    return cJSON_IsString( value ) && NULL != value->valuestring ? value->valuestring : NULL;
}

static bool same( const char *a_signed, const char *a_expected )
{
    return NULL != a_signed && NULL != a_expected && 0 == strcmp( a_signed, a_expected );
}

static bool same_hex( const char *a_signed, const char *a_expected )
{
    if( NULL == a_signed || NULL == a_expected || strlen( a_signed ) != strlen( a_expected ) )
    {
        return false;
    }
    for( size_t index = 0U; '\0' != a_signed[ index ]; ++index )
    {
        if( !isxdigit( (unsigned char)a_signed[ index ] ) ||
            tolower( (unsigned char)a_signed[ index ] ) !=
                tolower( (unsigned char)a_expected[ index ] ) )
        {
            return false;
        }
    }
    return true;
}

ota_signed_metadata_result_t ota_signed_metadata_check( const char *a_json,
                                                        size_t a_length,
                                                        const ota_signed_expectation_t *a_expected )
{
    if( NULL == a_json || 0U == a_length || NULL == a_expected ||
        NULL == a_expected->artifact_path )
    {
        return OTA_SIGNED_METADATA_MALFORMED;
    }

    cJSON *root = cJSON_ParseWithLength( a_json, a_length );
    if( !cJSON_IsObject( root ) )
    {
        cJSON_Delete( root );
        return OTA_SIGNED_METADATA_MALFORMED;
    }

    ota_signed_metadata_result_t result = OTA_SIGNED_METADATA_MALFORMED;
    const cJSON *schema = cJSON_GetObjectItemCaseSensitive( root, "schema_version" );
    const cJSON *artifact = cJSON_GetObjectItemCaseSensitive( root, "artifact" );
    const cJSON *size =
        cJSON_IsObject( artifact ) ? cJSON_GetObjectItemCaseSensitive( artifact, "size" ) : NULL;
    const char *file = cJSON_IsObject( artifact ) ? json_string( artifact, "file" ) : NULL;
    const char *sha256 = cJSON_IsObject( artifact ) ? json_string( artifact, "sha256" ) : NULL;

    if( cJSON_IsNumber( schema ) && 1.0 == schema->valuedouble && NULL != file && NULL != sha256 &&
        cJSON_IsNumber( size ) )
    {
        const char *slash = strrchr( a_expected->artifact_path, '/' );
        const char *expected_file = NULL != slash ? slash + 1 : a_expected->artifact_path;
        const bool matches =
            same( json_string( root, "project" ), a_expected->project ) &&
            same( json_string( root, "hardware_target" ), a_expected->hardware_target ) &&
            same( json_string( root, "idf_target" ), a_expected->idf_target ) &&
            same( json_string( root, "partition_layout" ), a_expected->partition_layout ) &&
            same( json_string( root, "version" ), a_expected->version ) &&
            same_hex( json_string( root, "commit" ), a_expected->commit ) &&
            same( file, expected_file ) && same_hex( sha256, a_expected->sha256 ) &&
            (double)a_expected->artifact_size == size->valuedouble;
        result = matches ? OTA_SIGNED_METADATA_OK : OTA_SIGNED_METADATA_MISMATCH;
    }

    cJSON_Delete( root );
    return result;
}

/** Read one minimal, positive DER INTEGER of up to 32 value bytes into a big-endian scalar. */
static bool read_integer( const uint8_t **a_cursor,
                          const uint8_t *a_end,
                          uint8_t a_scalar[ P256_SCALAR_BYTES ] )
{
    const uint8_t *cursor = *a_cursor;
    if( a_end - cursor < 2 || DER_INTEGER != cursor[ 0 ] )
    {
        return false;
    }
    size_t length = cursor[ 1 ];
    cursor += 2;
    if( 0U == length || length > P256_SCALAR_BYTES + 1U || (size_t)( a_end - cursor ) < length )
    {
        return false;
    }
    if( 0U != ( cursor[ 0 ] & 0x80U ) )
    {
        return false; /* negative */
    }
    if( 0U == cursor[ 0 ] )
    {
        if( 1U == length || 0U == ( cursor[ 1 ] & 0x80U ) )
        {
            return false; /* zero, or a padding byte that was not needed */
        }
        ++cursor;
        --length;
    }
    if( length > P256_SCALAR_BYTES )
    {
        return false;
    }

    memset( a_scalar, 0, P256_SCALAR_BYTES );
    memcpy( a_scalar + P256_SCALAR_BYTES - length, cursor, length );
    *a_cursor = cursor + length;
    return true;
}

bool ota_signature_der_to_raw( const uint8_t *a_der,
                               size_t a_length,
                               uint8_t a_raw[ OTA_SIGNATURE_RAW_BYTES ] )
{
    if( NULL == a_der || NULL == a_raw || a_length < OTA_SIGNATURE_DER_MIN_BYTES ||
        a_length > OTA_SIGNATURE_DER_MAX_BYTES )
    {
        return false;
    }
    /* At most 70 content bytes, so the length is always in the one-byte short form. */
    if( DER_SEQUENCE != a_der[ 0 ] || a_der[ 1 ] >= 0x80U || (size_t)a_der[ 1 ] + 2U != a_length )
    {
        return false;
    }

    const uint8_t *cursor = a_der + 2;
    const uint8_t *end = a_der + a_length;
    return read_integer( &cursor, end, a_raw ) &&
           read_integer( &cursor, end, a_raw + P256_SCALAR_BYTES ) && cursor == end;
}
