#include "config_store.h"

#include "services/storage/persistent_store.h"
#include "nvs.h"
#include "nvs_flash.h"
#include <stdio.h>

#define CONFIG_LOGICAL_KEY_MAX 384U

static bool nvs_ready;

static esp_err_t
logical_key( const char *scope, const char *key, char output[ CONFIG_LOGICAL_KEY_MAX ] )
{
    if( !scope || !scope[ 0 ] || !key || !key[ 0 ] )
        return ESP_ERR_INVALID_ARG;
    int length = snprintf( output, CONFIG_LOGICAL_KEY_MAX, "config/%s/%s", scope, key );
    return length < 0 || length >= CONFIG_LOGICAL_KEY_MAX ? ESP_ERR_INVALID_SIZE : ESP_OK;
}

static esp_err_t init_nvs( void )
{
    if( nvs_ready )
        return ESP_OK;

    esp_err_t result = nvs_flash_init();
    if( result == ESP_ERR_NVS_NO_FREE_PAGES || result == ESP_ERR_NVS_NEW_VERSION_FOUND )
    {
        result = nvs_flash_erase();
        if( result == ESP_OK )
            result = nvs_flash_init();
    }
    if( result == ESP_OK )
        nvs_ready = true;
    return result;
}

static esp_err_t legacy_erase( const char *scope, const char *key )
{
    if( !nvs_ready )
        return ESP_ERR_INVALID_STATE;

    nvs_handle_t handle;
    esp_err_t result = nvs_open( scope, NVS_READWRITE, &handle );
    if( result == ESP_ERR_NVS_NOT_FOUND )
        return ESP_ERR_NOT_FOUND;
    if( result != ESP_OK )
        return result;

    result = nvs_erase_key( handle, key );
    if( result == ESP_OK )
        result = nvs_commit( handle );
    nvs_close( handle );
    return result == ESP_ERR_NVS_NOT_FOUND ? ESP_ERR_NOT_FOUND : result;
}

static esp_err_t
legacy_read( const char *scope, const char *key, void *value, size_t capacity, size_t *length )
{
    if( !nvs_ready )
        return ESP_ERR_INVALID_STATE;

    nvs_handle_t handle;
    esp_err_t result = nvs_open( scope, NVS_READONLY, &handle );
    if( result == ESP_ERR_NVS_NOT_FOUND )
        return ESP_ERR_NOT_FOUND;
    if( result != ESP_OK )
        return result;

    size_t required = capacity;
    result = nvs_get_blob( handle, key, value, &required );
    nvs_close( handle );
    *length = required;
    return result == ESP_ERR_NVS_NOT_FOUND ? ESP_ERR_NOT_FOUND : result;
}

esp_err_t config_store_init( void )
{
    esp_err_t result = init_nvs();
    if( result != ESP_OK )
        return result;
    return persistent_store_init();
}

esp_err_t config_store_read(
    const char *scope, const char *key, void *value, size_t capacity, size_t *length )
{
    if( !value || !capacity || !length )
        return ESP_ERR_INVALID_ARG;

    char logical[ CONFIG_LOGICAL_KEY_MAX ];
    esp_err_t result = logical_key( scope, key, logical );
    if( result != ESP_OK )
        return result;

    result = system_store_read( logical, value, capacity, length );
    if( result != ESP_ERR_NOT_FOUND )
        return result;

    result = legacy_read( scope, key, value, capacity, length );
    if( result != ESP_OK )
        return result;

    /* Preserve the legacy record unless the new atomic store accepted the complete value. */
    esp_err_t migration = system_store_write( logical, value, *length );
    if( migration == ESP_OK )
        (void)legacy_erase( scope, key );
    return ESP_OK;
}

esp_err_t config_store_write( const char *scope, const char *key, const void *value, size_t length )
{
    if( !value && length )
        return ESP_ERR_INVALID_ARG;

    char logical[ CONFIG_LOGICAL_KEY_MAX ];
    esp_err_t result = logical_key( scope, key, logical );
    if( result != ESP_OK )
        return result;

    result = system_store_write( logical, value, length );
    if( result == ESP_OK )
        (void)legacy_erase( scope, key );
    return result;
}

esp_err_t config_store_erase( const char *scope, const char *key )
{
    char logical[ CONFIG_LOGICAL_KEY_MAX ];
    esp_err_t result = logical_key( scope, key, logical );
    if( result != ESP_OK )
        return result;

    esp_err_t current = system_store_remove( logical );
    esp_err_t legacy = legacy_erase( scope, key );

    /* Both stores must be clean before reporting success. Otherwise a stale legacy record could be
       migrated back into LittleFS on the next read. */
    if( current != ESP_OK && current != ESP_ERR_NOT_FOUND )
        return current;
    if( legacy != ESP_OK && legacy != ESP_ERR_NOT_FOUND )
        return legacy;
    if( current == ESP_ERR_NOT_FOUND && legacy == ESP_ERR_NOT_FOUND )
        return ESP_ERR_NOT_FOUND;
    return ESP_OK;
}
