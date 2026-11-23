#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DISPLAY_WIDTH 320U
#define DISPLAY_HEIGHT 240U

esp_err_t display_init( void );
void display_set_brightness( uint8_t percent );
esp_err_t display_set_output_enabled( bool enabled );
bool display_output_enabled( void );
esp_err_t display_enter_low_power( void );
esp_err_t display_exit_low_power( void );
uint16_t *display_framebuffer( void );
size_t display_framebuffer_pixels( void );
void display_clear( uint16_t rgb565 );
void display_fill_rect( int x, int y, int width, int height, uint16_t rgb565 );
esp_err_t display_write_rect(
    int x, int y, int width, int height, const uint16_t *pixels, size_t pixel_count );
esp_err_t display_present( void );
/**
 * @brief Send one framebuffer rectangle to the panel.
 * @details Applies the current burn-in shift; falls back to a full present when the shift
 *          has moved since the last full frame.
 */
esp_err_t display_present_area( int a_x, int a_y, int a_width, int a_height );
void display_poll( void );
