/**
    capture_service.h : Background Wi-Fi packet capture to PCAPNG
    Description: Records every 802.11 frame the radio delivers while Hotspotter scans, as
                 Wardriving-compatible PCAPNG segments on the SD card (Radiotap headers and a
                 Kismet-style GPS option per packet). Capture pauses by itself while the
                 station is associating or connected for a characterization or upload, and
                 resumes into the same segment afterwards.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "esp_err.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CAPTURE_DIRECTORY "/sdcard/captures"
#define CAPTURE_CHANNEL_COUNT 14U
#define CAPTURE_RATE_HISTORY 60U

typedef enum
{
    CAPTURE_STATE_OFF = 0, /**< Turned off in settings. */
    CAPTURE_STATE_WAITING, /**< On, but no SD card or no valid clock yet. */
    CAPTURE_STATE_RECORDING,
    CAPTURE_STATE_PAUSED, /**< Radio busy with a connection, or paused at Home. */
    CAPTURE_STATE_ERROR,  /**< Storage failure; retried after a back-off. */
} capture_state_t;

typedef struct
{
    bool enabled;
    uint8_t segment_mib;   /**< Segment size cap: 4..128 MiB. */
    uint16_t max_segments; /**< Retained segments: 4..256. */
    bool gps_tagging;      /**< Attach the GPS option when a fresh fix exists. */
    bool pause_at_home;    /**< Do not record while a Home network is present. */
} capture_settings_t;

typedef struct
{
    capture_state_t state;
    esp_err_t error;
    const char *reason;   /**< Short reason for WAITING/PAUSED/ERROR, or "". */
    uint64_t frames_seen; /**< Delivered by the radio while recording. */
    uint64_t frames_saved;
    uint64_t frames_dropped; /**< Queue full, too large, or write failure. */
    uint32_t management;
    uint32_t data;
    uint32_t control;
    uint32_t rate_per_second; /**< Frames seen in the last whole second. */
    uint32_t segment_number;  /**< Number in the current drive-NNNNNNNN.pcapng, 0 if none. */
    uint64_t segment_bytes;
    uint32_t segment_count; /**< Segments on the card, including the open one. */
    uint64_t total_bytes;   /**< Bytes of all segments on the card. */
    uint8_t channel;        /**< Channel of the latest frame. */
} capture_status_t;

/** @brief Load settings and start the writer; recording starts once SD and clock allow. */
esp_err_t capture_service_init( void );

/** @brief Drive state changes, rotation and pause/resume; call from the main loop. */
void capture_service_poll( void );

/** @brief Snapshot of the capture state and counters. */
void capture_service_status( capture_status_t *a_status );

/** @brief Current settings. */
void capture_service_settings( capture_settings_t *a_settings );

/** @brief Validate, persist and apply settings. Size limits apply from the next segment. */
esp_err_t capture_service_set_settings( const capture_settings_t *a_settings );

/** @brief Per-second frame counts, oldest first; a_out receives CAPTURE_RATE_HISTORY values. */
void capture_service_rate_history( uint16_t a_out[ CAPTURE_RATE_HISTORY ] );

/** @brief Rolling frame counts per channel 1..14 over the rate-history window. */
void capture_service_channel_activity( uint32_t a_out[ CAPTURE_CHANNEL_COUNT ] );

/**
 * @brief Close the open segment so it can be uploaded; recording continues in a new one.
 * @return ESP_OK, or ESP_ERR_INVALID_STATE when no segment is open.
 */
esp_err_t capture_service_rotate( void );

/** @brief True when a_name (file name only) is the segment being written. */
bool capture_service_is_open_segment( const char *a_name );

/**
 * @brief Remove every capture segment from the card, including the open one.
 * @details Recording continues in a fresh segment.
 */
esp_err_t capture_service_clear( void );

/** @brief Frame hook installed into the Wi-Fi service; runs on the Wi-Fi driver task. */
void capture_service_frame( const void *a_packet, int a_type );
