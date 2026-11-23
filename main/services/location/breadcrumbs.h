/**
    breadcrumbs.h : GPS breadcrumb track on the SD card
    Description: Writes where the device was, one JSON line per sample, in one file per UTC day
                 (/sdcard/breadcrumbs/breadcrumbs-YYYY-MM-DD.jsonl). The sampling interval
                 shrinks with speed: once a minute when still, every second at driving speed.
                 RFScoutWeb draws these tracks and uses them to fill capture positions.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "esp_err.h"

#include <stdint.h>

#define BREADCRUMBS_DIRECTORY "/sdcard/breadcrumbs"

/** @brief Prepare the breadcrumb writer. */
esp_err_t breadcrumbs_init( void );

/** @brief Sample the GPS and append a breadcrumb when due; call from the main loop. */
void breadcrumbs_poll( void );

/** @brief Breadcrumbs written since boot. */
uint32_t breadcrumbs_written( void );
