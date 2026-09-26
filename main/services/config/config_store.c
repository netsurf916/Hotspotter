/**
    config_store.c : Hotspotter persistent configuration storage
    Description: Scoped configuration records backed by the internal LittleFS persistent store.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "config_store.h"

#include "services/storage/persistent_store.h"

#include <stdio.h>

#define CONFIG_LOGICAL_KEY_MAX 384U

static esp_err_t
logical_key( const char *a_scope, const char *a_key, char a_output[ CONFIG_LOGICAL_KEY_MAX ] )
{
    if( NULL == a_scope || '\0' == a_scope[ 0 ] || NULL == a_key || '\0' == a_key[ 0 ] )
        return ESP_ERR_INVALID_ARG;

    const int length =
        snprintf( a_output, CONFIG_LOGICAL_KEY_MAX, "config/%s/%s", a_scope, a_key );
    return length < 0 || length >= CONFIG_LOGICAL_KEY_MAX ? ESP_ERR_INVALID_SIZE : ESP_OK;
}

esp_err_t config_store_init( void )
{
    return persistent_store_init();
}

esp_err_t config_store_read(
    const char *a_scope, const char *a_key, void *a_value, size_t a_capacity, size_t *a_length )
{
    char logical[ CONFIG_LOGICAL_KEY_MAX ];
    esp_err_t result = logical_key( a_scope, a_key, logical );
    if( ESP_OK != result )
        return result;
    return system_store_read( logical, a_value, a_capacity, a_length );
}

esp_err_t
config_store_write( const char *a_scope, const char *a_key, const void *a_value, size_t a_length )
{
    char logical[ CONFIG_LOGICAL_KEY_MAX ];
    esp_err_t result = logical_key( a_scope, a_key, logical );
    if( ESP_OK != result )
        return result;
    return system_store_write( logical, a_value, a_length );
}

esp_err_t config_store_erase( const char *a_scope, const char *a_key )
{
    char logical[ CONFIG_LOGICAL_KEY_MAX ];
    esp_err_t result = logical_key( a_scope, a_key, logical );
    if( ESP_OK != result )
        return result;
    return system_store_remove( logical );
}
