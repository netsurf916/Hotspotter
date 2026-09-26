/**
    platform.h : Hotspotter T-Deck platform bring-up
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/
#pragma once
#include "esp_err.h"
esp_err_t platform_init( void );
void platform_poll( void );
