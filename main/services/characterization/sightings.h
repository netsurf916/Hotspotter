/**
    sightings.h : Journal of eligible access-point sightings
    Description: Records where eligible access points (open, or with a saved password) were
                 heard, whether or not they were characterized, for RFScoutWeb's Hotspots map.
                 One sample per BSSID, then another only after the device moved 50 m. Lines go
                 to 256 KiB segments /sdcard/sightings/sightings-NNNNNNNN.jsonl, 32 kept.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "esp_err.h"
#include "esp_wifi_types_generic.h"

#include <stdbool.h>
#include <stdint.h>

#define SIGHTINGS_DIRECTORY "/sdcard/sightings"

esp_err_t sightings_init( void );

/** @brief Offer one observation; cheap, never touches storage. */
void sightings_observe( const uint8_t a_bssid[ 6 ],
                        const char *a_ssid,
                        wifi_auth_mode_t a_auth_mode,
                        int8_t a_rssi_dbm,
                        uint8_t a_channel );

/** @brief Flush pending sightings to the SD card about once a second. */
void sightings_poll( void );
