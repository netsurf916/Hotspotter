#pragma once

#include "esp_err.h"

#include <stdbool.h>
#include <stdint.h>

typedef enum
{
    DISPLAY_IDLE_ACTIVE = 0,
    DISPLAY_IDLE_DIMMED,
    DISPLAY_IDLE_OFF,
} display_idle_state_t;

typedef struct
{
    uint8_t brightness_percent;
    uint16_t dim_timeout_seconds;
    uint16_t off_timeout_seconds;
} display_idle_policy_t;

esp_err_t display_idle_init( void );
void display_idle_poll( void );
void display_idle_note_activity( void );
esp_err_t display_idle_request_wake( void );
esp_err_t display_idle_request_off( void );
esp_err_t display_idle_request_attention( uint32_t a_duration_ms );
esp_err_t display_idle_set_policy( const display_idle_policy_t *a_policy );
void display_idle_get_policy( display_idle_policy_t *a_policy );
esp_err_t display_idle_set_inhibited( bool a_inhibited );
bool display_idle_inhibited( void );
display_idle_state_t display_idle_state( void );

/**
 * @brief Count of wakes caused by user activity.
 * @details A touch that wakes the screen must not also act on the UI; the UI compares this
 *          count across polls and ignores a press that began across a wake.
 */
uint32_t display_idle_wake_count( void );
