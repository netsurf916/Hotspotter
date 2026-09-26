#include "event.h"

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include <stddef.h>

#define EVENT_OBSERVER_MAX 16U

typedef struct
{
    event_handler_t handler;
    void *context;
} observer_t;
static observer_t observers[ EVENT_OBSERVER_MAX ];
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;

const char *event_type_name( event_type_t type )
{
    switch( type )
    {
        case EVENT_BOOT:
            return "boot";
        case EVENT_SERVICE_READY:
            return "service_ready";
        case EVENT_SERVICE_FAILED:
            return "service_failed";
        case EVENT_STORAGE_MOUNTED:
            return "storage_mounted";
        case EVENT_STORAGE_LOST:
            return "storage_lost";
        case EVENT_INTERNAL_STORAGE_MOUNTED:
            return "internal_storage_mounted";
        case EVENT_INTERNAL_STORAGE_FORMATTED:
            return "internal_storage_formatted";
        case EVENT_INTERNAL_STORAGE_MOUNT_FAILED:
            return "internal_storage_mount_failed";
        case EVENT_GPS_AVAILABLE:
            return "gps_available";
        case EVENT_GPS_FIX_ACQUIRED:
            return "gps_fix_acquired";
        case EVENT_GPS_FIX_LOST:
            return "gps_fix_lost";
        case EVENT_BATTERY_CHANGED:
            return "battery_changed";
        case EVENT_INPUT:
            return "input";
        case EVENT_GESTURE:
            return "gesture";
        case EVENT_NETWORK_CONNECTED:
            return "network_connected";
        case EVENT_NETWORK_DISCONNECTED:
            return "network_disconnected";
        case EVENT_AUDIO_CAPTURE_STARTED:
            return "audio_capture_started";
        case EVENT_AUDIO_CAPTURE_STOPPED:
            return "audio_capture_stopped";
        case EVENT_AUDIO_OUTPUT_STARTED:
            return "audio_output_started";
        case EVENT_AUDIO_OUTPUT_STOPPED:
            return "audio_output_stopped";
        case EVENT_APP_ENTERED:
            return "app_entered";
        case EVENT_APP_LEFT:
            return "app_left";
        case EVENT_NOTIFICATION:
            return "notification";
        case EVENT_WARNING:
            return "warning";
        case EVENT_ERROR:
            return "error";
        case EVENT_TYPE_COUNT:
        default:
            return "unknown";
    }
}

const char *event_source_name( uint16_t source )
{
    switch( source )
    {
        case EVENT_SOURCE_CONFIGURATION:
            return "configuration";
        case EVENT_SOURCE_TIME:
            return "time";
        case EVENT_SOURCE_I2C:
            return "i2c";
        case EVENT_SOURCE_SPI:
            return "spi";
        case EVENT_SOURCE_DISPLAY:
            return "display";
        case EVENT_SOURCE_INPUT:
            return "input";
        case EVENT_SOURCE_TOUCH:
            return "touch";
        case EVENT_SOURCE_GESTURE:
            return "gesture";
        case EVENT_SOURCE_BATTERY:
            return "battery";
        case EVENT_SOURCE_GPS:
            return "gps";
        case EVENT_SOURCE_STORAGE:
            return "storage";
        case EVENT_SOURCE_AUDIO_OUTPUT:
            return "audio_output";
        case EVENT_SOURCE_AUDIO_CAPTURE:
            return "audio_capture";
        case EVENT_SOURCE_NETWORK:
            return "network";
        case EVENT_SOURCE_NOTIFICATION:
            return "notification";
        case EVENT_SOURCE_APPLICATION:
            return "application";
        case EVENT_SOURCE_SYSTEM:
            return "system";
        default:
            return "unknown";
    }
}

bool event_subscribe( event_handler_t handler, void *context )
{
    if( !handler )
        return false;
    bool added = false;
    portENTER_CRITICAL( &lock );
    for( size_t i = 0; i < EVENT_OBSERVER_MAX; ++i )
    {
        if( observers[ i ].handler == handler && observers[ i ].context == context )
        {
            added = true;
            break;
        }
        if( !observers[ i ].handler )
        {
            observers[ i ] = ( observer_t ){ handler, context };
            added = true;
            break;
        }
    }
    portEXIT_CRITICAL( &lock );
    return added;
}

void event_unsubscribe( event_handler_t handler, void *context )
{
    portENTER_CRITICAL( &lock );
    for( size_t i = 0; i < EVENT_OBSERVER_MAX; ++i )
    {
        if( observers[ i ].handler == handler && observers[ i ].context == context )
        {
            observers[ i ] = ( observer_t ){ 0 };
            break;
        }
    }
    portEXIT_CRITICAL( &lock );
}

void event_emit_values(
    event_type_t type, uint16_t source, int32_t value, int32_t value2, int32_t value3 )
{
    if( type >= EVENT_TYPE_COUNT )
        return;

    observer_t snapshot[ EVENT_OBSERVER_MAX ];
    portENTER_CRITICAL( &lock );
    for( size_t i = 0; i < EVENT_OBSERVER_MAX; ++i )
        snapshot[ i ] = observers[ i ];
    portEXIT_CRITICAL( &lock );

    event_t event = {
        .type = type,
        .source = source,
        .value = value,
        .value2 = value2,
        .value3 = value3,
        .monotonic_us = esp_timer_get_time(),
    };

    for( size_t i = 0; i < EVENT_OBSERVER_MAX; ++i )
        if( snapshot[ i ].handler )
            snapshot[ i ].handler( &event, snapshot[ i ].context );
}

void event_emit( event_type_t type, uint16_t source, int32_t value )
{
    event_emit_values( type, source, value, 0, 0 );
}
