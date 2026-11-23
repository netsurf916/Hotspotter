#include "input.h"

#include "bsp/tdeck.h"
#include "core/event.h"
#include "keyboard.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <stddef.h>

#define DEBOUNCE_US 30000LL
#define LONG_SELECT_US 800000LL
#define BACK_HOLD_US 1500000LL
#define QUEUE_CAPACITY 64U

static input_event_t queue[ QUEUE_CAPACITY ];
static size_t q_read, q_write;
static bool trackball_enabled;
static bool select_suspended;
static bool select_down;
static bool wake_suppress_select;
static bool activity_latched;
static bool locked;
static bool lock_hold_fired;
static int64_t select_started_us;
static int64_t last_dir_us[ 4 ];
static int last_dir_level[ 4 ] = { 1, 1, 1, 1 };
static const char *TAG = "input";

static bool enqueue( input_type_t type, int32_t value )
{
    size_t next = ( q_write + 1U ) % QUEUE_CAPACITY;
    if( next == q_read )
        return false;
    queue[ q_write ] = ( input_event_t ){ type, value };
    q_write = next;
    activity_latched = true;
    event_emit_values( EVENT_INPUT, EVENT_SOURCE_INPUT, type, value, 0 );
    return true;
}

esp_err_t input_init( void )
{
    esp_err_t keyboard_result = keyboard_init();
    uint64_t mask = ( 1ULL << TDECK_TRACKBALL_UP_PIN ) | ( 1ULL << TDECK_TRACKBALL_DOWN_PIN ) |
                    ( 1ULL << TDECK_TRACKBALL_LEFT_PIN ) | ( 1ULL << TDECK_TRACKBALL_RIGHT_PIN ) |
                    ( 1ULL << TDECK_TRACKBALL_SELECT_PIN );
    gpio_config_t cfg = { .pin_bit_mask = mask,
                          .mode = GPIO_MODE_INPUT,
                          .pull_up_en = GPIO_PULLUP_ENABLE,
                          .intr_type = GPIO_INTR_DISABLE };
    esp_err_t err = gpio_config( &cfg );
    trackball_enabled = false;
    activity_latched = false;
    locked = false;
    lock_hold_fired = false;
    if( err != ESP_OK )
        return err;

    if( keyboard_result != ESP_OK )
        ESP_LOGW( TAG, "keyboard unavailable: %s", esp_err_to_name( keyboard_result ) );
    return ESP_OK;
}

void input_poll( void )
{
    keyboard_poll();
    uint8_t key = 0;
    while( keyboard_get( &key ) )
    {
        activity_latched = true;
        if( !locked )
            (void)enqueue( INPUT_CHARACTER, (int32_t)key );
    }

    if( !trackball_enabled )
        return;
    const int pins[ 4 ] = { TDECK_TRACKBALL_UP_PIN,
                            TDECK_TRACKBALL_DOWN_PIN,
                            TDECK_TRACKBALL_LEFT_PIN,
                            TDECK_TRACKBALL_RIGHT_PIN };
    const input_type_t types[ 4 ] = { INPUT_UP, INPUT_DOWN, INPUT_LEFT, INPUT_RIGHT };
    int64_t now = esp_timer_get_time();
    for( size_t i = 0; i < 4U; ++i )
    {
        int level = gpio_get_level( pins[ i ] );
        if( !level && last_dir_level[ i ] && now - last_dir_us[ i ] >= DEBOUNCE_US )
        {
            activity_latched = true;
            if( !locked )
                (void)enqueue( types[ i ], 0 );
            last_dir_us[ i ] = now;
        }
        last_dir_level[ i ] = level;
    }
    bool down = !gpio_get_level( TDECK_TRACKBALL_SELECT_PIN );
    if( wake_suppress_select )
    {
        if( !down )
            wake_suppress_select = false;
        select_down = down;
        select_started_us = 0;
        lock_hold_fired = false;
        return;
    }

    if( down && !select_down )
    {
        activity_latched = true;
        select_down = true;
        select_started_us = now;
        lock_hold_fired = false;
    }

    if( select_down && !lock_hold_fired && select_started_us > 0 &&
        now - select_started_us >= INPUT_LOCK_HOLD_US )
    {
        lock_hold_fired = true;
        input_set_locked( !locked );
    }

    if( !down && select_down )
    {
        const int64_t duration = now - select_started_us;
        select_down = false;
        select_started_us = 0;

        if( lock_hold_fired || locked || select_suspended )
        {
            lock_hold_fired = false;
            return;
        }

        if( duration >= BACK_HOLD_US )
            (void)enqueue( INPUT_BACK, 0 );
        else if( duration >= LONG_SELECT_US )
            (void)enqueue( INPUT_LONG_SELECT, 0 );
        else if( duration >= DEBOUNCE_US )
            (void)enqueue( INPUT_SELECT, 0 );
    }
}

bool input_inject( input_type_t a_type, int32_t a_value )
{
    activity_latched = true;
    if( locked )
        return false;
    return enqueue( a_type, a_value );
}

bool input_get( input_event_t *event )
{
    if( !event || q_read == q_write )
        return false;
    *event = queue[ q_read ];
    q_read = ( q_read + 1U ) % QUEUE_CAPACITY;
    return true;
}

void input_consume_wake( void )
{
    q_read = q_write;

    for( size_t i = 0U; i < 4U; ++i )
    {
        const int pins[ 4 ] = { TDECK_TRACKBALL_UP_PIN,
                                TDECK_TRACKBALL_DOWN_PIN,
                                TDECK_TRACKBALL_LEFT_PIN,
                                TDECK_TRACKBALL_RIGHT_PIN };
        last_dir_level[ i ] = gpio_get_level( pins[ i ] );
    }

    if( !gpio_get_level( TDECK_TRACKBALL_SELECT_PIN ) )
        wake_suppress_select = true;
    select_down = false;
    select_started_us = 0;
    lock_hold_fired = false;
}

bool input_activity_pending( void )
{
    const bool pending = activity_latched || q_read != q_write;
    activity_latched = false;
    return pending;
}

void input_set_trackball_enabled( bool enabled )
{
    trackball_enabled = enabled;
    select_down = false;
    select_started_us = 0;
    lock_hold_fired = false;
}
bool input_trackball_enabled( void )
{
    return trackball_enabled;
}
void input_primary_select_suspend( void )
{
    select_suspended = true;
    select_down = false;
    select_started_us = 0;
    lock_hold_fired = false;
}
void input_primary_select_resume( void )
{
    select_down = false;
    select_started_us = 0;
    lock_hold_fired = false;
    select_suspended = false;
}
bool input_primary_select_available( void )
{
    return trackball_enabled && !select_suspended;
}

bool input_locked( void )
{
    return locked;
}

void input_set_locked( bool a_locked )
{
    if( locked == a_locked )
        return;

    locked = a_locked;
    q_read = q_write;
    activity_latched = true;
    ESP_LOGI( TAG, "user input %s", locked ? "locked" : "unlocked" );
}
