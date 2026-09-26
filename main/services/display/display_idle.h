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

esp_err_t display_idle_init( void );
void display_idle_poll( void );
void display_idle_note_activity( void );
esp_err_t display_idle_request_wake( void );
esp_err_t display_idle_request_off( void );
void display_idle_set_timeout_seconds( uint32_t timeout_seconds );
esp_err_t display_idle_set_inhibited( bool inhibited );
bool display_idle_inhibited( void );
display_idle_state_t display_idle_state( void );
