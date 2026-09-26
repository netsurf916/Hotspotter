/**
    memory.c : Hotspotter managed PSRAM service
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/
#include "memory.h"

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include <string.h>

typedef struct memory_allocation
{
    void *pointer;
    size_t size;
    memory_owner_t owner;
    struct memory_allocation *next;
} memory_allocation_t;

typedef struct memory_owner_stats
{
    memory_owner_t owner;
    memory_stats_t stats;
    struct memory_owner_stats *next;
} memory_owner_stats_t;

static SemaphoreHandle_t lock;
static memory_allocation_t *allocations;
static memory_owner_stats_t *owners;

static memory_owner_stats_t *owner_stats( memory_owner_t a_owner, bool a_create )
{
    memory_owner_stats_t *entry = owners;
    while( NULL != entry )
    {
        if( entry->owner == a_owner )
            return entry;
        entry = entry->next;
    }
    if( !a_create )
        return NULL;

    entry = heap_caps_calloc( 1U, sizeof( *entry ), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT );
    if( NULL != entry )
    {
        entry->owner = a_owner;
        entry->next = owners;
        owners = entry;
    }
    return entry;
}

static bool total_size( size_t a_count, size_t a_size, size_t *a_total )
{
    if( NULL == a_total || 0U == a_count || 0U == a_size || a_count > SIZE_MAX / a_size )
        return false;
    *a_total = a_count * a_size;
    return true;
}

esp_err_t memory_init( void )
{
    if( NULL != lock )
        return ESP_OK;
    if( 0U == heap_caps_get_total_size( MALLOC_CAP_SPIRAM ) )
        return ESP_ERR_NOT_SUPPORTED;
    lock = xSemaphoreCreateMutex();
    return NULL != lock ? ESP_OK : ESP_ERR_NO_MEM;
}

void *memory_calloc( memory_owner_t a_owner, size_t a_count, size_t a_size )
{
    size_t size = 0U;
    if( NULL == lock || !total_size( a_count, a_size, &size ) )
        return NULL;

    void *pointer = heap_caps_calloc( a_count, a_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
    memory_allocation_t *allocation = NULL;
    if( NULL != pointer )
        allocation =
            heap_caps_calloc( 1U, sizeof( *allocation ), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT );

    xSemaphoreTake( lock, portMAX_DELAY );
    memory_owner_stats_t *stats = owner_stats( a_owner, true );
    if( NULL == pointer || NULL == allocation || NULL == stats )
    {
        if( NULL != stats )
            ++stats->stats.allocation_failures;
        xSemaphoreGive( lock );
        heap_caps_free( allocation );
        heap_caps_free( pointer );
        return NULL;
    }

    allocation->pointer = pointer;
    allocation->size = size;
    allocation->owner = a_owner;
    allocation->next = allocations;
    allocations = allocation;

    stats->stats.current_bytes += size;
    ++stats->stats.allocation_count;
    if( stats->stats.current_bytes > stats->stats.peak_bytes )
        stats->stats.peak_bytes = stats->stats.current_bytes;
    xSemaphoreGive( lock );
    return pointer;
}

void *memory_resize( memory_owner_t a_owner, void *a_pointer, size_t a_count, size_t a_size )
{
    if( NULL == a_pointer )
        return memory_calloc( a_owner, a_count, a_size );

    size_t requested = 0U;
    if( NULL == lock || !total_size( a_count, a_size, &requested ) )
        return NULL;

    xSemaphoreTake( lock, portMAX_DELAY );
    memory_allocation_t *allocation = allocations;
    while( NULL != allocation && allocation->pointer != a_pointer )
        allocation = allocation->next;
    if( NULL == allocation || allocation->owner != a_owner )
    {
        xSemaphoreGive( lock );
        return NULL;
    }

    const size_t old_size = allocation->size;
    void *replacement =
        heap_caps_realloc( a_pointer, requested, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
    if( NULL == replacement )
    {
        memory_owner_stats_t *stats = owner_stats( a_owner, true );
        if( NULL != stats )
            ++stats->stats.allocation_failures;
        xSemaphoreGive( lock );
        return NULL;
    }

    if( requested > old_size )
        memset( (uint8_t *)replacement + old_size, 0, requested - old_size );

    allocation->pointer = replacement;
    allocation->size = requested;
    memory_owner_stats_t *stats = owner_stats( a_owner, true );
    if( NULL != stats )
    {
        stats->stats.current_bytes = stats->stats.current_bytes - old_size + requested;
        if( stats->stats.current_bytes > stats->stats.peak_bytes )
            stats->stats.peak_bytes = stats->stats.current_bytes;
    }
    xSemaphoreGive( lock );
    return replacement;
}

bool memory_free( memory_owner_t a_owner, void *a_pointer )
{
    if( NULL == a_pointer )
        return true;
    if( NULL == lock )
        return false;

    xSemaphoreTake( lock, portMAX_DELAY );
    memory_allocation_t **link = &allocations;
    while( NULL != *link )
    {
        memory_allocation_t *allocation = *link;
        if( allocation->pointer == a_pointer )
        {
            if( allocation->owner != a_owner )
            {
                xSemaphoreGive( lock );
                return false;
            }
            *link = allocation->next;
            memory_owner_stats_t *stats = owner_stats( a_owner, false );
            if( NULL != stats )
            {
                stats->stats.current_bytes -= allocation->size;
                --stats->stats.allocation_count;
            }
            xSemaphoreGive( lock );
            heap_caps_free( allocation->pointer );
            heap_caps_free( allocation );
            return true;
        }
        link = &( *link )->next;
    }
    xSemaphoreGive( lock );
    return false;
}

size_t memory_release_owner( memory_owner_t a_owner )
{
    if( NULL == lock )
        return 0U;

    size_t released = 0U;
    memory_allocation_t *free_list = NULL;
    xSemaphoreTake( lock, portMAX_DELAY );
    memory_allocation_t **link = &allocations;
    while( NULL != *link )
    {
        memory_allocation_t *allocation = *link;
        if( allocation->owner == a_owner )
        {
            *link = allocation->next;
            released += allocation->size;
            allocation->next = free_list;
            free_list = allocation;
            continue;
        }
        link = &( *link )->next;
    }

    memory_owner_stats_t *stats = owner_stats( a_owner, false );
    if( NULL != stats )
    {
        stats->stats.current_bytes = 0U;
        stats->stats.allocation_count = 0U;
    }
    xSemaphoreGive( lock );

    while( NULL != free_list )
    {
        memory_allocation_t *next = free_list->next;
        heap_caps_free( free_list->pointer );
        heap_caps_free( free_list );
        free_list = next;
    }
    return released;
}

void memory_stats( memory_owner_t a_owner, memory_stats_t *a_stats )
{
    if( NULL == a_stats )
        return;
    memset( a_stats, 0, sizeof( *a_stats ) );
    if( NULL == lock )
        return;

    xSemaphoreTake( lock, portMAX_DELAY );
    memory_owner_stats_t *stats = owner_stats( a_owner, false );
    if( NULL != stats )
        *a_stats = stats->stats;
    xSemaphoreGive( lock );
}
