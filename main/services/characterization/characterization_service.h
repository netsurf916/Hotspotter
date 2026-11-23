/**
    characterization_service.h : Hotspotter characterization service
    Description: Owns semantic AP state and characterization requests exposed to presentation code.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "characterization_grouping.h"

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
    CHARACTERIZATION_ACTIVITY_PREEMPTED,
    CHARACTERIZATION_ACTIVITY_TIME,            /**< Observational NTP query. */
    CHARACTERIZATION_ACTIVITY_CAMERA,          /**< Gateway camera hint. */
    CHARACTERIZATION_ACTIVITY_WAITING_HISTORY, /**< Checks wait for history to load. */
} characterization_activity_t;

/** Which saved password, if any, applies to an access point. */
typedef enum
{
    CREDENTIAL_NOT_NEEDED = 0, /**< Open or OWE. */
    CREDENTIAL_KNOWN,          /**< A profile has joined this exact access point. */
    CREDENTIAL_INFERRED,       /**< Exactly one same-SSID profile has evidence here. */
    CREDENTIAL_AMBIGUOUS,      /**< Several profiles have evidence: the user picks one. */
    CREDENTIAL_UNMATCHED,      /**< Same-SSID profiles exist, none with evidence here. */
    CREDENTIAL_NONE,           /**< No saved password for this SSID. */
    CREDENTIAL_UNSUPPORTED,    /**< 802.1X enterprise or another mode the station cannot join. */
} characterization_credential_t;

/** How the latest attempt on an access point ended. */
typedef enum
{
    ATTEMPT_NONE = 0,
    ATTEMPT_GREEN,
    ATTEMPT_YELLOW,
    ATTEMPT_JOIN_FAILED, /**< Association, authentication or DHCP failed. */
    ATTEMPT_TIMED_OUT,   /**< Association/DHCP did not finish in time. */
    ATTEMPT_ABORTED,     /**< Out of range, credentials removed, or the probe failed to start. */
} characterization_attempt_t;

typedef struct
{
    bool auto_check;           /**< Check eligible access points by themselves. */
    uint16_t match_distance_m; /**< GPS evidence radius for inferring a profile; 0 = off. */
} characterization_settings_t;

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
    bool characterization_queued;
    bool characterization_pending;
    characterization_activity_t characterization_activity;
    int8_t characterization_threshold_dbm;
    bool currently_observed;
    int64_t last_observed_us;
    bool last_observed_location_valid;
    double last_observed_latitude_deg;
    double last_observed_longitude_deg;
    /** Network-identity evidence from this BSSID's latest successful characterization. */
    characterization_network_evidence_t network_evidence;
    characterization_credential_t credential;
    uint8_t profile_candidates; /**< Compatible same-SSID profiles. */
    characterization_attempt_t last_attempt;
    int32_t last_attempt_reason; /**< Wi-Fi disconnect reason for a failed join, else 0. */
    int64_t last_attempt_us;
    uint32_t attempts;        /**< Attempts this power cycle. */
    uint32_t camera_evidence; /**< Gateway camera-hint flags of the latest check. */
} characterization_ap_view_t;

/** @brief Initialize the characterization service and its observation state. */
esp_err_t characterization_service_init( void );

/** @brief Current settings. */
void characterization_service_settings( characterization_settings_t *a_settings );

/** @brief Validate, persist and apply settings. */
esp_err_t characterization_service_set_settings( const characterization_settings_t *a_settings );

/**
 * @brief Check one access point now with a chosen profile (Join with profile).
 * @details Bypasses the signal gates, not eligibility of the profile's security.
 */
esp_err_t characterization_service_request_with_profile( const uint8_t a_bssid[ 6 ],
                                                         const char *a_profile_id );

/** @brief Short label of a credential state ("Known", "Pick password", ...). */
const char *characterization_credential_label( characterization_credential_t a_credential );

/** @brief Short description of an attempt outcome ("Join failed", ...). */
const char *characterization_attempt_label( characterization_attempt_t a_attempt );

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

/**
 * @brief Re-resolve profile/credential metadata after profile storage changes.
 *
 * APs that are no longer eligible (for example, a secured AP whose profile was removed)
 * leave the queue and lose any pending manual request; an attempt already in flight for
 * such an AP ends without a result on the next service poll.
 */
void characterization_service_profiles_changed( void );

/**
 * @brief Request explicit characterization/recharacterization of one observed BSSID.
 *
 * If that BSSID already has an active attempt, retain one manual rerun so updated
 * credentials or other explicit user intent are applied after the in-flight attempt ends.
 */
esp_err_t characterization_service_request( const uint8_t a_bssid[ 6 ] );

/** @brief Return whether the service currently has characterization work in flight. */
bool characterization_service_busy( void );
