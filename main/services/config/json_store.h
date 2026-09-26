/**
    json_store.h : Hotspotter JSON configuration storage
    Description: cJSON serialization on top of the general scoped configuration store.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "cJSON.h"
#include "esp_err.h"

esp_err_t json_store_read( const char *a_scope, const char *a_key, cJSON **a_document );
esp_err_t json_store_write( const char *a_scope, const char *a_key, const cJSON *a_document );
esp_err_t json_store_erase( const char *a_scope, const char *a_key );
