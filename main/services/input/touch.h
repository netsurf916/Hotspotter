#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct
{
    bool pressed;
    uint16_t raw_x;
    uint16_t raw_y;
    uint16_t x;
    uint16_t y;
    uint8_t point_count;
    uint32_t sequence;
} touch_sample_t;

esp_err_t touch_init( void );
esp_err_t touch_calibrate_if_needed( void );
esp_err_t touch_recalibrate( void );
bool touch_calibration_valid( void );
bool touch_poll( void );
bool touch_available( void );
bool touch_sample_get( touch_sample_t *sample );
