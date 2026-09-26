#include "log_service.h"

#include "services/storage/storage.h"
#include "services/time/time_service.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#define LOG_PENDING_CAPACITY 64U
#define LOG_PATH STORAGE_LOG_DIRECTORY "/system.log"

static log_entry_t history[ LOG_HISTORY_CAPACITY ];
static size_t head;
static size_t count;
static log_entry_t pending[ LOG_PENDING_CAPACITY ];
static size_t pending_read;
static size_t pending_write;
static size_t pending_count;
static bool persist_busy;
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;

static const char *log_level_name( log_level_t level )
{
    switch( level )
    {
        case LOG_DEBUG:
            return "debug";
        case LOG_INFO:
            return "info";
        case LOG_WARNING:
            return "warning";
        case LOG_ERROR:
            return "error";
        default:
            return "unknown";
    }
}

static void format_event_message( const event_t *event, char *message, size_t capacity )
{
    const char *name = event_type_name( event->type );
    const char *source = event_source_name( event->source );

    switch( event->type )
    {
        case EVENT_SERVICE_FAILED:
        case EVENT_STORAGE_LOST:
            snprintf( message,
                      capacity,
                      "%s source=%s error=%s",
                      name,
                      source,
                      esp_err_to_name( (esp_err_t)event->value ) );
            break;
        case EVENT_BATTERY_CHANGED:
            snprintf( message,
                      capacity,
                      "%s source=%s percentage=%ld",
                      name,
                      source,
                      (long)event->value );
            break;
        case EVENT_NETWORK_DISCONNECTED:
            snprintf(
                message, capacity, "%s source=%s reason=%ld", name, source, (long)event->value );
            break;
        case EVENT_AUDIO_CAPTURE_STARTED:
        case EVENT_AUDIO_OUTPUT_STARTED:
            snprintf( message,
                      capacity,
                      "%s source=%s sample_rate_hz=%ld",
                      name,
                      source,
                      (long)event->value );
            break;
        case EVENT_WARNING:
        case EVENT_ERROR:
            snprintf(
                message, capacity, "%s source=%s code=%ld", name, source, (long)event->value );
            break;
        default:
            snprintf( message, capacity, "%s source=%s", name, source );
            break;
    }
}

static void event_logger( const event_t *event, void *context )
{
    (void)context;
    char message[ LOG_MESSAGE_MAX ];
    format_event_message( event, message, sizeof( message ) );
    log_service_write( event->type == EVENT_ERROR     ? LOG_ERROR
                       : event->type == EVENT_WARNING ? LOG_WARNING
                                                      : LOG_INFO,
                       "event",
                       message );
}

esp_err_t log_service_init( void )
{
    return event_subscribe( event_logger, NULL ) ? ESP_OK : ESP_ERR_NO_MEM;
}

static void queue_pending( const log_entry_t *entry )
{
    size_t capacity = persist_busy ? LOG_PENDING_CAPACITY - 1U : LOG_PENDING_CAPACITY;
    if( pending_count == capacity )
    {
        pending_read = ( pending_read + 1U ) % LOG_PENDING_CAPACITY;
        --pending_count;
    }
    pending[ pending_write ] = *entry;
    pending_write = ( pending_write + 1U ) % LOG_PENDING_CAPACITY;
    ++pending_count;
}

static bool write_field( FILE *file, const char *text )
{
    for( ; text && *text; ++text )
    {
        char value = *text;
        if( value == '\n' || value == '\r' || value == '\t' )
            value = ' ';
        if( fputc( value, file ) == EOF )
            return false;
    }
    return true;
}

static bool persist_entry( const log_entry_t *entry )
{
    if( !storage_is_available() )
        return false;
    if( mkdir( STORAGE_LOG_DIRECTORY, 0775 ) != 0 && errno != EEXIST )
        return false;

    FILE *file = fopen( LOG_PATH, "a" );
    if( !file )
        return false;

    time_t utc = time_service_valid() ? time_service_now() : 0;
    bool ok = fprintf( file,
                       "%lld\t%lld\t%s\t",
                       (long long)utc,
                       (long long)entry->monotonic_us,
                       log_level_name( entry->level ) ) >= 0;
    if( ok )
        ok = write_field( file, entry->component );
    if( ok )
        ok = fputc( '\t', file ) != EOF;
    if( ok )
        ok = write_field( file, entry->message );
    if( ok )
        ok = fputc( '\n', file ) != EOF;
    if( fflush( file ) != 0 )
        ok = false;
    if( fclose( file ) != 0 )
        ok = false;
    return ok;
}

void log_service_write( log_level_t level, const char *component, const char *message )
{
    log_entry_t entry = { .monotonic_us = esp_timer_get_time(), .level = level };
    snprintf( entry.component, sizeof( entry.component ), "%s", component ? component : "system" );
    snprintf( entry.message, sizeof( entry.message ), "%s", message ? message : "" );

    portENTER_CRITICAL( &lock );
    history[ head ] = entry;
    head = ( head + 1U ) % LOG_HISTORY_CAPACITY;
    if( count < LOG_HISTORY_CAPACITY )
        ++count;
    queue_pending( &entry );
    portEXIT_CRITICAL( &lock );

    switch( level )
    {
        case LOG_ERROR:
            ESP_LOGE( entry.component, "%s", entry.message );
            break;
        case LOG_WARNING:
            ESP_LOGW( entry.component, "%s", entry.message );
            break;
        case LOG_DEBUG:
            ESP_LOGD( entry.component, "%s", entry.message );
            break;
        default:
            ESP_LOGI( entry.component, "%s", entry.message );
            break;
    }
}

static bool persist_one( void )
{
    if( !storage_is_available() )
        return false;

    portENTER_CRITICAL( &lock );
    if( persist_busy || pending_count == 0U )
    {
        portEXIT_CRITICAL( &lock );
        return false;
    }
    persist_busy = true;
    log_entry_t entry = pending[ pending_read ];
    pending_read = ( pending_read + 1U ) % LOG_PENDING_CAPACITY;
    --pending_count;
    portEXIT_CRITICAL( &lock );

    bool persisted = persist_entry( &entry );

    portENTER_CRITICAL( &lock );
    if( !persisted )
    {
        pending_read = ( pending_read + LOG_PENDING_CAPACITY - 1U ) % LOG_PENDING_CAPACITY;
        pending[ pending_read ] = entry;
        ++pending_count;
    }
    persist_busy = false;
    portEXIT_CRITICAL( &lock );
    return persisted;
}

void log_service_poll( void )
{
    (void)persist_one();
}

void log_service_flush( void )
{
    while( persist_one() )
    {
    }
}

size_t log_service_history_count( void )
{
    portENTER_CRITICAL( &lock );
    size_t result = count;
    portEXIT_CRITICAL( &lock );
    return result;
}

bool log_service_history_get( size_t newest_index, log_entry_t *entry )
{
    if( !entry )
        return false;
    bool ok = false;
    portENTER_CRITICAL( &lock );
    if( newest_index < count )
    {
        size_t index = ( head + LOG_HISTORY_CAPACITY - 1U - newest_index ) % LOG_HISTORY_CAPACITY;
        *entry = history[ index ];
        ok = true;
    }
    portEXIT_CRITICAL( &lock );
    return ok;
}
