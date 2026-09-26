/**
    hotspotter_ui.h : Hotspotter tabbed touch UI
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "esp_err.h"

esp_err_t hotspotter_ui_init( void );
void hotspotter_ui_poll( void );
