/**
    connectivity_probe.h : Hotspotter outbound connectivity probe
    Description: Asynchronously verifies normal HTTPS reachability using a product-owned endpoint.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "esp_err.h"

#include <stdbool.h>

typedef enum
{
    CONNECTIVITY_PROBE_IDLE = 0,
    CONNECTIVITY_PROBE_RUNNING,
    CONNECTIVITY_PROBE_SUCCEEDED,
    CONNECTIVITY_PROBE_FAILED
} connectivity_probe_state_t;

typedef struct
{
    connectivity_probe_state_t state;
    esp_err_t error;
    int http_status;
} connectivity_probe_status_t;

esp_err_t connectivity_probe_start( uint32_t a_timeout_ms );
esp_err_t connectivity_probe_reset( void );
void connectivity_probe_status( connectivity_probe_status_t *a_status );
bool connectivity_probe_active( void );
