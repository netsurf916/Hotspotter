#include "display_idle.h"

#include "display.h"
#include "esp_log.h"
#include "esp_timer.h"

#define DISPLAY_ACTIVE_BRIGHTNESS 100U
#define DISPLAY_DIM_BRIGHTNESS 30U
#define DISPLAY_DEFAULT_TIMEOUT_SECONDS 120U

static const char *TAG = "display_idle";
static display_idle_state_t state;
static int64_t last_activity_us;
static uint32_t timeout_seconds = DISPLAY_DEFAULT_TIMEOUT_SECONDS;
static bool inhibited;

esp_err_t display_idle_init( void )
{
    state = DISPLAY_IDLE_ACTIVE;
    last_activity_us = esp_timer_get_time();
    inhibited = false;
    display_set_brightness( DISPLAY_ACTIVE_BRIGHTNESS );
    return ESP_OK;
}

static esp_err_t wake_display( void )
{
    if( state == DISPLAY_IDLE_OFF )
    {
        esp_err_t result = display_exit_low_power();
        if( result != ESP_OK )
            return result;
        result = display_set_output_enabled( true );
        if( result != ESP_OK )
            return result;
        (void)display_present();
    }
    display_set_brightness( DISPLAY_ACTIVE_BRIGHTNESS );
    state = DISPLAY_IDLE_ACTIVE;
    last_activity_us = esp_timer_get_time();
    return ESP_OK;
}

void display_idle_note_activity( void )
{
    if( state != DISPLAY_IDLE_ACTIVE )
    {
        esp_err_t result = wake_display();
        if( result != ESP_OK )
            ESP_LOGW( TAG, "display wake failed: %s", esp_err_to_name( result ) );
    }
    else
        last_activity_us = esp_timer_get_time();
}

esp_err_t display_idle_request_wake( void )
{
    return wake_display();
}

esp_err_t display_idle_request_off( void )
{
    if( state == DISPLAY_IDLE_OFF )
        return ESP_OK;

    const display_idle_state_t previous_state = state;
    display_set_brightness( 0U );
    esp_err_t result = display_enter_low_power();
    if( result != ESP_OK )
    {
        esp_err_t rollback = display_exit_low_power();
        display_set_brightness( previous_state == DISPLAY_IDLE_DIMMED ? DISPLAY_DIM_BRIGHTNESS
                                                                      : DISPLAY_ACTIVE_BRIGHTNESS );
        if( rollback != ESP_OK )
            ESP_LOGW( TAG,
                      "display sleep rollback failed after %s: %s",
                      esp_err_to_name( result ),
                      esp_err_to_name( rollback ) );
        return result;
    }

    state = DISPLAY_IDLE_OFF;
    return ESP_OK;
}

void display_idle_set_timeout_seconds( uint32_t seconds )
{
    timeout_seconds = seconds;
    last_activity_us = esp_timer_get_time();
    if( state != DISPLAY_IDLE_ACTIVE )
        (void)wake_display();
}

esp_err_t display_idle_set_inhibited( bool value )
{
    inhibited = value;
    last_activity_us = esp_timer_get_time();
    if( inhibited && state != DISPLAY_IDLE_ACTIVE )
        return wake_display();
    return ESP_OK;
}

bool display_idle_inhibited( void )
{
    return inhibited;
}

void display_idle_poll( void )
{
    if( inhibited || state == DISPLAY_IDLE_OFF || timeout_seconds == 0U )
        return;

    int64_t idle_us = esp_timer_get_time() - last_activity_us;
    int64_t off_timeout_us = (int64_t)timeout_seconds * 1000000LL;
    int64_t dim_timeout_us = off_timeout_us / 2LL;

    if( idle_us >= off_timeout_us )
    {
        esp_err_t result = display_idle_request_off();
        if( result != ESP_OK )
            ESP_LOGW( TAG, "display sleep failed: %s", esp_err_to_name( result ) );
        return;
    }
    if( idle_us >= dim_timeout_us && state == DISPLAY_IDLE_ACTIVE )
    {
        display_set_brightness( DISPLAY_DIM_BRIGHTNESS );
        state = DISPLAY_IDLE_DIMMED;
    }
}

display_idle_state_t display_idle_state( void )
{
    return state;
}
