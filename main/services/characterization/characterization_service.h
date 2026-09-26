/**
    characterization_service.h : Hotspotter characterization service
    Description: Owns semantic AP state and characterization requests exposed to presentation code.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "esp_err.h"
#include "esp_wifi_types_generic.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HOTSPOTTER_CHARACTERIZATION_SSID_MAX_LENGTH 32U
#define HOTSPOTTER_CHARACTERIZATION_MAX_RESULTS 64U

typedef enum
{
    CHARACTERIZATION_STATUS_RED = 0,
    CHARACTERIZATION_STATUS_YELLOW,
    CHARACTERIZATION_STATUS_GREEN
} characterization_status_t;

typedef struct
{
    char ssid[ HOTSPOTTER_CHARACTERIZATION_SSID_MAX_LENGTH + 1U ];
    uint8_t bssid[ 6 ];
    int8_t rssi_dbm;
    uint8_t channel;
    wifi_auth_mode_t auth_mode;
    const char *security_label;
    characterization_status_t status;
    bool characterized;
    bool eligible;
    bool known;
    bool user_added;
    char profile_id[ 32 ];
    bool captive_portal;
    bool characterization_pending;
    uint8_t visible_bssid_count;
    uint32_t last_validated_age_seconds;
} characterization_ap_view_t;

/** @brief Initialize the characterization service and its observation state. */
esp_err_t characterization_service_init( void );

/** @brief Advance passive observation/model work owned by the service. */
void characterization_service_poll( void );

/**
 * @brief Number of currently visible logical network groups.
 *
 * Non-hidden APs are initially grouped when SSID and advertised security mode
 * match. Hidden SSIDs remain distinct.
 */
size_t characterization_service_access_point_count( void );

/**
 * @brief Borrow the preferred AP view for one visible logical network group.
 *
 * The preferred AP is the best characterized member, then strongest RSSI.
 * visible_bssid_count reports how many currently visible BSSIDs are grouped
 * beneath the returned row.
 *
 *
 * The pointer is service-owned and valid until the next characterization
 * service poll or explicit model mutation.
 */
const characterization_ap_view_t *characterization_service_access_point_at( size_t a_index );

/**
 * @brief Borrow the currently visible AP view matching one BSSID.
 *
 * The pointer is service-owned and valid until the next characterization
 * service poll or explicit model mutation.
 */
const characterization_ap_view_t *
characterization_service_access_point_find( const uint8_t a_bssid[ 6 ] );

/** @brief Re-resolve profile/credential metadata after profile storage changes. */
void characterization_service_profiles_changed( void );

/** @brief Request explicit characterization/recharacterization of one observed BSSID. */
esp_err_t characterization_service_request( const uint8_t a_bssid[ 6 ] );

/** @brief Return whether the service currently has characterization work in flight. */
bool characterization_service_busy( void );
