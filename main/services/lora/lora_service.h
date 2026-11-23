/**
    lora_service.h : Passive 915 MHz LoRa scanner
    Description: Listens with the T-Deck's SX1262 in the background, never transmitting. By
                 default it sits on the Meshtastic LongFast channel (906.875 MHz); other plans
                 listen to another Meshtastic preset, sweep the LoRaWAN US915 sub-band 2 uplink
                 channels, or rotate through all of them. Every packet is decoded as far as a
                 listener can (see lora_decode.h), folded into a table of heard nodes, and
                 journaled with the observer's GPS fix to 256 KiB segments
                 /sdcard/lora/lora-NNNNNNNN.jsonl (64 kept).
                 The radio task owns the SX1262; everything else runs on the main task.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "lora_decode.h"

#include "esp_err.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#define LORA_DIRECTORY "/sdcard/lora"
#define LORA_RATE_HISTORY 60U /**< One-minute packet-count bins. */
#define LORA_NODE_MAX 256U
#define LORA_RECENT_MAX 32U
#define LORA_SWEEP_SLOTS 104U /**< 250 kHz slots across 902-928 MHz. */

typedef enum
{
    LORA_PLAN_LONG_FAST = 0,
    LORA_PLAN_LONG_SLOW,
    LORA_PLAN_MEDIUM_SLOW,
    LORA_PLAN_MEDIUM_FAST,
    LORA_PLAN_SHORT_SLOW,
    LORA_PLAN_SHORT_FAST,
    LORA_PLAN_LORAWAN,
    LORA_PLAN_SURVEY,
    LORA_PLAN_COUNT
} lora_plan_t;

typedef enum
{
    LORA_STATE_OFF = 0,
    LORA_STATE_STARTING,
    LORA_STATE_LISTENING,
    LORA_STATE_NO_RADIO, /**< The SX1262 did not answer. */
    LORA_STATE_ERROR,    /**< Radio commands failing; retried. */
} lora_state_t;

typedef enum
{
    LORA_NODE_MESH = 0,     /**< Meshtastic node, keyed by node number. */
    LORA_NODE_LORAWAN,      /**< LoRaWAN device, keyed by DevAddr. */
    LORA_NODE_LORAWAN_JOIN, /**< LoRaWAN device seen joining, keyed by DevEUI. */
} lora_node_kind_t;

typedef struct
{
    bool enabled;
    uint8_t plan; /**< lora_plan_t */
    bool journal; /**< Keep packets on the SD card. */
} lora_settings_t;

typedef struct
{
    lora_state_t state;
    const char *target; /**< Name of what the radio is tuned to, e.g. "LongFast". */
    uint32_t frequency_hz;
    uint8_t spreading_factor;
    uint16_t bandwidth_khz;
    int16_t noise_dbm; /**< Recent channel noise floor; 0 when unknown. */
    uint32_t packets;  /**< Good packets since boot. */
    uint32_t decoded;  /**< Meshtastic packets opened with the default key. */
    uint32_t crc_errors;
    uint32_t repeats;   /**< Meshtastic messages heard again (relayed) and ignored. */
    uint32_t dropped;   /**< Lost because the queue or journal was full. */
    uint32_t journaled; /**< Lines written to the SD card since boot. */
    size_t nodes;
    int64_t last_packet_us; /**< esp_timer time of the latest packet, 0 if none. */
} lora_status_t;

typedef struct
{
    lora_node_kind_t kind;
    uint64_t id;
    char long_name[ 40 ];
    char short_name[ 8 ];
    uint32_t hw_model;
    uint32_t role;
    bool has_user;
    int16_t rssi;
    float snr;
    int16_t best_rssi;
    uint32_t packets;
    uint32_t decoded;
    int64_t first_us;
    int64_t last_us;
    uint8_t hops; /**< hop_start - hop_limit, 0xFF when unknown. */
    uint32_t last_port;
    const char *heard_on;
    bool has_position;
    double latitude;
    double longitude;
    int32_t altitude_m;
    bool has_metrics;
    uint32_t battery_level;
    float voltage;
    float channel_utilization;
    float air_util_tx;
    bool has_environment;
    float temperature_c;
    float humidity;
    float pressure_hpa;
    uint16_t fcnt;
    int16_t fport;
} lora_node_t;

typedef struct
{
    int64_t us;
    lora_proto_t proto;
    uint64_t from;
    uint32_t to;
    uint32_t port;
    bool decrypted;
    uint8_t mtype;
    int16_t rssi;
    float snr;
    uint8_t length;
    uint8_t hops;
    const char *target;
} lora_recent_t;

/** @brief Load settings and start the radio task. */
esp_err_t lora_service_init( void );

/** @brief Decode queued packets and write the journal; call from the main loop. */
void lora_service_poll( void );

void lora_service_status( lora_status_t *a_status );
void lora_service_settings( lora_settings_t *a_settings );
esp_err_t lora_service_set_settings( const lora_settings_t *a_settings );

/** @brief Display name of a plan, e.g. "Meshtastic LongFast". */
const char *lora_service_plan_name( lora_plan_t a_plan );

/** @brief Changes whenever the node table changes. */
uint32_t lora_service_generation( void );

/** @brief Copy heard nodes, most recently heard first; returns how many were copied. */
size_t lora_service_nodes( lora_node_t *a_out, size_t a_capacity );

/** @brief Look up one node; false when it is not in the table. */
bool lora_service_node( lora_node_kind_t a_kind, uint64_t a_id, lora_node_t *a_out );

/** @brief Copy the latest packets, newest first. */
size_t lora_service_recent( lora_recent_t *a_out, size_t a_capacity );

/** @brief Packets per minute for the last LORA_RATE_HISTORY minutes, oldest first. */
void lora_service_rate_history( uint16_t a_out[ LORA_RATE_HISTORY ] );

/**
 * @brief Ask the radio to measure the noise in every 250 kHz slot of 902-928 MHz.
 * @details Takes about a second, during which nothing is received. Needs the radio on.
 * @return ESP_ERR_INVALID_STATE when the radio is off or missing.
 */
esp_err_t lora_service_request_sweep( void );

/**
 * @brief The latest sweep, in dBm per slot (slot n is centred on 902.125 + 0.25 n MHz).
 * @return false while no sweep has finished; a_running says one is in progress.
 */
bool lora_service_sweep( int16_t a_out[ LORA_SWEEP_SLOTS ], int64_t *a_age_us, bool *a_running );

/** @brief Forget every heard node (the SD journal is kept). */
void lora_service_clear_nodes( void );

/** @brief Format a node's display id: "!a1b2c3d4", "260B1234" or the DevEUI. */
void lora_service_node_label( const lora_node_t *a_node, char *a_out, size_t a_capacity );
