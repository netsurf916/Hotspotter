/**
    persistent_store.h : Hotspotter internal persistent record storage
    Description: General atomic record storage backed by the internal LittleFS partition.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "esp_err.h"

#include <stdbool.h>
#include <stddef.h>

#define INTERNAL_STORAGE_ROOT "/internal"
#define PERSISTENT_KEY_MAX_BYTES 256U
#define PERSISTENT_RECORD_MAX_BYTES 32768U

esp_err_t persistent_store_init( void );
bool persistent_store_is_available( void );

esp_err_t system_store_write( const char *a_key, const void *a_data, size_t a_length );
esp_err_t system_store_read( const char *a_key, void *a_data, size_t a_capacity, size_t *a_length );
esp_err_t system_store_remove( const char *a_key );
bool system_store_exists( const char *a_key );
