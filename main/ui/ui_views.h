/**
    ui_views.h : Hotspotter views and shared detail pages
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "ui_shell.h"

#include "esp_wifi_types_generic.h"

#include <stdbool.h>
#include <stdint.h>

extern const ui_view_t ui_view_nearby;
extern const ui_view_t ui_view_hotspots;
extern const ui_view_t ui_view_capture;
extern const ui_view_t ui_view_lora;
extern const ui_view_t ui_view_sync;
extern const ui_view_t ui_view_system;

/**
 * @brief Open the access-point detail page.
 * @param a_historical True to show the durable history record only (Hotspots view).
 */
void ui_open_bssid_page( const uint8_t a_bssid[ 6 ],
                         const char *a_ssid,
                         wifi_auth_mode_t a_auth_mode,
                         bool a_historical );

/** @brief Open the network page for a live network identified by one of its BSSIDs. */
void ui_open_network_page( const uint8_t a_bssid[ 6 ],
                           const char *a_ssid,
                           wifi_auth_mode_t a_auth_mode );

/**
 * @brief Open a one-line text editor page.
 * @param a_done Called with the edited text when the user saves; may push or pop pages.
 */
void ui_open_text_page( const char *a_title,
                        const char *a_hint,
                        const char *a_initial,
                        bool a_password,
                        size_t a_max_length,
                        void ( *a_done )( const char *a_text, void *a_context ),
                        void *a_context );
