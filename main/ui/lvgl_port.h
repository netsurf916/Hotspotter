/**
    lvgl_port.h : LVGL integration for the T-Deck display, touch panel, trackball and keyboard
    Description: Owns the LVGL display, its partial draw buffer, the pointer and keypad input
                 devices, the PSRAM-backed LVGL allocator and the tick source. Higher layers
                 translate semantic input into keypad keys through lvgl_port_send_key().
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "esp_err.h"
#include "lvgl.h"

#include <stdbool.h>
#include <stdint.h>

/** @brief Initialize LVGL and register the display and input devices. */
esp_err_t lvgl_port_init( void );

/** @brief Run LVGL timers and rendering; call from the main task loop. */
void lvgl_port_poll( void );

/** @brief The keypad input device (trackball, keyboard and injected keys). */
lv_indev_t *lvgl_port_keypad( void );

/** @brief The pointer input device (touch panel and injected taps). */
lv_indev_t *lvgl_port_pointer( void );

/**
 * @brief Queue one LVGL key (LV_KEY_* or a character) as a press and release.
 * @return false when the queue is full.
 */
bool lvgl_port_send_key( uint32_t a_key );

/**
 * @brief Inject a touch gesture, as if a finger pressed at the start point, moved to the end
 *        point over a_duration_ms and lifted. A tap has equal start and end points.
 * @return false while an earlier injected gesture is still running.
 */
bool lvgl_port_inject_touch( int a_x0, int a_y0, int a_x1, int a_y1, uint32_t a_duration_ms );

/** @brief Ask for a full-screen redraw on the next poll. */
void lvgl_port_invalidate( void );
