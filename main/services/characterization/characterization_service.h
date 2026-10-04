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

typedef enum
{
    CHARACTERIZATION_STATUS_RED = 0,
    CHARACTERIZATION_STATUS_YELLOW,
    CHARACTERIZATION_STATUS_GREEN
} characterization_status_t;

typedef enum
{
    CHARACTERIZATION_ACTIVITY_NONE = 0,
    CHARACTERIZATION_ACTIVITY_SIGNAL_GATE,
    CHARACTERIZATION_ACTIVITY_QUEUED,
    CHARACTERIZATION_ACTIVITY_JOIN,
    CHARACTERIZATION_ACTIVITY_HTTPS,
    CHARACTERIZATION_ACTIVITY_PREEMPTED
} characterization_activity_t;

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
    char credential_id[ 32 ];
    bool captive_portal;
    bool characterization_queued;
    bool characterization_pending;
    characterization_activity_t characterization_activity;
    int8_t characterization_threshold_dbm;
    bool currently_observed;
    int64_t last_observed_us;
    bool last_observed_location_valid;
    double last_observed_latitude_deg;
    double last_observed_longitude_deg;
} characterization_ap_view_t;

/** @brief Initialize the characterization service and its observation state. */
esp_err_t characterization_service_init( void );

/** @brief Advance passive observation/model work owned by the service. */
void characterization_service_poll( void );

/** @brief Number of currently visible BSSID-specific AP views. */
size_t characterization_service_access_point_count( void );

/**
 * @brief Borrow one currently visible BSSID-specific AP view.
 *
 * Presentation grouping is intentionally outside the characterization service
 * so AP-specific evidence, history, scheduling, and connectivity selection
 * always operate on the complete per-BSSID dataset.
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

/** @brief Number of retained BSSID-specific AP views, including recently absent entries. */
size_t characterization_service_known_access_point_count( void );

/** @brief Borrow one retained BSSID-specific AP view, including recently absent entries. */
const characterization_ap_view_t *characterization_service_known_access_point_at( size_t a_index );

/** @brief Borrow any retained AP view matching one BSSID, even when not currently observed. */
const characterization_ap_view_t *
characterization_service_known_access_point_find( const uint8_t a_bssid[ 6 ] );

/**
 * @brief Counter that changes whenever the retained AP set, ordering, or characterization
 *        results change (new scan processed, request finished, profiles changed).
 * @details Presentation code can rebuild derived lists only when this value changes.
 */
uint32_t characterization_service_generation( void );

/** @brief Re-resolve profile/credential metadata after profile storage changes. */
void characterization_service_profiles_changed( void );

/** @brief Request explicit characterization/recharacterization of one observed BSSID. */
esp_err_t characterization_service_request( const uint8_t a_bssid[ 6 ] );

/** @brief Explicitly characterize one BSSID with a selected saved credential. */
esp_err_t characterization_service_request_credential( const uint8_t a_bssid[ 6 ],
                                                       const char *a_credential_id );

/**
 * @brief Explicitly try the SSID itself as a transient personal-network passphrase.
 *
 * The candidate is persisted only after association/DHCP succeeds.
 */
esp_err_t characterization_service_request_ssid_password( const uint8_t a_bssid[ 6 ] );

/** @brief Whether TRY SSID is meaningful for this currently observed AP. */
bool characterization_service_ssid_password_supported( const characterization_ap_view_t *a_view );

/** @brief Return whether the service currently has characterization work in flight. */
bool characterization_service_busy( void );
