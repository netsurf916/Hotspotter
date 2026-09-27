#include "gesture.h"

#include "touch.h"
#include "input.h"
#include "core/event.h"
#include "esp_timer.h"
#include <stddef.h>

#define GESTURE_QUEUE_CAPACITY 8U
#define TAP_MAX_MOVEMENT_PX 12
#define TAP_MAX_DURATION_MS 500U
#define LONG_PRESS_MIN_DURATION_MS 700U
#define SWIPE_MIN_DISTANCE_PX 24

static gesture_t queue[ GESTURE_QUEUE_CAPACITY ];
static size_t queue_read;
static size_t queue_write;
static bool tracking;
static bool cancelled;
static bool tap_candidate;
static uint16_t start_x;
static uint16_t start_y;
static uint16_t last_x;
static uint16_t last_y;
static int64_t started_us;
static uint32_t last_sequence;

static int absolute( int value )
{
    return value < 0 ? -value : value;
}

static void enqueue( gesture_t gesture )
{
    size_t next = ( queue_write + 1U ) % GESTURE_QUEUE_CAPACITY;
    if( next == queue_read )
    {
        queue_read = ( queue_read + 1U ) % GESTURE_QUEUE_CAPACITY;
    }
    queue[ queue_write ] = gesture;
    queue_write = next;
    event_emit_values(
        EVENT_GESTURE, EVENT_SOURCE_GESTURE, gesture.type, gesture.end_x, gesture.end_y );
}

void gesture_reset( void )
{
    queue_read = 0U;
    queue_write = 0U;
    tracking = false;
    cancelled = false;
    tap_candidate = false;
    started_us = 0;
    last_sequence = 0U;
}

void gesture_discard_pending( void )
{
    queue_read = 0U;
    queue_write = 0U;

    touch_sample_t sample;
    if( touch_sample_get( &sample ) )
    {
        last_sequence = sample.sequence;
        if( sample.pressed )
        {
            tracking = true;
            cancelled = true;
            tap_candidate = false;
            start_x = sample.x;
            start_y = sample.y;
            last_x = sample.x;
            last_y = sample.y;
            started_us = esp_timer_get_time();
            return;
        }
    }

    tracking = false;
    cancelled = false;
    tap_candidate = false;
    started_us = 0;
}

esp_err_t gesture_init( void )
{
    gesture_reset();
    return touch_available() ? ESP_OK : ESP_ERR_NOT_FOUND;
}

static gesture_type_t classify( uint32_t duration_ms, int dx, int dy )
{
    int distance_x = absolute( dx );
    int distance_y = absolute( dy );
    if( tap_candidate )
    {
        return duration_ms >= LONG_PRESS_MIN_DURATION_MS ? GESTURE_LONG_PRESS
               : duration_ms <= TAP_MAX_DURATION_MS      ? GESTURE_TAP
                                                         : GESTURE_NONE;
    }

    if( distance_x < SWIPE_MIN_DISTANCE_PX && distance_y < SWIPE_MIN_DISTANCE_PX )
    {
        return GESTURE_NONE;
    }
    if( distance_x >= distance_y )
    {
        return dx < 0 ? GESTURE_SWIPE_LEFT : GESTURE_SWIPE_RIGHT;
    }
    return dy < 0 ? GESTURE_SWIPE_UP : GESTURE_SWIPE_DOWN;
}

void gesture_poll( void )
{
    if( !touch_poll() )
    {
        return;
    }

    touch_sample_t sample;
    if( !touch_sample_get( &sample ) || sample.sequence == last_sequence )
    {
        return;
    }
    last_sequence = sample.sequence;

    if( sample.pressed )
    {
        if( !tracking )
        {
            tracking = true;
            cancelled = input_locked() || sample.point_count != 1U;
            tap_candidate = !cancelled;
            start_x = sample.x;
            start_y = sample.y;
            last_x = sample.x;
            last_y = sample.y;
            started_us = esp_timer_get_time();
        }
        else
        {
            cancelled = cancelled || input_locked() || sample.point_count != 1U;
            last_x = sample.x;
            last_y = sample.y;
            if( absolute( (int)last_x - (int)start_x ) > TAP_MAX_MOVEMENT_PX ||
                absolute( (int)last_y - (int)start_y ) > TAP_MAX_MOVEMENT_PX )
            {
                tap_candidate = false;
            }
        }
        return;
    }

    if( !tracking )
    {
        return;
    }

    uint32_t duration_ms =
        started_us > 0 ? (uint32_t)( ( esp_timer_get_time() - started_us ) / 1000LL ) : 0U;
    int dx = (int)last_x - (int)start_x;
    int dy = (int)last_y - (int)start_y;
    gesture_type_t type =
        cancelled || input_locked() ? GESTURE_NONE : classify( duration_ms, dx, dy );
    if( type != GESTURE_NONE )
    {
        enqueue( ( gesture_t ){ .type = type,
                                .start_x = start_x,
                                .start_y = start_y,
                                .end_x = last_x,
                                .end_y = last_y,
                                .duration_ms = duration_ms } );
    }
    tracking = false;
    cancelled = false;
    tap_candidate = false;
    started_us = 0;
}

bool gesture_get( gesture_t *gesture )
{
    if( !gesture || queue_read == queue_write )
    {
        return false;
    }
    *gesture = queue[ queue_read ];
    queue_read = ( queue_read + 1U ) % GESTURE_QUEUE_CAPACITY;
    return true;
}
