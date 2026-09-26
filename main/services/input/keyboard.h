#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

esp_err_t keyboard_init( void );
void keyboard_poll( void );
bool keyboard_available( void );
bool keyboard_get( uint8_t *key );
esp_err_t keyboard_set_backlight( uint8_t brightness );
esp_err_t keyboard_set_default_backlight( uint8_t brightness );
