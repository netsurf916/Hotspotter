#include "memory_manager.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <stdint.h>
#include <string.h>

typedef struct memory_allocation
{
    void *pointer;
    size_t size;
    memory_owner_t owner;
    struct memory_allocation *next;
} memory_allocation_t;

static const char *TAG = "memory_manager";
static SemaphoreHandle_t manager_lock;
static memory_allocation_t *allocations;
static memory_stats_t app_stats[ APP_COUNT ];
static uint32_t platform_allocation_failures;

static bool owner_valid( memory_owner_t owner )
{
    if( owner.owner_class == MEMORY_OWNER_PLATFORM )
        return true;
    if( owner.owner_class != MEMORY_OWNER_APPLICATION &&
        owner.owner_class != MEMORY_OWNER_OPERATION )
        return false;
    return owner.app >= APP_HOME && owner.app < APP_COUNT;
}

static bool owner_matches( memory_owner_t left, memory_owner_t right )
{
    if( left.owner_class != right.owner_class )
        return false;
    if( left.owner_class == MEMORY_OWNER_PLATFORM )
        return true;
    if( left.app != right.app )
        return false;
    return left.owner_class != MEMORY_OWNER_OPERATION || left.operation == right.operation;
}

static void record_failure( memory_owner_t owner )
{
    if( owner.owner_class != MEMORY_OWNER_PLATFORM && owner_valid( owner ) )
        ++app_stats[ owner.app ].allocation_failures;
    else
        ++platform_allocation_failures;
}

static void account_add( memory_owner_t owner, size_t size )
{
    if( owner.owner_class == MEMORY_OWNER_PLATFORM )
        return;
    memory_stats_t *stats = &app_stats[ owner.app ];
    stats->current_bytes += size;
    ++stats->allocation_count;
    if( stats->current_bytes > stats->peak_bytes )
        stats->peak_bytes = stats->current_bytes;
}

static void account_remove( memory_owner_t owner, size_t size )
{
    if( owner.owner_class == MEMORY_OWNER_PLATFORM )
        return;
    memory_stats_t *stats = &app_stats[ owner.app ];
    stats->current_bytes -= size;
    --stats->allocation_count;
}

static memory_allocation_t *find_allocation( void *pointer )
{
    for( memory_allocation_t *entry = allocations; entry; entry = entry->next )
        if( entry->pointer == pointer )
            return entry;
    return NULL;
}

static bool calculate_size( size_t count, size_t size, size_t *total )
{
    if( !count || !size )
    {
        *total = 0U;
        return true;
    }
    if( count > SIZE_MAX / size )
        return false;
    *total = count * size;
    return true;
}

esp_err_t memory_manager_init( void )
{
    if( manager_lock )
        return ESP_OK;
    if( heap_caps_get_total_size( MALLOC_CAP_SPIRAM ) == 0U )
    {
        ESP_LOGE( TAG, "usable PSRAM is required for managed application memory" );
        return ESP_ERR_NOT_SUPPORTED;
    }
    manager_lock = xSemaphoreCreateMutex();
    return manager_lock ? ESP_OK : ESP_ERR_NO_MEM;
}

memory_owner_t memory_manager_app_owner( app_id_t app )
{
    return ( memory_owner_t ){
        .owner_class = MEMORY_OWNER_APPLICATION, .app = app, .operation = 0U };
}

memory_owner_t memory_manager_operation_owner( app_id_t app, uint16_t operation )
{
    return ( memory_owner_t ){
        .owner_class = MEMORY_OWNER_OPERATION, .app = app, .operation = operation };
}

void *memory_manager_calloc( memory_owner_t owner, size_t count, size_t size )
{
    size_t total = 0U;
    if( !manager_lock || !owner_valid( owner ) || !calculate_size( count, size, &total ) || !total )
        return NULL;

    void *pointer = heap_caps_calloc( count, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
    if( !pointer )
    {
        xSemaphoreTake( manager_lock, portMAX_DELAY );
        record_failure( owner );
        xSemaphoreGive( manager_lock );
        return NULL;
    }

    memory_allocation_t *entry =
        heap_caps_malloc( sizeof( *entry ), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT );
    if( !entry )
    {
        heap_caps_free( pointer );
        xSemaphoreTake( manager_lock, portMAX_DELAY );
        record_failure( owner );
        xSemaphoreGive( manager_lock );
        return NULL;
    }

    *entry = ( memory_allocation_t ){ .pointer = pointer, .size = total, .owner = owner };
    xSemaphoreTake( manager_lock, portMAX_DELAY );
    entry->next = allocations;
    allocations = entry;
    account_add( owner, total );
    xSemaphoreGive( manager_lock );
    return pointer;
}

void *memory_manager_resize( memory_owner_t owner, void *pointer, size_t count, size_t size )
{
    size_t requested = 0U;
    if( !manager_lock || !owner_valid( owner ) || !calculate_size( count, size, &requested ) )
        return NULL;
    if( !pointer )
        return memory_manager_calloc( owner, count, size );
    if( !requested )
        return memory_manager_free( owner, pointer ) ? NULL : pointer;

    xSemaphoreTake( manager_lock, portMAX_DELAY );
    memory_allocation_t *entry = find_allocation( pointer );
    if( !entry || !owner_matches( entry->owner, owner ) )
    {
        xSemaphoreGive( manager_lock );
        ESP_LOGE( TAG, "resize rejected for untracked or mismatched pointer %p", pointer );
        return NULL;
    }

    size_t old_size = entry->size;
    if( requested == old_size )
    {
        xSemaphoreGive( manager_lock );
        return pointer;
    }

    void *replacement =
        heap_caps_realloc( pointer, requested, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
    if( !replacement )
    {
        record_failure( owner );
        xSemaphoreGive( manager_lock );
        return NULL;
    }
    if( requested > old_size )
        memset( (uint8_t *)replacement + old_size, 0, requested - old_size );

    entry->pointer = replacement;
    entry->size = requested;
    if( owner.owner_class != MEMORY_OWNER_PLATFORM )
    {
        memory_stats_t *stats = &app_stats[ owner.app ];
        stats->current_bytes = stats->current_bytes - old_size + requested;
        if( stats->current_bytes > stats->peak_bytes )
            stats->peak_bytes = stats->current_bytes;
    }
    xSemaphoreGive( manager_lock );
    return replacement;
}

bool memory_manager_free( memory_owner_t owner, void *pointer )
{
    if( !pointer )
        return true;
    if( !manager_lock || !owner_valid( owner ) )
        return false;

    xSemaphoreTake( manager_lock, portMAX_DELAY );
    memory_allocation_t **link = &allocations;
    while( *link )
    {
        memory_allocation_t *entry = *link;
        if( entry->pointer == pointer )
        {
            if( !owner_matches( entry->owner, owner ) )
            {
                xSemaphoreGive( manager_lock );
                ESP_LOGE( TAG, "free rejected for mismatched pointer %p", pointer );
                return false;
            }
            *link = entry->next;
            account_remove( entry->owner, entry->size );
            xSemaphoreGive( manager_lock );
            heap_caps_free( entry->pointer );
            heap_caps_free( entry );
            return true;
        }
        link = &( *link )->next;
    }
    xSemaphoreGive( manager_lock );
    ESP_LOGE( TAG, "free rejected for untracked pointer %p", pointer );
    return false;
}

static size_t release_matching( app_id_t app, bool match_operation, uint16_t operation )
{
    if( !manager_lock || app < APP_HOME || app >= APP_COUNT )
        return 0U;

    size_t reclaimed = 0U;
    memory_allocation_t *released = NULL;
    xSemaphoreTake( manager_lock, portMAX_DELAY );
    memory_allocation_t **link = &allocations;
    while( *link )
    {
        memory_allocation_t *entry = *link;
        bool app_owned =
            entry->owner.owner_class != MEMORY_OWNER_PLATFORM && entry->owner.app == app;
        bool operation_matches =
            !match_operation || ( entry->owner.owner_class == MEMORY_OWNER_OPERATION &&
                                  entry->owner.operation == operation );
        if( app_owned && operation_matches )
        {
            *link = entry->next;
            reclaimed += entry->size;
            account_remove( entry->owner, entry->size );
            entry->next = released;
            released = entry;
            continue;
        }
        link = &( *link )->next;
    }
    xSemaphoreGive( manager_lock );

    while( released )
    {
        memory_allocation_t *next = released->next;
        heap_caps_free( released->pointer );
        heap_caps_free( released );
        released = next;
    }
    return reclaimed;
}

size_t memory_manager_release_app( app_id_t app )
{
    return release_matching( app, false, 0U );
}

size_t memory_manager_release_operation( app_id_t app, uint16_t operation )
{
    return release_matching( app, true, operation );
}

memory_stats_t memory_manager_app_stats( app_id_t app )
{
    memory_stats_t result = { 0 };
    if( !manager_lock || app < APP_HOME || app >= APP_COUNT )
        return result;
    xSemaphoreTake( manager_lock, portMAX_DELAY );
    result = app_stats[ app ];
    xSemaphoreGive( manager_lock );
    return result;
}

size_t memory_manager_app_allocation_count( app_id_t app )
{
    return memory_manager_app_stats( app ).allocation_count;
}
