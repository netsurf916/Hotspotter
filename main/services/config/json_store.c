/**
    json_store.c : Hotspotter JSON configuration storage
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "json_store.h"

#include "config_store.h"

#include <stdlib.h>
#include <string.h>

#define JSON_STORE_MAX_BYTES 16384U

esp_err_t json_store_read( const char *a_scope, const char *a_key, cJSON **a_document )
{
    if( NULL == a_document )
        return ESP_ERR_INVALID_ARG;
    *a_document = NULL;

    char *buffer = malloc( JSON_STORE_MAX_BYTES + 1U );
    if( NULL == buffer )
        return ESP_ERR_NO_MEM;

    size_t length = 0U;
    esp_err_t result =
        config_store_read( a_scope, a_key, buffer, JSON_STORE_MAX_BYTES, &length );
    if( ESP_OK != result )
    {
        free( buffer );
        return result;
    }

    buffer[ length ] = '\0';
    cJSON *document = cJSON_ParseWithLength( buffer, length );
    free( buffer );
    if( NULL == document )
        return ESP_ERR_INVALID_RESPONSE;

    *a_document = document;
    return ESP_OK;
}

esp_err_t json_store_write( const char *a_scope, const char *a_key, const cJSON *a_document )
{
    if( NULL == a_document )
        return ESP_ERR_INVALID_ARG;

    char *serialized = cJSON_PrintUnformatted( a_document );
    if( NULL == serialized )
        return ESP_ERR_NO_MEM;

    const size_t length = strlen( serialized );
    esp_err_t result = length <= JSON_STORE_MAX_BYTES
                           ? config_store_write( a_scope, a_key, serialized, length )
                           : ESP_ERR_INVALID_SIZE;
    cJSON_free( serialized );
    return result;
}

esp_err_t json_store_erase( const char *a_scope, const char *a_key )
{
    return config_store_erase( a_scope, a_key );
}
