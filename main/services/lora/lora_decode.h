/**
    lora_decode.h : Meshtastic and LoRaWAN frame decoding for the LoRa scanner
    Description: Pure functions that read what a passive listener can learn from one LoRa
                 payload. Meshtastic: the clear 16-byte header (sender, destination, hops,
                 channel hash) and, for traffic on a preset's default channel (public key
                 "AQ=="), the decrypted port with node names, positions and telemetry. Text
                 message contents are never kept, only their length. LoRaWAN uplinks: message
                 type, DevAddr, frame counter and port, or the EUIs of a join request.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LORA_MESH_BROADCAST 0xFFFFFFFFUL

typedef enum
{
    LORA_PROTO_UNKNOWN = 0,
    LORA_PROTO_MESHTASTIC,
    LORA_PROTO_LORAWAN,
} lora_proto_t;

/* Meshtastic port numbers this scanner names or decodes. */
#define LORA_PORT_TEXT 1U
#define LORA_PORT_POSITION 3U
#define LORA_PORT_NODEINFO 4U
#define LORA_PORT_ROUTING 5U
#define LORA_PORT_TELEMETRY 67U

typedef struct
{
    lora_proto_t proto;

    /* Meshtastic header. */
    uint32_t to;
    uint32_t from;
    uint32_t id;
    uint8_t hop_limit;
    uint8_t hop_start;
    bool want_ack;
    bool via_mqtt;
    uint8_t channel_hash;
    uint8_t next_hop;
    uint8_t relay_node;

    /* Meshtastic payload, when the default key opened it. */
    bool decrypted;
    uint32_t port;
    uint16_t payload_length;
    bool has_position;
    int32_t latitude_i; /**< 1e-7 degrees */
    int32_t longitude_i;
    int32_t altitude_m;
    uint32_t precision_bits;
    bool has_user;
    char user_id[ 16 ];
    char long_name[ 40 ];
    char short_name[ 8 ];
    uint32_t hw_model;
    uint32_t role;
    bool has_device_metrics;
    uint32_t battery_level;
    float voltage;
    float channel_utilization;
    float air_util_tx;
    uint32_t uptime_s;
    bool has_environment;
    float temperature_c;
    float humidity;
    float pressure_hpa;

    /* LoRaWAN. */
    uint8_t mtype;
    uint32_t dev_addr;
    uint8_t fctrl;
    uint16_t fcnt;
    int16_t fport; /**< -1 when absent */
    uint64_t join_eui;
    uint64_t dev_eui;
    uint16_t dev_nonce;
} lora_frame_t;

/** @brief Default-channel hash of a Meshtastic preset name ("LongFast") with key "AQ==". */
uint8_t lora_mesh_channel_hash( const char *a_channel_name );

/**
 * @brief Decode a Meshtastic packet.
 * @param a_default_hash Channel hash of the listened preset's default channel; payloads
 *        with this hash are decrypted with the public default key.
 * @return false when the payload is too short to carry the header.
 */
bool lora_decode_meshtastic( const uint8_t *a_data,
                             size_t a_length,
                             uint8_t a_default_hash,
                             lora_frame_t *a_frame );

/** @brief Decode a LoRaWAN uplink or join request; false for anything else. */
bool lora_decode_lorawan( const uint8_t *a_data, size_t a_length, lora_frame_t *a_frame );

/** @brief Name of a Meshtastic port, e.g. "POSITION"; NULL when unnamed. */
const char *lora_port_name( uint32_t a_port );

/** @brief Name of a Meshtastic hardware model, or NULL when not in the short list. */
const char *lora_hw_model_name( uint32_t a_model );

/** @brief Name of a Meshtastic device role, or NULL. */
const char *lora_role_name( uint32_t a_role );

/** @brief Name of a LoRaWAN message type: "join_request", "unconfirmed_up", ... */
const char *lora_mtype_name( uint8_t a_mtype );
