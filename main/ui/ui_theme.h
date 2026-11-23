/**
    ui_theme.h : Hotspotter LVGL theme and widget kit
    Description: Palette, fonts and small composite widgets (cards, pills, buttons, rows,
                 steppers, switches, signal bars) shared by every view so the interface reads as
                 one system on the 320x240 T-Deck display.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "lvgl.h"

#include <stdbool.h>
#include <stdint.h>

/* Palette. Status colors carry characterization meaning and are never decorative. */
#define UI_COLOR_BG lv_color_hex( 0x0A0F14 )
#define UI_COLOR_SURFACE lv_color_hex( 0x141C25 )
#define UI_COLOR_SURFACE_HI lv_color_hex( 0x1E2934 )
#define UI_COLOR_BORDER lv_color_hex( 0x2A3744 )
#define UI_COLOR_TEXT lv_color_hex( 0xE8EEF3 )
#define UI_COLOR_MUTED lv_color_hex( 0x8B99A8 )
#define UI_COLOR_DIM lv_color_hex( 0x56636F )
#define UI_COLOR_GREEN lv_color_hex( 0x45E06A )
#define UI_COLOR_YELLOW lv_color_hex( 0xFFC53D )
#define UI_COLOR_RED lv_color_hex( 0xFF5A5F )
#define UI_COLOR_BLUE lv_color_hex( 0x4FA8FF )
#define UI_COLOR_PURPLE lv_color_hex( 0xB58CFF )
#define UI_COLOR_ORANGE lv_color_hex( 0xFF8A3D )

#define UI_FONT_SMALL ( &lv_font_montserrat_12 )
#define UI_FONT_BODY ( &lv_font_montserrat_14 )
#define UI_FONT_TITLE ( &lv_font_montserrat_16 )
#define UI_FONT_LARGE ( &lv_font_montserrat_20 )
#define UI_FONT_HERO ( &lv_font_montserrat_28 )

#define UI_SCREEN_WIDTH 320
#define UI_SCREEN_HEIGHT 240
#define UI_STATUS_HEIGHT 22
#define UI_DOCK_HEIGHT 40
#define UI_CONTENT_HEIGHT ( UI_SCREEN_HEIGHT - UI_STATUS_HEIGHT - UI_DOCK_HEIGHT )
#define UI_PAGE_HEIGHT ( UI_SCREEN_HEIGHT - UI_STATUS_HEIGHT )
#define UI_PAGE_HEADER_HEIGHT 34

/** Objects that consume trackball left/right themselves (steppers, sliders). */
#define UI_FLAG_TAKES_LEFT_RIGHT LV_OBJ_FLAG_USER_1

typedef enum
{
    UI_BUTTON_PRIMARY = 0,
    UI_BUTTON_SECONDARY,
    UI_BUTTON_DANGER,
    UI_BUTTON_GHOST,
} ui_button_kind_t;

/** Called when a stepper changes; a_direction is -1 or +1. */
typedef void ( *ui_stepper_cb_t )( lv_obj_t *a_stepper, int a_direction, void *a_context );

/** @brief Create the shared styles; call once after lv_init(). */
void ui_theme_init( void );

/** @brief Apply the screen background to a fresh screen object. */
void ui_theme_screen( lv_obj_t *a_screen );

/** @brief A transparent full-size container with no padding or scrolling. */
lv_obj_t *ui_container( lv_obj_t *a_parent );

/** @brief A vertically scrolling flex column with padding, for list and settings content. */
lv_obj_t *ui_scroll_column( lv_obj_t *a_parent );

/** @brief Rounded surface card laid out as a column. */
lv_obj_t *ui_card( lv_obj_t *a_parent );

/** @brief A label with font and color; a_text may be NULL. */
lv_obj_t *
ui_label( lv_obj_t *a_parent, const lv_font_t *a_font, lv_color_t a_color, const char *a_text );

/** @brief Keep a label on one line, ending in "..." when too long (set its width separately). */
void ui_label_one_line( lv_obj_t *a_label );

/** @brief Small uppercase section heading. */
lv_obj_t *ui_section( lv_obj_t *a_parent, const char *a_title );

/** @brief Rounded tinted badge; returns the label inside. */
lv_obj_t *ui_pill( lv_obj_t *a_parent, const char *a_text, lv_color_t a_color );

/** @brief Recolor a pill created by ui_pill() (pass the returned label). */
void ui_pill_set( lv_obj_t *a_pill_label, const char *a_text, lv_color_t a_color );

/** @brief A focusable button with optional symbol; a_callback receives LV_EVENT_CLICKED. */
lv_obj_t *ui_button( lv_obj_t *a_parent,
                     const char *a_symbol,
                     const char *a_text,
                     ui_button_kind_t a_kind,
                     lv_event_cb_t a_callback,
                     void *a_context );

/** @brief Replace a ui_button() label text (symbol kept). */
void ui_button_set_text( lv_obj_t *a_button, const char *a_symbol, const char *a_text );

/** @brief Enable or disable a widget, dimming it when disabled. */
void ui_set_enabled( lv_obj_t *a_object, bool a_enabled );

/**
 * @brief A key/value row: muted key on the left, value label on the right.
 * @return The value label.
 */
lv_obj_t *ui_kv_row( lv_obj_t *a_parent, const char *a_key );

/** @brief A row with title, value and -/+ controls; trackball left/right also step it. */
lv_obj_t *
ui_stepper( lv_obj_t *a_parent, const char *a_title, ui_stepper_cb_t a_callback, void *a_context );

/** @brief Set the value text of a stepper created by ui_stepper(). */
void ui_stepper_set_value( lv_obj_t *a_stepper, const char *a_value );

/**
 * @brief A row with title, optional subtitle and a switch.
 * @return The lv_switch; LV_EVENT_VALUE_CHANGED fires on toggle.
 */
lv_obj_t *ui_switch_row( lv_obj_t *a_parent,
                         const char *a_title,
                         const char *a_subtitle,
                         lv_event_cb_t a_callback,
                         void *a_context );

/** @brief Set a switch without emitting events. */
void ui_switch_set( lv_obj_t *a_switch, bool a_on );

/** @brief Four-bar signal strength indicator. */
lv_obj_t *ui_signal_bars( lv_obj_t *a_parent );

/** @brief Show an RSSI on ui_signal_bars(); a_live false draws the bars hollow. */
void ui_signal_bars_set( lv_obj_t *a_bars, int a_rssi_dbm, bool a_live, lv_color_t a_color );

/** @brief Small filled status dot. */
lv_obj_t *ui_dot( lv_obj_t *a_parent, int a_size, lv_color_t a_color );

/** @brief Format a byte count as "512 B", "3.2 KB", "41 MB", "7.4 GB". */
void ui_format_bytes( uint64_t a_bytes, char *a_buffer, size_t a_capacity );

/** @brief Format an age in seconds as "now", "42s", "5m", "3h", "2d". */
void ui_format_age( int64_t a_seconds, char *a_buffer, size_t a_capacity );

/** @brief Set label text only when it differs, avoiding needless redraws. */
void ui_label_set( lv_obj_t *a_label, const char *a_text );

/** @brief printf into a label only when the result differs. */
void ui_label_setf( lv_obj_t *a_label, const char *a_format, ... )
    __attribute__( ( format( printf, 2, 3 ) ) );

/** @brief Set a label's text color only when it differs. */
void ui_label_color( lv_obj_t *a_label, lv_color_t a_color );
