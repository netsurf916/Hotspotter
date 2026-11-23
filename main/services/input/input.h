#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

#define INPUT_LOCK_HOLD_US 2000000LL

typedef enum
{
    INPUT_NONE = 0,
    INPUT_UP,
    INPUT_DOWN,
    INPUT_LEFT,
    INPUT_RIGHT,
    INPUT_SELECT,
    INPUT_LONG_SELECT,
    INPUT_BACK,
    INPUT_CHARACTER,
} input_type_t;

typedef struct
{
    input_type_t type;
    int32_t value;
} input_event_t;

esp_err_t input_init( void );
void input_poll( void );
bool input_get( input_event_t *event );
bool input_activity_pending( void );
void input_consume_wake( void );
void input_set_trackball_enabled( bool enabled );
bool input_trackball_enabled( void );
void input_primary_select_suspend( void );
void input_primary_select_resume( void );
bool input_primary_select_available( void );
/**
 * @brief Inject an input event as if it came from the trackball or keyboard (serial control).
 * @details Counts as user activity (wakes the display) and is dropped while input is locked.
 */
bool input_inject( input_type_t a_type, int32_t a_value );

bool input_locked( void );
void input_set_locked( bool a_locked );
