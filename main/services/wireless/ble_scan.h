/**
    ble_scan.h : Hotspotter passive BLE observation service
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/
#pragma once
#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>
#define HOTSPOTTER_BLE_NAME_MAX_LENGTH 32U
typedef struct
{
    uint8_t address[ 6 ];
    uint8_t address_type;
    int8_t rssi_dbm;
    char name[ HOTSPOTTER_BLE_NAME_MAX_LENGTH ];
    bool has_name;
    uint16_t company_id;
} hotspotter_ble_observation_t;
typedef void ( *hotspotter_ble_observation_fn )(
    const hotspotter_ble_observation_t *a_observation );
esp_err_t ble_scan_init( hotspotter_ble_observation_fn a_callback );
esp_err_t ble_scan_start( void );
esp_err_t ble_scan_stop( void );
bool ble_scan_is_running( void );
