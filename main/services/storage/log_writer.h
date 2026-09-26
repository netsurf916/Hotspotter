/**
    log_writer.h : Hotspotter asynchronous SD log writer
    Description: Builds JSON-line records and commits bounded bursts to SD.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/
#pragma once

#include "esp_err.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LOG_SEGMENT_COUNT 100U
#define LOG_SEGMENT_SIZE ( 4U * 1024U * 1024U )
#define LOG_FREE_RESERVE ( 64ULL * 1024ULL * 1024ULL )

typedef struct
{
    bool first_field;
    bool active;
} log_record_t;

esp_err_t log_writer_init( void );
bool log_begin( log_record_t *a_record, const char *a_type );
bool log_str( log_record_t *a_record, const char *a_key, const char *a_value );
bool log_int( log_record_t *a_record, const char *a_key, int64_t a_value );
bool log_uint( log_record_t *a_record, const char *a_key, uint64_t a_value );
bool log_bool( log_record_t *a_record, const char *a_key, bool a_value );
bool log_double( log_record_t *a_record, const char *a_key, double a_value );
bool log_hex( log_record_t *a_record, const char *a_key, const void *a_data, size_t a_length );
bool log_end( log_record_t *a_record );
bool log_writer_shutdown( uint32_t a_timeout_ms );
bool log_writer_has_error( void );
bool log_writer_is_active( void );
