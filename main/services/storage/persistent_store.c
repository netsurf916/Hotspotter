/**
    persistent_store.c : Hotspotter internal persistent record storage
    Description: Atomic hashed-key records on the internal LittleFS partition.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "persistent_store.h"

#include "core/event.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "psa/crypto.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define PERSISTENT_SYSTEM_ROOT INTERNAL_STORAGE_ROOT "/system"
#define PERSISTENT_HASH_BYTES 32U
#define PERSISTENT_HASH_HEX_LENGTH ( PERSISTENT_HASH_BYTES * 2U )
#define PERSISTENT_PATH_MAX 192U

static const char *TAG = "persistent_store";
static bool initialized;
static bool available;
static StaticSemaphore_t store_mutex_buffer;
static SemaphoreHandle_t store_mutex;

static esp_err_t ensure_directory( const char *a_path )
{
    struct stat info;
    if( 0 == stat( a_path, &info ) )
        return S_ISDIR( info.st_mode ) ? ESP_OK : ESP_ERR_INVALID_STATE;
    if( 0 == mkdir( a_path, 0755 ) || EEXIST == errno )
        return ESP_OK;
    return ESP_FAIL;
}

static esp_err_t hash_key( const char *a_key, char a_hex[ PERSISTENT_HASH_HEX_LENGTH + 1U ] )
{
    if( NULL == a_key || '\0' == a_key[ 0 ] )
        return ESP_ERR_INVALID_ARG;

    const size_t length = strnlen( a_key, PERSISTENT_KEY_MAX_BYTES + 1U );
    if( 0U == length || length > PERSISTENT_KEY_MAX_BYTES )
        return ESP_ERR_INVALID_SIZE;

    uint8_t digest[ PERSISTENT_HASH_BYTES ];
    size_t digest_length = 0U;
    const psa_status_t result = psa_hash_compute(
        PSA_ALG_SHA_256, (const uint8_t *)a_key, length, digest, sizeof( digest ), &digest_length );
    if( PSA_SUCCESS != result || sizeof( digest ) != digest_length )
        return ESP_FAIL;

    for( size_t index = 0U; index < sizeof( digest ); ++index )
        (void)snprintf( &a_hex[ index * 2U ], 3U, "%02x", digest[ index ] );
    a_hex[ PERSISTENT_HASH_HEX_LENGTH ] = '\0';
    return ESP_OK;
}

static esp_err_t build_paths( const char *a_key,
                              char a_path[ PERSISTENT_PATH_MAX ],
                              char a_temp[ PERSISTENT_PATH_MAX ] )
{
    char hash[ PERSISTENT_HASH_HEX_LENGTH + 1U ];
    esp_err_t result = hash_key( a_key, hash );
    if( ESP_OK != result )
        return result;

    const int path_length =
        snprintf( a_path, PERSISTENT_PATH_MAX, "%s/%s", PERSISTENT_SYSTEM_ROOT, hash );
    const int temp_length = snprintf( a_temp, PERSISTENT_PATH_MAX, "%s.tmp", a_path );
    if( path_length < 0 || temp_length < 0 || path_length >= PERSISTENT_PATH_MAX ||
        temp_length >= PERSISTENT_PATH_MAX )
        return ESP_ERR_INVALID_SIZE;
    return ESP_OK;
}

static bool storage_partition_is_erased( void )
{
    const esp_partition_t *partition =
        esp_partition_find_first( ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "storage" );
    if( NULL == partition )
        return false;

    uint8_t buffer[ 256 ];
    for( size_t offset = 0U; offset < partition->size; offset += sizeof( buffer ) )
    {
        const size_t remaining = partition->size - offset;
        const size_t length = remaining < sizeof( buffer ) ? remaining : sizeof( buffer );
        if( ESP_OK != esp_partition_read( partition, offset, buffer, length ) )
            return false;

        for( size_t index = 0U; index < length; ++index )
            if( 0xFFU != buffer[ index ] )
                return false;
    }

    return true;
}

static bool lock_store( void )
{
    return NULL != store_mutex && pdTRUE == xSemaphoreTake( store_mutex, portMAX_DELAY );
}

static void unlock_store( void )
{
    if( NULL != store_mutex )
        (void)xSemaphoreGive( store_mutex );
}

esp_err_t persistent_store_init( void )
{
    if( initialized )
        return ESP_OK;

    store_mutex = xSemaphoreCreateMutexStatic( &store_mutex_buffer );
    if( NULL == store_mutex )
        return ESP_ERR_NO_MEM;
    if( PSA_SUCCESS != psa_crypto_init() )
        return ESP_FAIL;

    const esp_vfs_littlefs_conf_t config = {
        .base_path = INTERNAL_STORAGE_ROOT,
        .partition_label = "storage",
        .format_if_mount_failed = false,
        .dont_mount = false,
    };

    esp_err_t result = esp_vfs_littlefs_register( &config );
    if( ESP_FAIL == result && storage_partition_is_erased() )
    {
        ESP_LOGI( TAG, "internal LittleFS partition is blank; formatting for first use" );
        result = esp_littlefs_format( config.partition_label );
        if( ESP_OK == result )
        {
            event_emit( EVENT_INTERNAL_STORAGE_FORMATTED, EVENT_SOURCE_STORAGE, ESP_OK );
            result = esp_vfs_littlefs_register( &config );
        }
    }
    else if( ESP_OK != result )
    {
        /*
         * Never format a non-empty partition merely because mounting failed.
         * Profiles contain credentials; preserving recoverable data is safer
         * than converting a transient/corrupt mount failure into data loss.
         */
        ESP_LOGE( TAG, "internal LittleFS mount failed; preserving existing partition" );
    }

    if( ESP_OK != result )
    {
        event_emit( EVENT_INTERNAL_STORAGE_MOUNT_FAILED, EVENT_SOURCE_STORAGE, result );
        ESP_LOGE( TAG, "internal LittleFS unavailable: %s", esp_err_to_name( result ) );
        return result;
    }

    result = ensure_directory( PERSISTENT_SYSTEM_ROOT );
    if( ESP_OK != result )
    {
        (void)esp_vfs_littlefs_unregister( config.partition_label );
        return result;
    }

    available = true;
    initialized = true;
    event_emit( EVENT_INTERNAL_STORAGE_MOUNTED, EVENT_SOURCE_STORAGE, ESP_OK );
    ESP_LOGI( TAG, "internal LittleFS persistent store available" );
    return ESP_OK;
}

bool persistent_store_is_available( void )
{
    return available;
}

esp_err_t system_store_write( const char *a_key, const void *a_data, size_t a_length )
{
    if( !available )
        return ESP_ERR_INVALID_STATE;
    if( a_length > PERSISTENT_RECORD_MAX_BYTES )
        return ESP_ERR_INVALID_SIZE;
    if( NULL == a_data && 0U != a_length )
        return ESP_ERR_INVALID_ARG;

    char path[ PERSISTENT_PATH_MAX ];
    char temp[ PERSISTENT_PATH_MAX ];
    esp_err_t result = build_paths( a_key, path, temp );
    if( ESP_OK != result )
        return result;
    if( !lock_store() )
        return ESP_ERR_INVALID_STATE;

    (void)unlink( temp );
    FILE *file = fopen( temp, "wb" );
    if( NULL == file )
    {
        const int saved_errno = errno;
        unlock_store();
        return ENOSPC == saved_errno ? ESP_ERR_NO_MEM : ESP_FAIL;
    }

    bool ok = 0U == a_length || a_length == fwrite( a_data, 1U, a_length, file );
    if( ok )
        ok = 0 == fflush( file ) && 0 == fsync( fileno( file ) );
    if( 0 != fclose( file ) )
        ok = false;

    if( !ok )
    {
        (void)unlink( temp );
        unlock_store();
        return ESP_FAIL;
    }

    if( 0 != rename( temp, path ) )
    {
        (void)unlink( temp );
        unlock_store();
        return ESP_FAIL;
    }

    unlock_store();
    return ESP_OK;
}

esp_err_t system_store_read( const char *a_key, void *a_data, size_t a_capacity, size_t *a_length )
{
    if( !available )
        return ESP_ERR_INVALID_STATE;
    if( NULL == a_length )
        return ESP_ERR_INVALID_ARG;

    char path[ PERSISTENT_PATH_MAX ];
    char temp[ PERSISTENT_PATH_MAX ];
    esp_err_t result = build_paths( a_key, path, temp );
    if( ESP_OK != result )
        return result;
    if( !lock_store() )
        return ESP_ERR_INVALID_STATE;

    FILE *file = fopen( path, "rb" );
    if( NULL == file )
    {
        const int saved_errno = errno;
        unlock_store();
        return ENOENT == saved_errno ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }

    if( 0 != fseek( file, 0, SEEK_END ) )
    {
        fclose( file );
        unlock_store();
        return ESP_FAIL;
    }

    const long length = ftell( file );
    if( length < 0L || length > (long)PERSISTENT_RECORD_MAX_BYTES ||
        0 != fseek( file, 0, SEEK_SET ) )
    {
        fclose( file );
        unlock_store();
        return ESP_ERR_INVALID_SIZE;
    }

    *a_length = (size_t)length;
    if( NULL == a_data && 0U == a_capacity )
    {
        fclose( file );
        unlock_store();
        return ESP_OK;
    }

    if( NULL == a_data || (size_t)length > a_capacity )
    {
        fclose( file );
        unlock_store();
        return ESP_ERR_INVALID_SIZE;
    }

    if( length > 0L && (size_t)length != fread( a_data, 1U, (size_t)length, file ) )
    {
        fclose( file );
        unlock_store();
        return ESP_FAIL;
    }

    fclose( file );
    unlock_store();
    return ESP_OK;
}

esp_err_t system_store_remove( const char *a_key )
{
    if( !available )
        return ESP_ERR_INVALID_STATE;

    char path[ PERSISTENT_PATH_MAX ];
    char temp[ PERSISTENT_PATH_MAX ];
    esp_err_t result = build_paths( a_key, path, temp );
    if( ESP_OK != result )
        return result;
    if( !lock_store() )
        return ESP_ERR_INVALID_STATE;

    const int unlink_result = unlink( path );
    const int saved_errno = errno;
    unlock_store();

    if( 0 == unlink_result )
        return ESP_OK;
    return ENOENT == saved_errno ? ESP_ERR_NOT_FOUND : ESP_FAIL;
}

bool system_store_exists( const char *a_key )
{
    if( !available )
        return false;

    char path[ PERSISTENT_PATH_MAX ];
    char temp[ PERSISTENT_PATH_MAX ];
    if( ESP_OK != build_paths( a_key, path, temp ) || !lock_store() )
        return false;

    const bool exists = 0 == access( path, F_OK );
    unlock_store();
    return exists;
}
