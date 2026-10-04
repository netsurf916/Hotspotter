/**
    characterization_history.h : Hotspotter characterization history persistence
    Description: SD-backed durable BSSID history owned by the characterization domain.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "esp_err.h"
#include "esp_wifi_types_generic.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CHARACTERIZATION_PUBLIC_IP_MAX_LENGTH 45U
#define CHARACTERIZATION_CLOUDFLARE_COLO_MAX_LENGTH 15U
#define CHARACTERIZATION_CREDENTIAL_ID_MAX_LENGTH 31U

typedef struct
{
    bool found;
    uint8_t status;
    int64_t validated_at;
    char credential_id[ CHARACTERIZATION_CREDENTIAL_ID_MAX_LENGTH + 1U ];
} characterization_history_snapshot_t;

typedef struct
{
    char ssid[ 33 ];
    uint8_t bssid[ 6 ];
    wifi_auth_mode_t auth_mode;
    uint8_t status;
    int64_t validated_at;
    int64_t last_seen;
    uint32_t success_count;
    int8_t rssi_last;
    char credential_id[ CHARACTERIZATION_CREDENTIAL_ID_MAX_LENGTH + 1U ];
    char public_ip[ CHARACTERIZATION_PUBLIC_IP_MAX_LENGTH + 1U ];
    char cloudflare_colo[ CHARACTERIZATION_CLOUDFLARE_COLO_MAX_LENGTH + 1U ];
    bool location_valid;
    double centroid_latitude_deg;
    double centroid_longitude_deg;
} characterization_history_entry_t;

typedef struct
{
    uint32_t client_ip;
    uint32_t netmask;
    uint32_t gateway;
    uint32_t dns_main;
    uint32_t dns_backup;
    uint32_t dns_fallback;
    char public_ip[ CHARACTERIZATION_PUBLIC_IP_MAX_LENGTH + 1U ];
    char cloudflare_colo[ CHARACTERIZATION_CLOUDFLARE_COLO_MAX_LENGTH + 1U ];
} characterization_network_config_t;

/** Initialize the SD-backed JSONL history journal; absence of media is non-fatal. */
esp_err_t characterization_history_init( void );

/** Retry deferred journal initialization after later SD insertion. */
void characterization_history_poll( void );

bool characterization_history_is_available( void );

/**
 * Load the active configuration epoch for one BSSID when SSID/security still match.
 *
 * A configuration mismatch intentionally returns ESP_ERR_NOT_FOUND rather than
 * applying stale usability evidence to materially changed network configuration.
 */
esp_err_t characterization_history_load( const uint8_t a_bssid[ 6 ],
                                         const char *a_ssid,
                                         wifi_auth_mode_t a_auth_mode,
                                         characterization_history_snapshot_t *a_snapshot );

/**
 * Persist one completed meaningful characterization.
 *
 * Only green/yellow results are supplied by the characterization service.
 * Material identity changes close the prior configuration epoch and create a new one.
 */
esp_err_t characterization_history_record( const uint8_t a_bssid[ 6 ],
                                           const char *a_ssid,
                                           wifi_auth_mode_t a_auth_mode,
                                           uint8_t a_status,
                                           int8_t a_rssi_dbm,
                                           const characterization_network_config_t *a_network,
                                           const char *a_credential_id,
                                           int64_t a_validated_at,
                                           bool a_location_valid,
                                           double a_latitude_deg,
                                           double a_longitude_deg );

/**
 * Backfill one GPS location sample for an already characterized BSSID that has no location yet.
 *
 * Characterization captures GPS only at validation time. When no fix existed then, a later
 * observation with a valid fix supplies the location so distance/centroid data is not lost.
 * Returns ESP_OK when a sample was appended or the row already has a location, and
 * ESP_ERR_NOT_FOUND when no matching characterized row exists (yet).
 */
esp_err_t characterization_history_backfill_location( const uint8_t a_bssid[ 6 ],
                                                      const char *a_ssid,
                                                      wifi_auth_mode_t a_auth_mode,
                                                      double a_latitude_deg,
                                                      double a_longitude_deg );

/**
 * List durable yellow/green BSSID history, ordered green-first then newest validation.
 *
 * The caller owns the destination array. This is a read-only semantic history query;
 * presentation code never receives filesystem handles or journal ownership.
 */
esp_err_t characterization_history_list( characterization_history_entry_t *a_entries,
                                         size_t a_capacity,
                                         size_t *a_count );

/** Load the current durable detail for one BSSID/configuration epoch. */
esp_err_t characterization_history_detail( const uint8_t a_bssid[ 6 ],
                                           const char *a_ssid,
                                           wifi_auth_mode_t a_auth_mode,
                                           characterization_history_entry_t *a_entry,
                                           characterization_network_config_t *a_network );
