#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

typedef enum
{
    GESTURE_NONE = 0,
    GESTURE_TAP,
    GESTURE_LONG_PRESS,
    GESTURE_SWIPE_LEFT,
    GESTURE_SWIPE_RIGHT,
    GESTURE_SWIPE_UP,
    GESTURE_SWIPE_DOWN,
} gesture_type_t;

typedef struct
{
    gesture_type_t type;
    uint16_t start_x;
    uint16_t start_y;
    uint16_t end_x;
    uint16_t end_y;
    uint32_t duration_ms;
} gesture_t;

esp_err_t gesture_init( void );
void gesture_poll( void );
bool gesture_get( gesture_t *gesture );
void gesture_reset( void );
void gesture_discard_pending( void );
