#include "display_idle.h"

#include "display.h"
#include "services/input/gesture.h"
#include "services/input/input.h"
#include "services/input/touch.h"
#include "services/storage/persistent_store.h"

#include "esp_log.h"
#include "esp_timer.h"

#include <string.h>

#define DISPLAY_IDLE_STORE_KEY "display/idle"
#define DISPLAY_IDLE_POLICY_VERSION 1U
#define DISPLAY_IDLE_DEFAULT_BRIGHTNESS 100U
#define DISPLAY_IDLE_DEFAULT_DIM_SECONDS 60U
#define DISPLAY_IDLE_DEFAULT_OFF_SECONDS 120U
#define DISPLAY_IDLE_DIM_DIVISOR 4U
#define DISPLAY_IDLE_MIN_DIM_BRIGHTNESS 1U

typedef struct
{
    uint32_t version;
    display_idle_policy_t policy;
} display_idle_record_t;

static const char *TAG = "display_idle";
static display_idle_state_t state;
static display_idle_state_t attention_restore_state;
static int64_t last_activity_us;
static int64_t attention_until_us;
static bool attention_restore_pending;
static bool inhibited;
static uint32_t last_touch_sequence;
static display_idle_policy_t policy;
static uint32_t wake_count;

static uint8_t dim_brightness( void )
{
    uint8_t value = policy.brightness_percent / DISPLAY_IDLE_DIM_DIVISOR;
    return value < DISPLAY_IDLE_MIN_DIM_BRIGHTNESS ? DISPLAY_IDLE_MIN_DIM_BRIGHTNESS : value;
}

static bool policy_valid( const display_idle_policy_t *a_policy )
{
    if( NULL == a_policy || 0U == a_policy->brightness_percent ||
        a_policy->brightness_percent > 100U )
        return false;

    if( 0U != a_policy->dim_timeout_seconds && 0U != a_policy->off_timeout_seconds &&
        a_policy->dim_timeout_seconds >= a_policy->off_timeout_seconds )
        return false;

    return true;
}

static void load_policy( void )
{
    policy = ( display_idle_policy_t ){
        .brightness_percent = DISPLAY_IDLE_DEFAULT_BRIGHTNESS,
        .dim_timeout_seconds = DISPLAY_IDLE_DEFAULT_DIM_SECONDS,
        .off_timeout_seconds = DISPLAY_IDLE_DEFAULT_OFF_SECONDS,
    };

    display_idle_record_t record;
    size_t length = 0U;
    if( ESP_OK == system_store_read( DISPLAY_IDLE_STORE_KEY, &record, sizeof( record ), &length ) &&
        sizeof( record ) == length && DISPLAY_IDLE_POLICY_VERSION == record.version &&
        policy_valid( &record.policy ) )
        policy = record.policy;
}

static void consume_wake_activity( void )
{
    ++wake_count;
    input_consume_wake();
    gesture_discard_pending();
}

static bool user_activity_pending( void )
{
    if( input_activity_pending() )
        return true;

    touch_sample_t sample;
    if( !touch_sample_get( &sample ) )
        return false;

    if( sample.sequence != last_touch_sequence )
    {
        last_touch_sequence = sample.sequence;
        return true;
    }
    return sample.pressed;
}

static esp_err_t wake_display( bool a_user_activity )
{
    if( DISPLAY_IDLE_OFF == state )
    {
        esp_err_t result = display_exit_low_power();
        if( ESP_OK != result )
            return result;

        result = display_present();
        if( ESP_OK != result )
            return result;
    }

    display_set_brightness( policy.brightness_percent );
    state = DISPLAY_IDLE_ACTIVE;
    if( a_user_activity )
        last_activity_us = esp_timer_get_time();
    return ESP_OK;
}

esp_err_t display_idle_init( void )
{
    load_policy();
    state = DISPLAY_IDLE_ACTIVE;
    attention_restore_state = DISPLAY_IDLE_ACTIVE;
    attention_until_us = 0;
    attention_restore_pending = false;
    inhibited = false;
    last_touch_sequence = 0U;
    last_activity_us = esp_timer_get_time();
    display_set_brightness( policy.brightness_percent );
    return ESP_OK;
}

void display_idle_note_activity( void )
{
    if( DISPLAY_IDLE_ACTIVE != state )
    {
        if( ESP_OK != wake_display( true ) )
            ESP_LOGW( TAG, "display wake failed" );
    }
    else
        last_activity_us = esp_timer_get_time();
}

esp_err_t display_idle_request_wake( void )
{
    attention_restore_pending = false;
    attention_until_us = 0;
    last_activity_us = esp_timer_get_time();
    return wake_display( false );
}

esp_err_t display_idle_request_off( void )
{
    attention_restore_pending = false;
    attention_until_us = 0;
    if( DISPLAY_IDLE_OFF == state )
        return ESP_OK;

    display_set_brightness( 0U );
    const esp_err_t result = display_enter_low_power();

    /*
     * Screen-off is deliberately fail-dark. If the panel refuses a low-power
     * command, keep the backlight dark rather than restoring a static image
     * that can remain visible indefinitely.
     */
    state = DISPLAY_IDLE_OFF;
    return result;
}

esp_err_t display_idle_request_attention( uint32_t a_duration_ms )
{
    if( 0U == a_duration_ms )
        return ESP_ERR_INVALID_ARG;

    const int64_t now = esp_timer_get_time();
    const int64_t until = now + (int64_t)a_duration_ms * 1000LL;
    if( until > attention_until_us )
        attention_until_us = until;

    if( !attention_restore_pending )
    {
        attention_restore_state = state;
        attention_restore_pending = DISPLAY_IDLE_ACTIVE != state;
    }

    return DISPLAY_IDLE_ACTIVE == state ? ESP_OK : wake_display( false );
}

esp_err_t display_idle_set_policy( const display_idle_policy_t *a_policy )
{
    if( !policy_valid( a_policy ) )
        return ESP_ERR_INVALID_ARG;

    const display_idle_record_t record = {
        .version = DISPLAY_IDLE_POLICY_VERSION,
        .policy = *a_policy,
    };
    const esp_err_t result =
        system_store_write( DISPLAY_IDLE_STORE_KEY, &record, sizeof( record ) );
    if( ESP_OK != result )
        return result;

    policy = *a_policy;
    last_activity_us = esp_timer_get_time();
    return wake_display( false );
}

void display_idle_get_policy( display_idle_policy_t *a_policy )
{
    if( NULL != a_policy )
        *a_policy = policy;
}

esp_err_t display_idle_set_inhibited( bool a_inhibited )
{
    inhibited = a_inhibited;
    last_activity_us = esp_timer_get_time();
    if( inhibited && DISPLAY_IDLE_ACTIVE != state )
        return wake_display( false );
    return ESP_OK;
}

bool display_idle_inhibited( void )
{
    return inhibited;
}

void display_idle_poll( void )
{
    const int64_t now = esp_timer_get_time();

    if( user_activity_pending() )
    {
        if( DISPLAY_IDLE_ACTIVE != state )
        {
            consume_wake_activity();
            const esp_err_t result = wake_display( true );
            if( ESP_OK != result )
                ESP_LOGW( TAG, "display wake failed: %s", esp_err_to_name( result ) );
        }
        else
            last_activity_us = now;

        attention_restore_pending = false;
        attention_until_us = 0;
        return;
    }

    if( inhibited )
        return;

    if( attention_until_us > now )
        return;

    if( 0 != attention_until_us )
    {
        attention_until_us = 0;
        if( attention_restore_pending )
        {
            const display_idle_state_t restore = attention_restore_state;
            attention_restore_pending = false;
            if( DISPLAY_IDLE_OFF == restore )
            {
                (void)display_idle_request_off();
                return;
            }
            if( DISPLAY_IDLE_DIMMED == restore )
            {
                display_set_brightness( dim_brightness() );
                state = DISPLAY_IDLE_DIMMED;
                return;
            }
        }
    }

    const int64_t idle_us = now - last_activity_us;
    if( 0U != policy.off_timeout_seconds &&
        idle_us >= (int64_t)policy.off_timeout_seconds * 1000000LL )
    {
        if( DISPLAY_IDLE_OFF != state )
        {
            const esp_err_t result = display_idle_request_off();
            if( ESP_OK != result )
                ESP_LOGW( TAG, "display sleep failed: %s", esp_err_to_name( result ) );
        }
        return;
    }

    if( DISPLAY_IDLE_ACTIVE == state && 0U != policy.dim_timeout_seconds &&
        idle_us >= (int64_t)policy.dim_timeout_seconds * 1000000LL )
    {
        display_set_brightness( dim_brightness() );
        state = DISPLAY_IDLE_DIMMED;
    }
}

display_idle_state_t display_idle_state( void )
{
    return state;
}

uint32_t display_idle_wake_count( void )
{
    return wake_count;
}
