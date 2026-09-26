#pragma once

#include "app_descriptor.h"
#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum
{
    MEMORY_OWNER_PLATFORM = 0,
    MEMORY_OWNER_APPLICATION,
    MEMORY_OWNER_OPERATION,
} memory_owner_class_t;

typedef struct
{
    memory_owner_class_t owner_class;
    app_id_t app;
    uint16_t operation;
} memory_owner_t;

typedef struct
{
    size_t current_bytes;
    size_t peak_bytes;
    size_t allocation_count;
    uint32_t allocation_failures;
} memory_stats_t;

esp_err_t memory_manager_init( void );
memory_owner_t memory_manager_app_owner( app_id_t app );
memory_owner_t memory_manager_operation_owner( app_id_t app, uint16_t operation );
void *memory_manager_calloc( memory_owner_t owner, size_t count, size_t size );
void *memory_manager_resize( memory_owner_t owner, void *pointer, size_t count, size_t size );
bool memory_manager_free( memory_owner_t owner, void *pointer );
size_t memory_manager_release_app( app_id_t app );
size_t memory_manager_release_operation( app_id_t app, uint16_t operation );
memory_stats_t memory_manager_app_stats( app_id_t app );
size_t memory_manager_app_allocation_count( app_id_t app );
