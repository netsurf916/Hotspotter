#pragma once

#include "esp_err.h"
#include <stddef.h>

esp_err_t config_store_init( void );
esp_err_t config_store_read(
    const char *scope, const char *key, void *value, size_t capacity, size_t *length );
esp_err_t
config_store_write( const char *scope, const char *key, const void *value, size_t length );
esp_err_t config_store_erase( const char *scope, const char *key );
