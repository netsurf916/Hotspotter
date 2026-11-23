/**
    lora_decode.c : Meshtastic and LoRaWAN frame decoding for the LoRa scanner
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "lora_decode.h"

#include "aes/esp_aes.h"

#include <string.h>

#define MESH_HEADER_BYTES 16U

/* Meshtastic's public default channel key, selected by the one-byte PSK "AQ==" (0x01). */
static const uint8_t default_key[ 16 ] = { 0xD4,
                                           0xF1,
                                           0xBB,
                                           0x3A,
                                           0x20,
                                           0x29,
                                           0x07,
                                           0x59,
                                           0xF0,
                                           0xBC,
                                           0xFF,
                                           0xAB,
                                           0xCF,
                                           0x4E,
                                           0x69,
                                           0x01 };

static uint32_t read_le32( const uint8_t *a_bytes )
{
    return (uint32_t)a_bytes[ 0 ] | ( (uint32_t)a_bytes[ 1 ] << 8 ) |
           ( (uint32_t)a_bytes[ 2 ] << 16 ) | ( (uint32_t)a_bytes[ 3 ] << 24 );
}

static uint64_t read_le64( const uint8_t *a_bytes )
{
    return (uint64_t)read_le32( a_bytes ) | ( (uint64_t)read_le32( a_bytes + 4 ) << 32 );
}

uint8_t lora_mesh_channel_hash( const char *a_channel_name )
{
    uint8_t hash = 0U;
    for( const char *cursor = a_channel_name; NULL != cursor && '\0' != *cursor; ++cursor )
        hash ^= (uint8_t)*cursor;
    for( size_t index = 0U; index < sizeof( default_key ); ++index )
        hash ^= default_key[ index ];
    return hash;
}

/* ---------- protobuf reader ---------- */

typedef struct
{
    const uint8_t *cursor;
    const uint8_t *end;
} pb_reader_t;

typedef struct
{
    uint32_t field;
    uint32_t wire;
    uint64_t value;       /**< varint / fixed32 / fixed64 */
    const uint8_t *bytes; /**< length-delimited */
    size_t length;
} pb_field_t;

static bool pb_varint( pb_reader_t *a_reader, uint64_t *a_value )
{
    uint64_t value = 0U;
    for( unsigned shift = 0U; shift < 64U; shift += 7U )
    {
        if( a_reader->cursor >= a_reader->end )
            return false;
        const uint8_t byte = *a_reader->cursor++;
        value |= (uint64_t)( byte & 0x7FU ) << shift;
        if( 0U == ( byte & 0x80U ) )
        {
            *a_value = value;
            return true;
        }
    }
    return false;
}

/** Next field; false at the end or on a malformed message. */
static bool pb_next( pb_reader_t *a_reader, pb_field_t *a_field, bool *a_error )
{
    *a_error = false;
    if( a_reader->cursor >= a_reader->end )
        return false;
    uint64_t key = 0U;
    if( !pb_varint( a_reader, &key ) || 0U == ( key >> 3 ) )
    {
        *a_error = true;
        return false;
    }
    memset( a_field, 0, sizeof( *a_field ) );
    a_field->field = (uint32_t)( key >> 3 );
    a_field->wire = (uint32_t)( key & 7U );
    const size_t remaining = (size_t)( a_reader->end - a_reader->cursor );
    switch( a_field->wire )
    {
        case 0:
            if( !pb_varint( a_reader, &a_field->value ) )
                *a_error = true;
            break;
        case 1:
            if( remaining < 8U )
                *a_error = true;
            else
            {
                a_field->value = read_le64( a_reader->cursor );
                a_reader->cursor += 8;
            }
            break;
        case 2:
        {
            uint64_t length = 0U;
            if( !pb_varint( a_reader, &length ) ||
                length > (uint64_t)( a_reader->end - a_reader->cursor ) )
                *a_error = true;
            else
            {
                a_field->bytes = a_reader->cursor;
                a_field->length = (size_t)length;
                a_reader->cursor += length;
            }
            break;
        }
        case 5:
            if( remaining < 4U )
                *a_error = true;
            else
            {
                a_field->value = read_le32( a_reader->cursor );
                a_reader->cursor += 4;
            }
            break;
        default:
            *a_error = true;
            break;
    }
    return !*a_error;
}

static float pb_float( const pb_field_t *a_field )
{
    const uint32_t bits = (uint32_t)a_field->value;
    float value;
    memcpy( &value, &bits, sizeof( value ) );
    return value;
}

/** Copy a string field as printable UTF-8 (control characters become '?'). */
static void pb_string( const pb_field_t *a_field, char *a_out, size_t a_capacity )
{
    size_t length = a_field->length < a_capacity - 1U ? a_field->length : a_capacity - 1U;
    /* Never cut a UTF-8 sequence in half. */
    while( length > 0U && length < a_field->length &&
           0x80U == ( a_field->bytes[ length ] & 0xC0U ) )
        --length;
    for( size_t index = 0U; index < length; ++index )
    {
        const uint8_t byte = a_field->bytes[ index ];
        a_out[ index ] = byte < 0x20U || 0x7FU == byte ? '?' : (char)byte;
    }
    a_out[ length ] = '\0';
}

static void decode_position( const uint8_t *a_bytes, size_t a_length, lora_frame_t *a_frame )
{
    pb_reader_t reader = { a_bytes, a_bytes + a_length };
    pb_field_t field;
    bool error = false;
    bool latitude = false;
    bool longitude = false;
    while( pb_next( &reader, &field, &error ) )
    {
        if( 1U == field.field && 5U == field.wire )
        {
            a_frame->latitude_i = (int32_t)(uint32_t)field.value;
            latitude = true;
        }
        else if( 2U == field.field && 5U == field.wire )
        {
            a_frame->longitude_i = (int32_t)(uint32_t)field.value;
            longitude = true;
        }
        else if( 3U == field.field && 0U == field.wire )
            a_frame->altitude_m = (int32_t)field.value;
        else if( 23U == field.field && 0U == field.wire )
            a_frame->precision_bits = (uint32_t)field.value;
    }
    /* 0,0 is how Meshtastic says "no position". */
    a_frame->has_position = !error && latitude && longitude &&
                            ( 0 != a_frame->latitude_i || 0 != a_frame->longitude_i ) &&
                            a_frame->latitude_i >= -900000000 && a_frame->latitude_i <= 900000000 &&
                            a_frame->longitude_i >= -1800000000 &&
                            a_frame->longitude_i <= 1800000000;
}

static void decode_user( const uint8_t *a_bytes, size_t a_length, lora_frame_t *a_frame )
{
    pb_reader_t reader = { a_bytes, a_bytes + a_length };
    pb_field_t field;
    bool error = false;
    while( pb_next( &reader, &field, &error ) )
    {
        if( 1U == field.field && 2U == field.wire )
            pb_string( &field, a_frame->user_id, sizeof( a_frame->user_id ) );
        else if( 2U == field.field && 2U == field.wire )
            pb_string( &field, a_frame->long_name, sizeof( a_frame->long_name ) );
        else if( 3U == field.field && 2U == field.wire )
            pb_string( &field, a_frame->short_name, sizeof( a_frame->short_name ) );
        else if( 5U == field.field && 0U == field.wire )
            a_frame->hw_model = (uint32_t)field.value;
        else if( 7U == field.field && 0U == field.wire )
            a_frame->role = (uint32_t)field.value;
    }
    a_frame->has_user =
        !error && ( '\0' != a_frame->long_name[ 0 ] || '\0' != a_frame->short_name[ 0 ] );
}

static void decode_telemetry( const uint8_t *a_bytes, size_t a_length, lora_frame_t *a_frame )
{
    pb_reader_t reader = { a_bytes, a_bytes + a_length };
    pb_field_t field;
    bool error = false;
    while( pb_next( &reader, &field, &error ) )
    {
        if( 2U != field.wire || ( 2U != field.field && 3U != field.field ) )
            continue;
        pb_reader_t inner = { field.bytes, field.bytes + field.length };
        pb_field_t metric;
        bool inner_error = false;
        if( 2U == field.field )
        {
            while( pb_next( &inner, &metric, &inner_error ) )
            {
                if( 1U == metric.field && 0U == metric.wire )
                    a_frame->battery_level = (uint32_t)metric.value;
                else if( 2U == metric.field && 5U == metric.wire )
                    a_frame->voltage = pb_float( &metric );
                else if( 3U == metric.field && 5U == metric.wire )
                    a_frame->channel_utilization = pb_float( &metric );
                else if( 4U == metric.field && 5U == metric.wire )
                    a_frame->air_util_tx = pb_float( &metric );
                else if( 5U == metric.field && 0U == metric.wire )
                    a_frame->uptime_s = (uint32_t)metric.value;
            }
            a_frame->has_device_metrics = !inner_error;
        }
        else
        {
            while( pb_next( &inner, &metric, &inner_error ) )
            {
                if( 1U == metric.field && 5U == metric.wire )
                    a_frame->temperature_c = pb_float( &metric );
                else if( 2U == metric.field && 5U == metric.wire )
                    a_frame->humidity = pb_float( &metric );
                else if( 3U == metric.field && 5U == metric.wire )
                    a_frame->pressure_hpa = pb_float( &metric );
            }
            a_frame->has_environment = !inner_error;
        }
    }
}

/** Parse a decrypted Data message; false when it does not look like one. */
static bool decode_data( const uint8_t *a_bytes, size_t a_length, lora_frame_t *a_frame )
{
    /* A Data message starts with its port number (field 1, varint). */
    if( a_length < 2U || 0x08U != a_bytes[ 0 ] )
        return false;
    pb_reader_t reader = { a_bytes, a_bytes + a_length };
    pb_field_t field;
    bool error = false;
    bool have_port = false;
    const uint8_t *payload = NULL;
    size_t payload_length = 0U;
    while( pb_next( &reader, &field, &error ) )
    {
        if( 1U == field.field && 0U == field.wire )
        {
            a_frame->port = (uint32_t)field.value;
            have_port = field.value > 0U && field.value < 1024U;
        }
        else if( 2U == field.field && 2U == field.wire )
        {
            payload = field.bytes;
            payload_length = field.length;
        }
        else if( field.field > 15U )
            return false;
    }
    if( error || !have_port )
        return false;
    a_frame->payload_length = (uint16_t)payload_length;
    if( NULL == payload )
        return true;
    switch( a_frame->port )
    {
        case LORA_PORT_POSITION:
            decode_position( payload, payload_length, a_frame );
            break;
        case LORA_PORT_NODEINFO:
            decode_user( payload, payload_length, a_frame );
            break;
        case LORA_PORT_TELEMETRY:
            decode_telemetry( payload, payload_length, a_frame );
            break;
        default:
            break;
    }
    return true;
}

bool lora_decode_meshtastic( const uint8_t *a_data,
                             size_t a_length,
                             uint8_t a_default_hash,
                             lora_frame_t *a_frame )
{
    if( NULL == a_data || NULL == a_frame || a_length < MESH_HEADER_BYTES )
        return false;
    memset( a_frame, 0, sizeof( *a_frame ) );
    a_frame->proto = LORA_PROTO_MESHTASTIC;
    a_frame->fport = -1;
    a_frame->to = read_le32( &a_data[ 0 ] );
    a_frame->from = read_le32( &a_data[ 4 ] );
    a_frame->id = read_le32( &a_data[ 8 ] );
    const uint8_t flags = a_data[ 12 ];
    a_frame->hop_limit = flags & 0x07U;
    a_frame->want_ack = 0U != ( flags & 0x08U );
    a_frame->via_mqtt = 0U != ( flags & 0x10U );
    a_frame->hop_start = (uint8_t)( flags >> 5 );
    a_frame->channel_hash = a_data[ 13 ];
    a_frame->next_hop = a_data[ 14 ];
    a_frame->relay_node = a_data[ 15 ];

    const size_t cipher_length = a_length - MESH_HEADER_BYTES;
    if( a_frame->channel_hash != a_default_hash || 0U == cipher_length )
        return true;

    /* AES-128-CTR; nonce = packet id (64-bit LE), sender (32-bit LE), zero. */
    uint8_t nonce[ 16 ] = { 0 };
    memcpy( &nonce[ 0 ], &a_data[ 8 ], 4U );
    memcpy( &nonce[ 8 ], &a_data[ 4 ], 4U );
    uint8_t stream[ 16 ] = { 0 };
    size_t offset = 0U;
    uint8_t plain[ 256 ];
    esp_aes_context aes;
    esp_aes_init( &aes );
    bool opened =
        0 == esp_aes_setkey( &aes, default_key, 128 ) &&
        0 == esp_aes_crypt_ctr(
                 &aes, cipher_length, &offset, nonce, stream, &a_data[ MESH_HEADER_BYTES ], plain );
    esp_aes_free( &aes );
    if( opened )
        a_frame->decrypted = decode_data( plain, cipher_length, a_frame );
    if( !a_frame->decrypted )
    {
        /* Keep nothing from a payload that did not parse. */
        const lora_frame_t header = *a_frame;
        memset( a_frame, 0, sizeof( *a_frame ) );
        memcpy( a_frame, &header, offsetof( lora_frame_t, decrypted ) );
        a_frame->fport = -1;
    }
    memset( plain, 0, sizeof( plain ) );
    return true;
}

bool lora_decode_lorawan( const uint8_t *a_data, size_t a_length, lora_frame_t *a_frame )
{
    if( NULL == a_data || NULL == a_frame || a_length < 12U )
        return false;
    const uint8_t mhdr = a_data[ 0 ];
    if( 0U != ( mhdr & 0x03U ) ) /* LoRaWAN R1 */
        return false;
    memset( a_frame, 0, sizeof( *a_frame ) );
    a_frame->proto = LORA_PROTO_LORAWAN;
    a_frame->fport = -1;
    a_frame->mtype = (uint8_t)( mhdr >> 5 );
    switch( a_frame->mtype )
    {
        case 0: /* join request */
            if( 23U != a_length )
                return false;
            a_frame->join_eui = read_le64( &a_data[ 1 ] );
            a_frame->dev_eui = read_le64( &a_data[ 9 ] );
            a_frame->dev_nonce = (uint16_t)( a_data[ 17 ] | ( a_data[ 18 ] << 8 ) );
            return true;
        case 2: /* unconfirmed data up */
        case 4: /* confirmed data up */
        {
            a_frame->dev_addr = read_le32( &a_data[ 1 ] );
            a_frame->fctrl = a_data[ 5 ];
            a_frame->fcnt = (uint16_t)( a_data[ 6 ] | ( a_data[ 7 ] << 8 ) );
            const size_t options = a_frame->fctrl & 0x0FU;
            const size_t header = 8U + options;
            if( header + 4U > a_length )
                return false;
            if( header + 4U < a_length )
                a_frame->fport = a_data[ header ];
            a_frame->payload_length = (uint16_t)( a_length - header - 4U );
            return true;
        }
        default:
            return false;
    }
}

const char *lora_port_name( uint32_t a_port )
{
    switch( a_port )
    {
        case 1:
            return "TEXT";
        case 2:
            return "REMOTE_HW";
        case 3:
            return "POSITION";
        case 4:
            return "NODEINFO";
        case 5:
            return "ROUTING";
        case 6:
            return "ADMIN";
        case 7:
            return "TEXT_COMPRESSED";
        case 8:
            return "WAYPOINT";
        case 9:
            return "AUDIO";
        case 10:
            return "DETECTION_SENSOR";
        case 11:
            return "ALERT";
        case 32:
            return "REPLY";
        case 33:
            return "IP_TUNNEL";
        case 34:
            return "PAXCOUNTER";
        case 64:
            return "SERIAL";
        case 65:
            return "STORE_FORWARD";
        case 66:
            return "RANGE_TEST";
        case 67:
            return "TELEMETRY";
        case 68:
            return "ZPS";
        case 69:
            return "SIMULATOR";
        case 70:
            return "TRACEROUTE";
        case 71:
            return "NEIGHBORINFO";
        case 72:
            return "ATAK";
        case 73:
            return "MAP_REPORT";
        case 74:
            return "POWERSTRESS";
        case 256:
            return "PRIVATE";
        case 257:
            return "ATAK_FORWARDER";
        default:
            return NULL;
    }
}

const char *lora_hw_model_name( uint32_t a_model )
{
    switch( a_model )
    {
        case 4:
            return "T-Beam";
        case 7:
            return "T-Echo";
        case 9:
            return "RAK4631";
        case 10:
            return "Heltec V2.1";
        case 12:
            return "T-Beam S3";
        case 25:
            return "Station G1";
        case 31:
            return "Station G2";
        case 43:
            return "Heltec V3";
        case 44:
            return "Heltec WSL V3";
        case 48:
            return "Heltec Tracker";
        case 49:
            return "Heltec Paper";
        case 50:
            return "T-Deck";
        case 51:
            return "T-Watch S3";
        case 69:
            return "Heltec T114";
        case 71:
            return "T1000-E";
        case 255:
            return "Private HW";
        default:
            return NULL;
    }
}

const char *lora_role_name( uint32_t a_role )
{
    static const char *const names[] = {
        "Client",
        "Client mute",
        "Router",
        "Router client",
        "Repeater",
        "Tracker",
        "Sensor",
        "TAK",
        "Hidden",
        "Lost & found",
        "TAK tracker",
        "Router late",
    };
    return a_role < sizeof( names ) / sizeof( names[ 0 ] ) ? names[ a_role ] : NULL;
}

const char *lora_mtype_name( uint8_t a_mtype )
{
    static const char *const names[] = {
        "join_request",
        "join_accept",
        "unconfirmed_up",
        "unconfirmed_down",
        "confirmed_up",
        "confirmed_down",
        "rejoin_request",
        "proprietary",
    };
    return a_mtype < 8U ? names[ a_mtype ] : "unknown";
}
