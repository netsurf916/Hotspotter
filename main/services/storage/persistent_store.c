#include "persistent_store.h"

#include "app/app_session.h"
#include "core/event.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "psa/crypto.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define PERSISTENT_SYSTEM_ROOT INTERNAL_STORAGE_ROOT "/system"
#define PERSISTENT_APP_ROOT INTERNAL_STORAGE_ROOT "/app"
#define PERSISTENT_HASH_BYTES 32U
#define PERSISTENT_HASH_HEX_LENGTH ( PERSISTENT_HASH_BYTES * 2U )
#define PERSISTENT_PATH_MAX 192U

static const char *TAG = "persistent_store";
static bool initialized;
static bool available;
static StaticSemaphore_t store_mutex_buffer;
static SemaphoreHandle_t store_mutex;

static esp_err_t ensure_directory( const char *path )
{
    struct stat info;
    if( stat( path, &info ) == 0 )
        return S_ISDIR( info.st_mode ) ? ESP_OK : ESP_ERR_INVALID_STATE;
    if( mkdir( path, 0755 ) == 0 || errno == EEXIST )
        return ESP_OK;
    return ESP_FAIL;
}

static bool temp_name( const char *name )
{
    size_t length = strlen( name );
    return length > 4U && strcmp( name + length - 4U, ".tmp" ) == 0;
}

static void cleanup_temp_directory( const char *path, bool recurse_one_level )
{
    DIR *directory = opendir( path );
    if( !directory )
        return;

    struct dirent *entry;
    while( ( entry = readdir( directory ) ) != NULL )
    {
        if( strcmp( entry->d_name, "." ) == 0 || strcmp( entry->d_name, ".." ) == 0 )
            continue;

        char child[ PERSISTENT_PATH_MAX ];
        int length = snprintf( child, sizeof( child ), "%s/%s", path, entry->d_name );
        if( length < 0 || length >= (int)sizeof( child ) )
            continue;

        struct stat info;
        if( stat( child, &info ) != 0 )
            continue;
        if( S_ISREG( info.st_mode ) && temp_name( entry->d_name ) )
        {
            if( unlink( child ) != 0 && errno != ENOENT )
                ESP_LOGW( TAG, "could not remove stale temporary %s", child );
        }
        else if( recurse_one_level && S_ISDIR( info.st_mode ) )
            cleanup_temp_directory( child, false );
    }
    closedir( directory );
}

static esp_err_t hash_string( const char *value, char hex[ PERSISTENT_HASH_HEX_LENGTH + 1U ] )
{
    if( !value || !value[ 0 ] )
        return ESP_ERR_INVALID_ARG;
    size_t length = strnlen( value, PERSISTENT_KEY_MAX_BYTES + 1U );
    if( !length || length > PERSISTENT_KEY_MAX_BYTES )
        return ESP_ERR_INVALID_SIZE;

    uint8_t digest[ PERSISTENT_HASH_BYTES ];
    size_t digest_length = 0U;
    psa_status_t status = psa_hash_compute(
        PSA_ALG_SHA_256, (const uint8_t *)value, length, digest, sizeof( digest ), &digest_length );
    if( status != PSA_SUCCESS || digest_length != sizeof( digest ) )
        return ESP_FAIL;

    for( size_t i = 0U; i < PERSISTENT_HASH_BYTES; ++i )
        (void)snprintf( &hex[ i * 2U ], 3U, "%02x", digest[ i ] );
    hex[ PERSISTENT_HASH_HEX_LENGTH ] = '\0';
    return ESP_OK;
}

static esp_err_t app_scope( const char *persistence_key, char *scope )
{
    char hash[ PERSISTENT_HASH_HEX_LENGTH + 1U ];
    esp_err_t result = hash_string( persistence_key, hash );
    if( result != ESP_OK )
        return result;
    int length = snprintf( scope, PERSISTENT_PATH_MAX, "%s/%s", PERSISTENT_APP_ROOT, hash );
    return length < 0 || length >= PERSISTENT_PATH_MAX ? ESP_ERR_INVALID_SIZE : ESP_OK;
}

static esp_err_t
build_record_paths( const char *scope, const char *key, char *path, char *temp_path )
{
    char hash[ PERSISTENT_HASH_HEX_LENGTH + 1U ];
    esp_err_t result = hash_string( key, hash );
    if( result != ESP_OK )
        return result;
    int path_length = snprintf( path, PERSISTENT_PATH_MAX, "%s/%s", scope, hash );
    int temp_length = snprintf( temp_path, PERSISTENT_PATH_MAX, "%s.tmp", path );
    if( path_length < 0 || temp_length < 0 || path_length >= PERSISTENT_PATH_MAX ||
        temp_length >= PERSISTENT_PATH_MAX )
        return ESP_ERR_INVALID_SIZE;
    return ESP_OK;
}

static bool store_lock( void )
{
    return store_mutex && xSemaphoreTake( store_mutex, portMAX_DELAY ) == pdTRUE;
}

static void store_unlock( void )
{
    if( store_mutex )
        (void)xSemaphoreGive( store_mutex );
}

static esp_err_t record_write(
    const char *scope, bool create_scope, const char *key, const void *data, size_t length )
{
    if( !available )
        return ESP_ERR_INVALID_STATE;
    if( length > PERSISTENT_RECORD_MAX_BYTES )
        return ESP_ERR_INVALID_SIZE;
    if( !data && length )
        return ESP_ERR_INVALID_ARG;

    char path[ PERSISTENT_PATH_MAX ];
    char temporary[ PERSISTENT_PATH_MAX ];
    esp_err_t result = build_record_paths( scope, key, path, temporary );
    if( result != ESP_OK )
        return result;
    if( !store_lock() )
        return ESP_ERR_INVALID_STATE;

    if( create_scope )
    {
        result = ensure_directory( scope );
        if( result != ESP_OK )
        {
            store_unlock();
            return result;
        }
    }

    (void)unlink( temporary );
    FILE *file = fopen( temporary, "wb" );
    if( !file )
    {
        int saved_errno = errno;
        store_unlock();
        return saved_errno == ENOSPC ? ESP_ERR_NO_MEM : ESP_FAIL;
    }

    bool ok = !length || fwrite( data, 1U, length, file ) == length;
    if( ok )
        ok = fflush( file ) == 0 && fsync( fileno( file ) ) == 0;
    if( fclose( file ) != 0 )
        ok = false;
    if( !ok )
    {
        int saved_errno = errno;
        (void)unlink( temporary );
        store_unlock();
        return saved_errno == ENOSPC ? ESP_ERR_NO_MEM : ESP_FAIL;
    }
    if( rename( temporary, path ) != 0 )
    {
        int saved_errno = errno;
        (void)unlink( temporary );
        store_unlock();
        return saved_errno == ENOSPC ? ESP_ERR_NO_MEM : ESP_FAIL;
    }

    store_unlock();
    return ESP_OK;
}

static esp_err_t
record_read( const char *scope, const char *key, void *data, size_t capacity, size_t *length )
{
    if( !available )
        return ESP_ERR_INVALID_STATE;
    if( !length )
        return ESP_ERR_INVALID_ARG;

    char path[ PERSISTENT_PATH_MAX ];
    char temporary[ PERSISTENT_PATH_MAX ];
    esp_err_t result = build_record_paths( scope, key, path, temporary );
    if( result != ESP_OK )
        return result;
    if( !store_lock() )
        return ESP_ERR_INVALID_STATE;

    FILE *file = fopen( path, "rb" );
    if( !file )
    {
        int saved_errno = errno;
        store_unlock();
        return saved_errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    if( fseek( file, 0, SEEK_END ) != 0 )
    {
        fclose( file );
        store_unlock();
        return ESP_FAIL;
    }
    long file_length = ftell( file );
    if( file_length < 0L || file_length > (long)PERSISTENT_RECORD_MAX_BYTES ||
        fseek( file, 0, SEEK_SET ) != 0 )
    {
        fclose( file );
        store_unlock();
        return file_length > (long)PERSISTENT_RECORD_MAX_BYTES ? ESP_ERR_INVALID_SIZE : ESP_FAIL;
    }

    *length = (size_t)file_length;
    if( !data && capacity == 0U )
    {
        fclose( file );
        store_unlock();
        return ESP_OK;
    }
    if( !data || (size_t)file_length > capacity )
    {
        fclose( file );
        store_unlock();
        return ESP_ERR_INVALID_SIZE;
    }
    if( file_length > 0L && fread( data, 1U, (size_t)file_length, file ) != (size_t)file_length )
    {
        fclose( file );
        store_unlock();
        return ESP_FAIL;
    }
    fclose( file );
    store_unlock();
    return ESP_OK;
}

static esp_err_t record_remove( const char *scope, const char *key )
{
    if( !available )
        return ESP_ERR_INVALID_STATE;
    char path[ PERSISTENT_PATH_MAX ];
    char temporary[ PERSISTENT_PATH_MAX ];
    esp_err_t result = build_record_paths( scope, key, path, temporary );
    if( result != ESP_OK )
        return result;
    if( !store_lock() )
        return ESP_ERR_INVALID_STATE;
    if( unlink( path ) == 0 )
    {
        store_unlock();
        return ESP_OK;
    }
    int saved_errno = errno;
    store_unlock();
    return saved_errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
}

static bool record_exists( const char *scope, const char *key )
{
    if( !available )
        return false;
    char path[ PERSISTENT_PATH_MAX ];
    char temporary[ PERSISTENT_PATH_MAX ];
    if( build_record_paths( scope, key, path, temporary ) != ESP_OK || !store_lock() )
        return false;
    bool exists = access( path, F_OK ) == 0;
    store_unlock();
    return exists;
}

esp_err_t persistent_store_init( void )
{
    if( initialized )
        return ESP_OK;

    if( !store_mutex )
        store_mutex = xSemaphoreCreateMutexStatic( &store_mutex_buffer );
    if( !store_mutex )
        return ESP_ERR_NO_MEM;
    if( psa_crypto_init() != PSA_SUCCESS )
        return ESP_FAIL;

    const esp_vfs_littlefs_conf_t config = {
        .base_path = INTERNAL_STORAGE_ROOT,
        .partition_label = "storage",
        .format_if_mount_failed = false,
        .dont_mount = false,
    };

    esp_err_t result = esp_vfs_littlefs_register( &config );
    if( result == ESP_FAIL )
    {
        ESP_LOGW( TAG, "internal LittleFS mount failed; attempting format" );
        result = esp_littlefs_format( config.partition_label );
        if( result == ESP_OK )
        {
            event_emit( EVENT_INTERNAL_STORAGE_FORMATTED, EVENT_SOURCE_STORAGE, ESP_OK );
            result = esp_vfs_littlefs_register( &config );
        }
    }
    if( result != ESP_OK )
    {
        event_emit( EVENT_INTERNAL_STORAGE_MOUNT_FAILED, EVENT_SOURCE_STORAGE, result );
        ESP_LOGE( TAG, "internal LittleFS mount failed: %s", esp_err_to_name( result ) );
        return result;
    }

    if( ( result = ensure_directory( PERSISTENT_SYSTEM_ROOT ) ) != ESP_OK ||
        ( result = ensure_directory( PERSISTENT_APP_ROOT ) ) != ESP_OK )
    {
        ESP_LOGE( TAG, "could not create persistent ownership roots" );
        (void)esp_vfs_littlefs_unregister( config.partition_label );
        return result;
    }

    cleanup_temp_directory( PERSISTENT_SYSTEM_ROOT, false );
    cleanup_temp_directory( PERSISTENT_APP_ROOT, true );
    available = true;
    initialized = true;
    event_emit( EVENT_INTERNAL_STORAGE_MOUNTED, EVENT_SOURCE_STORAGE, ESP_OK );
    ESP_LOGI( TAG, "internal persistent store available" );
    return ESP_OK;
}

bool persistent_store_is_available( void )
{
    return available;
}

esp_err_t system_store_write( const char *key, const void *data, size_t length )
{
    return record_write( PERSISTENT_SYSTEM_ROOT, false, key, data, length );
}

esp_err_t system_store_read( const char *key, void *data, size_t capacity, size_t *length )
{
    return record_read( PERSISTENT_SYSTEM_ROOT, key, data, capacity, length );
}

esp_err_t system_store_remove( const char *key )
{
    return record_remove( PERSISTENT_SYSTEM_ROOT, key );
}

bool system_store_exists( const char *key )
{
    return record_exists( PERSISTENT_SYSTEM_ROOT, key );
}

esp_err_t persistent_store_app_write( const char *persistence_key,
                                      const char *key,
                                      const void *data,
                                      size_t length )
{
    char scope[ PERSISTENT_PATH_MAX ];
    esp_err_t result = app_scope( persistence_key, scope );
    return result == ESP_OK ? record_write( scope, true, key, data, length ) : result;
}

esp_err_t persistent_store_app_read(
    const char *persistence_key, const char *key, void *data, size_t capacity, size_t *length )
{
    char scope[ PERSISTENT_PATH_MAX ];
    esp_err_t result = app_scope( persistence_key, scope );
    return result == ESP_OK ? record_read( scope, key, data, capacity, length ) : result;
}

esp_err_t persistent_store_app_remove( const char *persistence_key, const char *key )
{
    char scope[ PERSISTENT_PATH_MAX ];
    esp_err_t result = app_scope( persistence_key, scope );
    return result == ESP_OK ? record_remove( scope, key ) : result;
}

bool persistent_store_app_exists( const char *persistence_key, const char *key )
{
    char scope[ PERSISTENT_PATH_MAX ];
    return app_scope( persistence_key, scope ) == ESP_OK && record_exists( scope, key );
}

static bool context_current( const app_store_context_t *context )
{
    const app_descriptor_t *app = app_session_current();
    return context && app && app->id == context->app && context->persistence_key &&
           app->persistence_key && strcmp( app->persistence_key, context->persistence_key ) == 0 &&
           app_session_generation() == context->generation;
}

esp_err_t app_store_context_current( app_store_context_t *context )
{
    if( !context )
        return ESP_ERR_INVALID_ARG;
    const app_descriptor_t *app = app_session_current();
    if( !app || !app->persistence_key || !app->persistence_key[ 0 ] )
        return ESP_ERR_INVALID_STATE;
    context->app = app->id;
    context->generation = app_session_generation();
    context->persistence_key = app->persistence_key;
    return ESP_OK;
}

esp_err_t app_store_write_context( const app_store_context_t *context,
                                   const char *key,
                                   const void *data,
                                   size_t length )
{
    return context_current( context )
               ? persistent_store_app_write( context->persistence_key, key, data, length )
               : ESP_ERR_INVALID_STATE;
}

esp_err_t app_store_read_context( const app_store_context_t *context,
                                  const char *key,
                                  void *data,
                                  size_t capacity,
                                  size_t *length )
{
    return context_current( context )
               ? persistent_store_app_read( context->persistence_key, key, data, capacity, length )
               : ESP_ERR_INVALID_STATE;
}

esp_err_t app_store_remove_context( const app_store_context_t *context, const char *key )
{
    return context_current( context ) ? persistent_store_app_remove( context->persistence_key, key )
                                      : ESP_ERR_INVALID_STATE;
}

bool app_store_exists_context( const app_store_context_t *context, const char *key )
{
    return context_current( context ) &&
           persistent_store_app_exists( context->persistence_key, key );
}

esp_err_t app_store_write( const char *key, const void *data, size_t length )
{
    app_store_context_t context;
    esp_err_t result = app_store_context_current( &context );
    return result == ESP_OK ? app_store_write_context( &context, key, data, length ) : result;
}

esp_err_t app_store_read( const char *key, void *data, size_t capacity, size_t *length )
{
    app_store_context_t context;
    esp_err_t result = app_store_context_current( &context );
    return result == ESP_OK ? app_store_read_context( &context, key, data, capacity, length )
                            : result;
}

esp_err_t app_store_remove( const char *key )
{
    app_store_context_t context;
    esp_err_t result = app_store_context_current( &context );
    return result == ESP_OK ? app_store_remove_context( &context, key ) : result;
}

bool app_store_exists( const char *key )
{
    app_store_context_t context;
    return app_store_context_current( &context ) == ESP_OK &&
           app_store_exists_context( &context, key );
}
