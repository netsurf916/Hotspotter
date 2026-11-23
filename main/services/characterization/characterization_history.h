/**
    characterization_history.h : Hotspotter characterization history persistence
    Description: SD-backed durable BSSID history owned by the characterization domain.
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

#define CHARACTERIZATION_PUBLIC_IP_MAX_LENGTH 45U
#define CHARACTERIZATION_CLOUDFLARE_COLO_MAX_LENGTH 15U

typedef struct
{
    bool found;
    uint8_t status;
    int64_t validated_at;
    characterization_network_evidence_t evidence; /**< network-identity evidence, if any */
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
    char public_ip[ CHARACTERIZATION_PUBLIC_IP_MAX_LENGTH + 1U ];
    char cloudflare_colo[ CHARACTERIZATION_CLOUDFLARE_COLO_MAX_LENGTH + 1U ];
    bool location_valid;
    double centroid_latitude_deg; /**< Center of the location bounds below. */
    double centroid_longitude_deg;
    double min_latitude_deg; /**< Bounds of every location sample of this identity. */
    double max_latitude_deg;
    double min_longitude_deg;
    double max_longitude_deg;
    uint32_t location_samples;
    uint32_t identity_id;     /**< Persistent ID of this (network identity, BSSID) record. */
    uint32_t camera_evidence; /**< Gateway camera-hint evidence flags; 0 when none. */
    characterization_network_evidence_t evidence; /**< network-identity evidence, if any */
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
    bool gateway_mac_valid;   /**< gateway MAC read from the ARP cache during the check */
    uint8_t gateway_mac[ 6 ]; /**< grouping evidence only; not a network-epoch input */
    uint8_t channel;          /**< Primary channel of the check, 0 when unknown. */
    uint32_t camera_evidence; /**< Gateway camera-hint flags (gateway_probe.h), 0 when none. */
    bool ntp_valid;           /**< An observational NTP query answered during the check. */
    int64_t ntp_epoch;        /**< Server transmit time, Unix seconds. */
    bool ntp_delta_valid;     /**< Trusted local time existed, so the difference is scored. */
    int32_t ntp_delta_s;      /**< ntp_epoch minus trusted local time, seconds. */
} characterization_network_config_t;

/** Derive grouping evidence from a recorded network configuration. */
void characterization_history_network_evidence( const characterization_network_config_t *a_network,
                                                characterization_network_evidence_t *a_evidence );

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
 * With a valid location a "location" record for the same identity and point follows the
 * characterization (RFScoutWeb places hotspots only from location records). Queued, written
 * from characterization_history_poll(); also accepted while replaying. Returns
 * ESP_ERR_INVALID_STATE without a journal (no card) and ESP_ERR_NO_MEM when the bounded
 * in-memory queue is full; the caller keeps the result and retries.
 */
esp_err_t characterization_history_record( const uint8_t a_bssid[ 6 ],
                                           const char *a_ssid,
                                           wifi_auth_mode_t a_auth_mode,
                                           uint8_t a_status,
                                           int8_t a_rssi_dbm,
                                           const characterization_network_config_t *a_network,
                                           int64_t a_validated_at,
                                           bool a_location_valid,
                                           double a_latitude_deg,
                                           double a_longitude_deg );

/**
 * Offer a fresh GPS position at which an access point was just heard.
 *
 * For a previously characterized BSSID/SSID/security, a "location" record is appended when the
 * receiver moved at least HISTORY_LOCATION_MOVE_M (50 m) from that identity's previous logged
 * point (or it has none yet); otherwise nothing is written. Cheap: appends are queued and
 * written from characterization_history_poll(). Returns ESP_ERR_NOT_FOUND when no matching
 * characterized identity exists and ESP_ERR_INVALID_STATE until the journal is ready.
 */
esp_err_t characterization_history_observe( const uint8_t a_bssid[ 6 ],
                                            const char *a_ssid,
                                            wifi_auth_mode_t a_auth_mode,
                                            double a_latitude_deg,
                                            double a_longitude_deg );

/** True once the journal has been fully replayed (checks wait for it). */
bool characterization_history_ready( void );

/** Replay progress 0..100 while loading; 100 when ready or unavailable. */
uint8_t characterization_history_replay_percent( void );

/** Malformed lines skipped during the last replay. */
uint32_t characterization_history_bad_lines( void );

/** True while records wait in memory because the journal could not be written. */
bool characterization_history_write_pending( void );

/**
 * Rewrite the journal as one summary per (network identity, BSSID), keeping identity IDs,
 * success counts and location bounds. Runs in the background; records arriving meanwhile are
 * applied afterwards. Refused while a replay is incomplete or had malformed lines.
 */
esp_err_t characterization_history_compact( void );

/** Bytes of journal on the card (all segments). */
uint64_t characterization_history_bytes( void );

/**
 * List durable yellow/green BSSID history, ordered green-first then newest validation.
 *
 * The caller owns the destination array. This is a read-only semantic history query;
 * presentation code never receives filesystem handles or journal ownership. One entry per
 * (network identity, BSSID). load(), list() and detail() return ESP_ERR_INVALID_STATE until
 * the journal is ready (replay finished); callers retry later.
 */
esp_err_t characterization_history_list( characterization_history_entry_t *a_entries,
                                         size_t a_capacity,
                                         size_t *a_count );

/**
 * Load the current durable detail for one BSSID/configuration epoch: the most recently
 * validated identity of that BSSID with this SSID/security.
 */
esp_err_t characterization_history_detail( const uint8_t a_bssid[ 6 ],
                                           const char *a_ssid,
                                           wifi_auth_mode_t a_auth_mode,
                                           characterization_history_entry_t *a_entry,
                                           characterization_network_config_t *a_network );
