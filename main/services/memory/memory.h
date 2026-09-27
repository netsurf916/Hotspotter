/**
    memory.h : Hotspotter managed PSRAM service
    Description: Owner-aware PSRAM allocation, reclamation, and diagnostics without app-framework coupling.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/
#pragma once

#include "esp_err.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef uint16_t memory_owner_t;

enum
{
    MEMORY_OWNER_PLATFORM = 0,
    MEMORY_OWNER_CHARACTERIZATION = 1,
    MEMORY_OWNER_CONNECTIVITY = 2,
    MEMORY_OWNER_PROFILE = 3,
    MEMORY_OWNER_LOGGING = 4,
    MEMORY_OWNER_UI = 5,
    MEMORY_OWNER_WIFI = 6,
    MEMORY_OWNER_UPDATE = 7,
};

typedef struct
{
    size_t current_bytes;
    size_t peak_bytes;
    size_t allocation_count;
    uint32_t allocation_failures;
} memory_stats_t;

esp_err_t memory_init( void );
void *memory_calloc( memory_owner_t a_owner, size_t a_count, size_t a_size );
void *memory_resize( memory_owner_t a_owner, void *a_pointer, size_t a_count, size_t a_size );
bool memory_free( memory_owner_t a_owner, void *a_pointer );
size_t memory_release_owner( memory_owner_t a_owner );
void memory_stats( memory_owner_t a_owner, memory_stats_t *a_stats );
