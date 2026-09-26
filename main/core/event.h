#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum
{
    EVENT_SOURCE_CONFIGURATION = 0,
    EVENT_SOURCE_TIME,
    EVENT_SOURCE_I2C,
    EVENT_SOURCE_SPI,
    EVENT_SOURCE_DISPLAY,
    EVENT_SOURCE_INPUT,
    EVENT_SOURCE_TOUCH,
    EVENT_SOURCE_GESTURE,
    EVENT_SOURCE_BATTERY,
    EVENT_SOURCE_GPS,
    EVENT_SOURCE_STORAGE,
    EVENT_SOURCE_AUDIO_OUTPUT,
    EVENT_SOURCE_AUDIO_CAPTURE,
    EVENT_SOURCE_NETWORK,
    EVENT_SOURCE_NOTIFICATION,
    EVENT_SOURCE_APPLICATION,
    EVENT_SOURCE_SYSTEM = 0xffffU,
} event_source_t;

typedef enum
{
    EVENT_BOOT = 0,
    EVENT_SERVICE_READY,
    EVENT_SERVICE_FAILED,
    EVENT_STORAGE_MOUNTED,
    EVENT_STORAGE_LOST,
    EVENT_INTERNAL_STORAGE_MOUNTED,
    EVENT_INTERNAL_STORAGE_FORMATTED,
    EVENT_INTERNAL_STORAGE_MOUNT_FAILED,
    EVENT_GPS_AVAILABLE,
    EVENT_GPS_FIX_ACQUIRED,
    EVENT_GPS_FIX_LOST,
    EVENT_BATTERY_CHANGED,
    EVENT_INPUT,
    EVENT_GESTURE,
    EVENT_NETWORK_CONNECTED,
    EVENT_NETWORK_DISCONNECTED,
    EVENT_AUDIO_CAPTURE_STARTED,
    EVENT_AUDIO_CAPTURE_STOPPED,
    EVENT_AUDIO_OUTPUT_STARTED,
    EVENT_AUDIO_OUTPUT_STOPPED,
    EVENT_APP_ENTERED,
    EVENT_APP_LEFT,
    EVENT_NOTIFICATION,
    EVENT_WARNING,
    EVENT_ERROR,
    EVENT_TYPE_COUNT,
} event_type_t;

typedef struct
{
    event_type_t type;
    uint16_t source;
    int32_t value;
    int32_t value2;
    int32_t value3;
    int64_t monotonic_us;
} event_t;

typedef void ( *event_handler_t )( const event_t *event, void *context );

const char *event_type_name( event_type_t type );
const char *event_source_name( uint16_t source );
bool event_subscribe( event_handler_t handler, void *context );
void event_unsubscribe( event_handler_t handler, void *context );
void event_emit( event_type_t type, uint16_t source, int32_t value );
void event_emit_values(
    event_type_t type, uint16_t source, int32_t value, int32_t value2, int32_t value3 );
