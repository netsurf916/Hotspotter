/**
    hotspotter_ui.h : Hotspotter tabbed touch UI
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/
#pragma once
#include "services/wireless/wifi_service.h"
#include "esp_err.h"
#include <stdbool.h>

typedef enum
{
    HOTSPOTTER_UI_ACTION_NONE = 0,
    HOTSPOTTER_UI_ACTION_RECHARACTERIZE
} hotspotter_ui_action_type_t;

typedef struct
{
    hotspotter_ui_action_type_t type;
    hotspotter_wifi_ap_t ap;
} hotspotter_ui_action_t;

esp_err_t hotspotter_ui_init( void );
void hotspotter_ui_poll( void );
bool hotspotter_ui_take_action( hotspotter_ui_action_t *a_action );
