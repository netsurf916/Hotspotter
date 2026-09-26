/**
    config_store.c : Hotspotter persistent configuration storage
    Description: General NVS-backed service for credentials, preferences, and service configuration.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "config_store.h"

#include "nvs.h"
#include "nvs_flash.h"

#include <stdbool.h>

static bool nvs_ready;

static esp_err_t init_nvs( void )
{
    if( nvs_ready )
        return ESP_OK;

    esp_err_t result = nvs_flash_init();
    if( ESP_ERR_NVS_NO_FREE_PAGES == result || ESP_ERR_NVS_NEW_VERSION_FOUND == result )
    {
        result = nvs_flash_erase();
        if( ESP_OK == result )
            result = nvs_flash_init();
    }

    if( ESP_OK == result )
        nvs_ready = true;
    return result;
}

static esp_err_t open_scope( const char *a_scope, nvs_open_mode_t a_mode, nvs_handle_t *a_handle )
{
    if( NULL == a_scope || '\0' == a_scope[ 0 ] || NULL == a_handle )
        return ESP_ERR_INVALID_ARG;
    if( !nvs_ready )
        return ESP_ERR_INVALID_STATE;
    return nvs_open( a_scope, a_mode, a_handle );
}

esp_err_t config_store_init( void )
{
    return init_nvs();
}

esp_err_t config_store_read( const char *a_scope,
                             const char *a_key,
                             void *a_value,
                             size_t a_capacity,
                             size_t *a_length )
{
    if( NULL == a_key || '\0' == a_key[ 0 ] || NULL == a_value || 0U == a_capacity ||
        NULL == a_length )
        return ESP_ERR_INVALID_ARG;

    nvs_handle_t handle;
    esp_err_t result = open_scope( a_scope, NVS_READONLY, &handle );
    if( ESP_OK != result )
        return result;

    size_t required = a_capacity;
    result = nvs_get_blob( handle, a_key, a_value, &required );
    nvs_close( handle );
    *a_length = required;
    return result;
}

esp_err_t config_store_write( const char *a_scope,
                              const char *a_key,
                              const void *a_value,
                              size_t a_length )
{
    if( NULL == a_key || '\0' == a_key[ 0 ] || ( NULL == a_value && 0U != a_length ) )
        return ESP_ERR_INVALID_ARG;

    nvs_handle_t handle;
    esp_err_t result = open_scope( a_scope, NVS_READWRITE, &handle );
    if( ESP_OK != result )
        return result;

    result = nvs_set_blob( handle, a_key, a_value, a_length );
    if( ESP_OK == result )
        result = nvs_commit( handle );
    nvs_close( handle );
    return result;
}

esp_err_t config_store_erase( const char *a_scope, const char *a_key )
{
    if( NULL == a_key || '\0' == a_key[ 0 ] )
        return ESP_ERR_INVALID_ARG;

    nvs_handle_t handle;
    esp_err_t result = open_scope( a_scope, NVS_READWRITE, &handle );
    if( ESP_OK != result )
        return result;

    result = nvs_erase_key( handle, a_key );
    if( ESP_OK == result )
        result = nvs_commit( handle );
    nvs_close( handle );
    return result;
}
