/**
    ui_shell.h : Hotspotter application shell
    Description: Status bar, bottom app dock, page stack with focus groups, toasts, and the
                 routing of trackball/keyboard input into LVGL. Views plug in through
                 ui_view_t; detail pages are pushed over the dock and popped with Back.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "esp_err.h"
#include "lvgl.h"

#include <stdbool.h>
#include <stddef.h>

typedef enum
{
    UI_VIEW_NEARBY = 0,
    UI_VIEW_HOTSPOTS,
    UI_VIEW_CAPTURE,
    UI_VIEW_LORA,
    UI_VIEW_SYNC,
    UI_VIEW_SYSTEM,
    UI_VIEW_COUNT
} ui_view_id_t;

typedef struct
{
    const char *name;
    const char *symbol;
    /** Build the view's widgets into a_parent (content area between status bar and dock). */
    void ( *create )( lv_obj_t *a_parent );
    /** Update live values; called about four times per second while the view is visible. */
    void ( *refresh )( void );
    /** Optional: a printable key typed while no text field has focus; true when consumed. */
    bool ( *typed )( uint32_t a_character );
} ui_view_t;

/** A page refresh callback; a_context is the value given to ui_page_push(). */
typedef void ( *ui_page_refresh_t )( void *a_context );

/** @brief Build the shell and every view. Requires lvgl_port_init(). */
esp_err_t ui_shell_init( void );

/** @brief Pump input and refresh visible content; call from the main loop before LVGL. */
void ui_shell_poll( void );

/** @brief Show a view, closing any open pages. */
void ui_shell_show( ui_view_id_t a_view );

/** @brief The visible view. */
ui_view_id_t ui_shell_current( void );

/** @brief Name of a view, or NULL when out of range. */
const char *ui_shell_view_name( ui_view_id_t a_view );

/**
 * @brief Push a detail page over the content and dock.
 * @param a_title Header title (copied).
 * @param a_refresh Optional periodic refresh while the page is on top.
 * @param a_context Passed to a_refresh; not owned.
 * @return The page body: a padded, vertically scrolling column. New focusable widgets created
 *         while building the page join the page's focus group.
 */
lv_obj_t *ui_page_push( const char *a_title, ui_page_refresh_t a_refresh, void *a_context );

/** @brief Add a compact button to the right side of the top page's header. */
lv_obj_t *ui_page_action( const char *a_symbol, lv_event_cb_t a_callback, void *a_context );

/** @brief Call a_closed (with the page's context) when the top page closes. */
void ui_page_on_close( ui_page_refresh_t a_closed );

/** @brief Replace the top page's title. */
void ui_page_set_title( const char *a_title );

/** @brief Close the top page. Safe to call from that page's own event callbacks. */
void ui_page_pop( void );

/** @brief Number of open pages. */
size_t ui_page_depth( void );

/** @brief Title of the top page, or the view name when no page is open. */
const char *ui_page_title( void );

/** @brief Add a plain object to the focus group being built (rows, list items). */
void ui_focusable( lv_obj_t *a_object );

/** @brief Show a transient message above the dock. */
void ui_toast( const char *a_text, lv_color_t a_color );

/** @brief Ask every view to rebuild data on its next refresh (e.g. after storage changes). */
void ui_shell_request_refresh( void );
