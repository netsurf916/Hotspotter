/**
    lora_service.c : Passive 915 MHz LoRa scanner
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "lora_service.h"

#include "sx1262.h"

#include "services/control/serial_control.h"
#include "services/gps/gps.h"
#include "services/storage/persistent_store.h"
#include "services/storage/storage.h"
#include "services/time/time_service.h"

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define LORA_SETTINGS_KEY "lora/settings"
#define LORA_SETTINGS_VERSION 1U
#define LORA_TASK_STACK 4096U
#define LORA_TASK_PRIORITY 6U
#define LORA_QUEUE_DEPTH 16U
#define LORA_PLAN_MAX 48U
#define LORA_POLL_PER_CALL 8U
#define LORA_JOURNAL_BYTES ( 16U * 1024U )
#define LORA_LINE_BYTES 1024U
#define LORA_FLUSH_US 2000000LL
#define LORA_SEGMENT_BYTES ( 256U * 1024U )
#define LORA_MAX_SEGMENTS 64U
#define LORA_NOISE_US 1000000LL
#define LORA_HOLD_US 1500000LL
#define LORA_DETECT_US 1500000LL /* a detection this recent may still be a packet arriving */
#define LORA_RETRY_US 10000000LL
#define LORA_SEEN_MAX 64U          /* Meshtastic messages remembered for repeats */
#define LORA_REPEAT_US 600000000LL /* the same sender and id within 10 min is a repeat */
#define LORA_FIX_FRESH_MS 5000U
#define LORA_MESH_PREAMBLE 16U
#define LORA_MESH_SYNC 0x24B4U    /* Meshtastic sync word 0x2B */
#define LORA_LORAWAN_SYNC 0x3444U /* LoRaWAN public sync word 0x34 */

typedef struct
{
    const char *name;
    lora_proto_t proto;
    uint32_t frequency_hz;
    uint8_t spreading_factor;
    uint16_t bandwidth_khz;
    uint8_t coding_rate;
    uint16_t sync_word;
    uint16_t preamble;
    uint8_t mesh_hash;
    uint32_t dwell_ms;
} lora_target_t;

typedef struct
{
    sx1262_packet_t packet;
    const char *name;
    lora_proto_t proto;
    uint8_t mesh_hash;
    uint32_t frequency_hz;
    uint8_t spreading_factor;
    uint16_t bandwidth_khz;
    int64_t us;
    bool injected; /**< From "lora inject": never journaled. */
} radio_item_t;

typedef struct
{
    lora_settings_t settings;
    uint8_t version;
} lora_settings_record_t;

/* Meshtastic modem presets in lora_plan_t order: name, SF, bandwidth, coding rate. */
static const struct
{
    const char *name;
    uint8_t sf;
    uint16_t bw;
    uint8_t cr;
} mesh_presets[] = {
    { "LongFast", 11U, 250U, 5U },
    { "LongSlow", 12U, 125U, 8U },
    { "MediumSlow", 10U, 250U, 5U },
    { "MediumFast", 9U, 250U, 5U },
    { "ShortSlow", 8U, 250U, 5U },
    { "ShortFast", 7U, 250U, 5U },
};
#define MESH_PRESET_COUNT ( sizeof( mesh_presets ) / sizeof( mesh_presets[ 0 ] ) )

static const char *const plan_names[ LORA_PLAN_COUNT ] = {
    [LORA_PLAN_LONG_FAST] = "Meshtastic LongFast",
    [LORA_PLAN_LONG_SLOW] = "Meshtastic LongSlow",
    [LORA_PLAN_MEDIUM_SLOW] = "Meshtastic MediumSlow",
    [LORA_PLAN_MEDIUM_FAST] = "Meshtastic MediumFast",
    [LORA_PLAN_SHORT_SLOW] = "Meshtastic ShortSlow",
    [LORA_PLAN_SHORT_FAST] = "Meshtastic ShortFast",
    [LORA_PLAN_LORAWAN] = "LoRaWAN uplinks",
    [LORA_PLAN_SURVEY] = "Survey (rotate all)",
};

static const char *TAG = "lora";

/* Shared between the radio task and the main task. */
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static lora_settings_t settings;
static uint32_t settings_generation;
static lora_status_t status;
static TaskHandle_t radio_task;
static QueueHandle_t radio_queue;

/* Radio task only. */
static lora_target_t plan[ LORA_PLAN_MAX ];
static size_t plan_count;
static size_t plan_index;
static int64_t dwell_until_us;
static int64_t hold_since_us;
static int64_t noise_at_us;
static int32_t noise_sum;
static int64_t detected_us; /* when a preamble or header was last seen, or 0 */

/* Sweep: requested by the main task, run and published by the radio task under lock. */
static bool sweep_requested;
static bool sweep_running;
static int16_t sweep_dbm[ LORA_SWEEP_SLOTS ];
static int64_t sweep_done_us;
static bool listening;

/* Main task only. */
static lora_node_t *nodes;
static size_t node_count;
static uint32_t generation;
static lora_recent_t recent[ LORA_RECENT_MAX ];
static size_t recent_head;
static size_t recent_count;
static uint16_t rate_bins[ LORA_RATE_HISTORY ];
static int64_t rate_minute;
/* Recent Meshtastic messages, to recognize a rebroadcast of one already heard (main task). */
typedef struct
{
    uint32_t from;
    uint32_t id;
    int64_t us;
} lora_seen_t;
static lora_seen_t seen[ LORA_SEEN_MAX ];
static size_t seen_head;

static char *journal;
static size_t journal_length;
static int64_t flushed_us;
static uint32_t segment;
static bool segment_known;
static char *line;

/* ---------- plans ---------- */

static uint32_t djb2( const char *a_text )
{
    uint32_t hash = 5381U;
    for( const unsigned char *cursor = (const unsigned char *)a_text; '\0' != *cursor; ++cursor )
        hash = ( ( hash << 5 ) + hash ) + *cursor;
    return hash;
}

/** Meshtastic's US slot for a preset's default channel: the djb2 hash of its name. */
static lora_target_t mesh_target( size_t a_preset, uint32_t a_dwell_ms )
{
    const uint16_t bw = mesh_presets[ a_preset ].bw;
    const uint32_t channels = 26000U / bw; /* 902-928 MHz */
    const uint32_t slot = djb2( mesh_presets[ a_preset ].name ) % channels;
    return ( lora_target_t ){
        .name = mesh_presets[ a_preset ].name,
        .proto = LORA_PROTO_MESHTASTIC,
        .frequency_hz = 902000000U + (uint32_t)bw * 500U + slot * (uint32_t)bw * 1000U,
        .spreading_factor = mesh_presets[ a_preset ].sf,
        .bandwidth_khz = bw,
        .coding_rate = mesh_presets[ a_preset ].cr,
        .sync_word = LORA_MESH_SYNC,
        .preamble = LORA_MESH_PREAMBLE,
        .mesh_hash = lora_mesh_channel_hash( mesh_presets[ a_preset ].name ),
        .dwell_ms = a_dwell_ms,
    };
}

/** US915 sub-band 2 (channels 8-15, 903.9-905.3 MHz), the one most US networks use. */
static void add_lorawan_sweep( void )
{
    for( uint32_t channel = 0U; channel < 8U && plan_count < LORA_PLAN_MAX; ++channel )
        for( uint8_t sf = 7U; sf <= 10U && plan_count < LORA_PLAN_MAX; ++sf )
            plan[ plan_count++ ] = ( lora_target_t ){
                .name = "LoRaWAN",
                .proto = LORA_PROTO_LORAWAN,
                .frequency_hz = 903900000U + channel * 200000U,
                .spreading_factor = sf,
                .bandwidth_khz = 125U,
                .coding_rate = 5U,
                .sync_word = LORA_LORAWAN_SYNC,
                .preamble = 8U,
                .dwell_ms = 400U,
            };
}

static void build_plan( lora_plan_t a_plan )
{
    plan_count = 0U;
    if( a_plan < MESH_PRESET_COUNT )
        plan[ plan_count++ ] = mesh_target( (size_t)a_plan, 0U );
    else if( LORA_PLAN_LORAWAN == a_plan )
        add_lorawan_sweep();
    else
    {
        for( size_t preset = 0U; preset < MESH_PRESET_COUNT; ++preset )
            plan[ plan_count++ ] = mesh_target( preset, 0U == preset ? 40000U : 12000U );
        add_lorawan_sweep();
    }
}

/* ---------- radio task ---------- */

static void IRAM_ATTR dio1_raised( void *a_context )
{
    (void)a_context;
    BaseType_t woken = pdFALSE;
    if( NULL != radio_task )
        vTaskNotifyGiveFromISR( radio_task, &woken );
    portYIELD_FROM_ISR( woken );
}

static void set_state( lora_state_t a_state )
{
    portENTER_CRITICAL( &lock );
    status.state = a_state;
    portEXIT_CRITICAL( &lock );
}

static esp_err_t tune( size_t a_index )
{
    const lora_target_t *target = &plan[ a_index ];
    const sx1262_config_t config = {
        .frequency_hz = target->frequency_hz,
        .spreading_factor = target->spreading_factor,
        .bandwidth_khz = target->bandwidth_khz,
        .coding_rate = target->coding_rate,
        .sync_word = target->sync_word,
        .preamble = target->preamble,
    };
    esp_err_t result = sx1262_configure( &config );
    if( ESP_OK == result )
        result = sx1262_receive();
    const int64_t now = esp_timer_get_time();
    plan_index = a_index;
    dwell_until_us = 0U == target->dwell_ms ? 0 : now + (int64_t)target->dwell_ms * 1000LL;
    hold_since_us = 0;
    noise_at_us = now + LORA_NOISE_US;
    noise_sum = 0;
    detected_us = 0;
    portENTER_CRITICAL( &lock );
    status.target = target->name;
    status.frequency_hz = target->frequency_hz;
    status.spreading_factor = target->spreading_factor;
    status.bandwidth_khz = target->bandwidth_khz;
    status.noise_dbm = 0;
    status.state = ESP_OK == result ? LORA_STATE_LISTENING : LORA_STATE_ERROR;
    portEXIT_CRITICAL( &lock );
    return result;
}

static esp_err_t apply_settings( void )
{
    lora_settings_t wanted;
    portENTER_CRITICAL( &lock );
    wanted = settings;
    portEXIT_CRITICAL( &lock );
    if( !wanted.enabled )
    {
        listening = false;
        (void)sx1262_sleep();
        portENTER_CRITICAL( &lock );
        status.state = LORA_STATE_OFF;
        status.noise_dbm = 0;
        portEXIT_CRITICAL( &lock );
        return ESP_OK;
    }
    build_plan( (lora_plan_t)wanted.plan );
    listening = true;
    return tune( 0U );
}

static void receive_packet( void )
{
    radio_item_t *item = heap_caps_malloc( sizeof( *item ), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
    if( NULL == item )
        return;
    if( ESP_OK == sx1262_read_packet( &item->packet ) && item->packet.length > 0U )
    {
        const lora_target_t *target = &plan[ plan_index ];
        item->name = target->name;
        item->proto = target->proto;
        item->mesh_hash = target->mesh_hash;
        item->frequency_hz = target->frequency_hz;
        item->spreading_factor = target->spreading_factor;
        item->bandwidth_khz = target->bandwidth_khz;
        item->us = esp_timer_get_time();
        if( pdTRUE == xQueueSend( radio_queue, &item, 0 ) )
            item = NULL;
        else
        {
            portENTER_CRITICAL( &lock );
            ++status.dropped;
            portEXIT_CRITICAL( &lock );
        }
    }
    heap_caps_free( item );
}

static void service_irq( void )
{
    uint16_t flags = 0U;
    if( ESP_OK != sx1262_take_irq( &flags ) )
    {
        set_state( LORA_STATE_ERROR );
        return;
    }
    if( 0U != ( flags & ( SX1262_IRQ_CRC_ERROR | SX1262_IRQ_HEADER_ERROR ) ) )
    {
        portENTER_CRITICAL( &lock );
        ++status.crc_errors;
        portEXIT_CRITICAL( &lock );
    }
    else if( 0U != ( flags & SX1262_IRQ_RX_DONE ) )
        receive_packet();
    if( 0U != ( flags & ( SX1262_IRQ_RX_DONE | SX1262_IRQ_CRC_ERROR | SX1262_IRQ_HEADER_ERROR ) ) )
    {
        hold_since_us = 0;
        detected_us = 0;
    }
}

/**
 * @brief Whether a packet may be arriving: a preamble or header was detected recently.
 * @details The detect flags latch, and in plain noise the radio raises a false preamble every
 *          second or so. They are cleared as soon as they are seen and remembered as a time, so
 *          one false detection holds things up for LORA_DETECT_US rather than until the next
 *          packet.
 */
static bool detecting( int64_t a_now )
{
    uint16_t flags = 0U;
    if( ESP_OK != sx1262_peek_irq( &flags ) )
        return true;
    if( 0U != ( flags & ( SX1262_IRQ_PREAMBLE | SX1262_IRQ_HEADER_VALID ) ) )
    {
        (void)sx1262_clear_irq( SX1262_IRQ_PREAMBLE | SX1262_IRQ_HEADER_VALID );
        detected_us = a_now;
    }
    return 0 != detected_us && a_now - detected_us < LORA_DETECT_US;
}

static void sample_noise( int64_t a_now )
{
    if( a_now < noise_at_us )
        return;
    /* Never sample on top of a packet being received; try again shortly. */
    if( detecting( a_now ) )
    {
        noise_at_us = a_now + LORA_NOISE_US / 4;
        return;
    }
    noise_at_us = a_now + LORA_NOISE_US;
    int16_t dbm = 0;
    if( ESP_OK != sx1262_instant_rssi( &dbm ) || dbm >= 0 )
        return;
    /* Light smoothing: noise_sum holds 4x the running value. */
    noise_sum = 0 == noise_sum ? dbm * 4 : noise_sum - noise_sum / 4 + dbm;
    portENTER_CRITICAL( &lock );
    status.noise_dbm = (int16_t)( noise_sum / 4 );
    portEXIT_CRITICAL( &lock );
}

static void hop( int64_t a_now )
{
    if( plan_count < 2U || 0 == dwell_until_us || a_now < dwell_until_us )
        return;
    if( detecting( a_now ) )
    {
        /* A packet is arriving: stay for it, but not forever on a false preamble. */
        if( 0 == hold_since_us )
            hold_since_us = a_now;
        if( a_now - hold_since_us < LORA_HOLD_US )
            return;
    }
    (void)tune( ( plan_index + 1U ) % plan_count );
}

/** Instantaneous RSSI per 250 kHz slot; the strongest of a few samples, so bursts show. */
static void run_sweep( void )
{
    static int16_t levels[ LORA_SWEEP_SLOTS ];
    bool failed = false;
    for( uint32_t slot = 0U; slot < LORA_SWEEP_SLOTS && !failed; ++slot )
    {
        const sx1262_config_t config = {
            .frequency_hz = 902125000U + slot * 250000U,
            .spreading_factor = 7U,
            .bandwidth_khz = 250U,
            .coding_rate = 5U,
            .sync_word = LORA_MESH_SYNC,
            .preamble = 8U,
        };
        failed = ESP_OK != sx1262_configure( &config ) || ESP_OK != sx1262_receive();
        int16_t peak = INT16_MIN;
        for( int sample = 0; sample < 4 && !failed; ++sample )
        {
            vTaskDelay( pdMS_TO_TICKS( 2 ) );
            int16_t dbm = 0;
            if( ESP_OK == sx1262_instant_rssi( &dbm ) && dbm > peak )
                peak = dbm;
        }
        levels[ slot ] = INT16_MIN == peak ? -140 : peak;
    }
    portENTER_CRITICAL( &lock );
    if( !failed )
    {
        memcpy( sweep_dbm, levels, sizeof( sweep_dbm ) );
        sweep_done_us = esp_timer_get_time();
    }
    sweep_running = false;
    portEXIT_CRITICAL( &lock );
    (void)tune( plan_index );
}

static void radio_main( void *a_argument )
{
    (void)a_argument;
    set_state( LORA_STATE_STARTING );
    esp_err_t result = sx1262_init( dio1_raised, NULL );
    if( ESP_OK != result )
    {
        ESP_LOGW( TAG, "radio unavailable: %s", esp_err_to_name( result ) );
        set_state( LORA_STATE_NO_RADIO );
        radio_task = NULL;
        vTaskDelete( NULL );
        return;
    }
    uint32_t applied = settings_generation - 1U;
    int64_t retry_at_us = 0;
    for( ;; )
    {
        (void)ulTaskNotifyTake( pdTRUE, pdMS_TO_TICKS( 50 ) );
        const int64_t now = esp_timer_get_time();
        uint32_t wanted;
        lora_state_t state;
        portENTER_CRITICAL( &lock );
        wanted = settings_generation;
        state = status.state;
        portEXIT_CRITICAL( &lock );
        if( wanted != applied || ( LORA_STATE_ERROR == state && now >= retry_at_us ) )
        {
            applied = wanted;
            if( ESP_OK != apply_settings() )
                retry_at_us = now + LORA_RETRY_US;
            continue;
        }
        if( !listening || LORA_STATE_ERROR == state )
        {
            portENTER_CRITICAL( &lock );
            sweep_requested = false;
            sweep_running = false;
            portEXIT_CRITICAL( &lock );
            continue;
        }
        bool sweep = false;
        portENTER_CRITICAL( &lock );
        sweep = sweep_requested;
        sweep_requested = false;
        portEXIT_CRITICAL( &lock );
        if( sweep )
        {
            run_sweep();
            continue;
        }
        while( sx1262_dio1_high() )
        {
            service_irq();
            portENTER_CRITICAL( &lock );
            state = status.state;
            portEXIT_CRITICAL( &lock );
            if( LORA_STATE_ERROR == state )
            {
                retry_at_us = now + LORA_RETRY_US;
                break;
            }
        }
        hop( now );
        sample_noise( now );
    }
}

/* ---------- node table (main task) ---------- */

static lora_node_t *
find_node( lora_node_kind_t a_kind, uint64_t a_id, bool a_create, int64_t a_now )
{
    for( size_t index = 0U; index < node_count; ++index )
        if( nodes[ index ].kind == a_kind && nodes[ index ].id == a_id )
            return &nodes[ index ];
    if( !a_create )
        return NULL;
    lora_node_t *node = NULL;
    if( node_count < LORA_NODE_MAX )
        node = &nodes[ node_count++ ];
    else
    {
        node = &nodes[ 0 ];
        for( size_t index = 1U; index < node_count; ++index )
            if( nodes[ index ].last_us < node->last_us )
                node = &nodes[ index ];
    }
    memset( node, 0, sizeof( *node ) );
    node->kind = a_kind;
    node->id = a_id;
    node->first_us = a_now;
    node->hops = 0xFFU;
    node->fport = -1;
    node->best_rssi = INT16_MIN;
    return node;
}

static void touch_node( lora_node_t *a_node, const radio_item_t *a_item )
{
    a_node->rssi = a_item->packet.rssi_dbm;
    a_node->snr = a_item->packet.snr_db;
    if( a_item->packet.rssi_dbm > a_node->best_rssi )
        a_node->best_rssi = a_item->packet.rssi_dbm;
    ++a_node->packets;
    a_node->last_us = a_item->us;
    a_node->heard_on = a_item->name;
}

static void update_mesh_node( const lora_frame_t *a_frame, const radio_item_t *a_item )
{
    lora_node_t *node = find_node( LORA_NODE_MESH, a_frame->from, true, a_item->us );
    touch_node( node, a_item );
    /* hop_start 0 comes from firmware too old to report it. */
    if( 0U != a_frame->hop_start && a_frame->hop_start >= a_frame->hop_limit )
        node->hops = (uint8_t)( a_frame->hop_start - a_frame->hop_limit );
    if( !a_frame->decrypted )
        return;
    ++node->decoded;
    node->last_port = a_frame->port;
    if( a_frame->has_user )
    {
        node->has_user = true;
        snprintf( node->long_name, sizeof( node->long_name ), "%s", a_frame->long_name );
        snprintf( node->short_name, sizeof( node->short_name ), "%s", a_frame->short_name );
        node->hw_model = a_frame->hw_model;
        node->role = a_frame->role;
    }
    if( a_frame->has_position )
    {
        node->has_position = true;
        node->latitude = (double)a_frame->latitude_i * 1e-7;
        node->longitude = (double)a_frame->longitude_i * 1e-7;
        node->altitude_m = a_frame->altitude_m;
    }
    if( a_frame->has_device_metrics )
    {
        node->has_metrics = true;
        node->battery_level = a_frame->battery_level;
        node->voltage = a_frame->voltage;
        node->channel_utilization = a_frame->channel_utilization;
        node->air_util_tx = a_frame->air_util_tx;
    }
    if( a_frame->has_environment )
    {
        node->has_environment = true;
        node->temperature_c = a_frame->temperature_c;
        node->humidity = a_frame->humidity;
        node->pressure_hpa = a_frame->pressure_hpa;
    }
}

static void update_lorawan_node( const lora_frame_t *a_frame, const radio_item_t *a_item )
{
    const bool join = 0U == a_frame->mtype;
    lora_node_t *node = find_node( join ? LORA_NODE_LORAWAN_JOIN : LORA_NODE_LORAWAN,
                                   join ? a_frame->dev_eui : a_frame->dev_addr,
                                   true,
                                   a_item->us );
    touch_node( node, a_item );
    if( !join )
    {
        node->fcnt = a_frame->fcnt;
        node->fport = a_frame->fport;
    }
}

/* ---------- journal (main task) ---------- */

typedef struct
{
    char *text;
    size_t length;
    size_t capacity;
    bool overflow;
} line_t;

static void put( line_t *a_line, const char *a_format, ... )
    __attribute__( ( format( printf, 2, 3 ) ) );
static void put( line_t *a_line, const char *a_format, ... )
{
    if( a_line->overflow )
        return;
    va_list arguments;
    va_start( arguments, a_format );
    const int written = vsnprintf(
        a_line->text + a_line->length, a_line->capacity - a_line->length, a_format, arguments );
    va_end( arguments );
    if( written < 0 || (size_t)written >= a_line->capacity - a_line->length )
        a_line->overflow = true;
    else
        a_line->length += (size_t)written;
}

static void put_string( line_t *a_line, const char *a_key, const char *a_value )
{
    put( a_line, ",\"%s\":\"", a_key );
    for( const unsigned char *cursor = (const unsigned char *)a_value; '\0' != *cursor; ++cursor )
    {
        if( '"' == *cursor || '\\' == *cursor )
            put( a_line, "\\%c", *cursor );
        else if( *cursor < 0x20U )
            put( a_line, "\\u%04x", *cursor );
        else
            put( a_line, "%c", *cursor );
    }
    put( a_line, "\"" );
}

static void put_float( line_t *a_line, const char *a_key, float a_value, int a_decimals )
{
    /* JSON has no NaN or infinity. */
    if( a_value == a_value && a_value < 1e9f && a_value > -1e9f )
        put( a_line, ",\"%s\":%.*f", a_key, a_decimals, (double)a_value );
}

static void journal_line( const lora_frame_t *a_frame, bool a_decoded, const radio_item_t *a_item )
{
    if( NULL == journal || NULL == line )
        return;
    line_t out = { line, 0U, LORA_LINE_BYTES, false };
    put( &out, "{\"schema\":1,\"type\":\"lora_packet\"" );
    time_t utc = 0;
    if( time_service_get( &utc ) )
        put( &out, ",\"utc\":%lld", (long long)utc );
    gps_snapshot_t gps = { 0 };
    if( gps_snapshot_get( &gps ) && gps.location_valid && gps.location_age_ms <= LORA_FIX_FRESH_MS )
        put( &out, ",\"lat\":%.7f,\"lon\":%.7f", gps.latitude_deg, gps.longitude_deg );
    put( &out,
         ",\"freq_hz\":%" PRIu32 ",\"sf\":%u,\"bw_khz\":%u,\"rssi\":%d,\"snr\":%.2f,\"len\":%u",
         a_item->frequency_hz,
         (unsigned)a_item->spreading_factor,
         (unsigned)a_item->bandwidth_khz,
         (int)a_item->packet.rssi_dbm,
         (double)a_item->packet.snr_db,
         (unsigned)a_item->packet.length );
    put_string( &out, "listen", a_item->name );

    if( a_decoded && LORA_PROTO_MESHTASTIC == a_frame->proto )
    {
        put( &out, ",\"proto\":\"meshtastic\",\"from\":\"!%08" PRIx32 "\"", a_frame->from );
        if( LORA_MESH_BROADCAST == a_frame->to )
            put( &out, ",\"to\":\"broadcast\"" );
        else
            put( &out, ",\"to\":\"!%08" PRIx32 "\"", a_frame->to );
        put( &out,
             ",\"id\":%" PRIu32 ",\"hop_limit\":%u,\"hop_start\":%u,\"want_ack\":%s,"
             "\"via_mqtt\":%s,\"channel\":%u,\"next_hop\":%u,\"relay\":%u,\"decoded\":%s",
             a_frame->id,
             (unsigned)a_frame->hop_limit,
             (unsigned)a_frame->hop_start,
             a_frame->want_ack ? "true" : "false",
             a_frame->via_mqtt ? "true" : "false",
             (unsigned)a_frame->channel_hash,
             (unsigned)a_frame->next_hop,
             (unsigned)a_frame->relay_node,
             a_frame->decrypted ? "true" : "false" );
        if( a_frame->decrypted )
        {
            put( &out, ",\"port\":%" PRIu32, a_frame->port );
            const char *port = lora_port_name( a_frame->port );
            if( NULL != port )
                put_string( &out, "port_name", port );
            if( LORA_PORT_TEXT == a_frame->port )
                put( &out, ",\"text_len\":%u", (unsigned)a_frame->payload_length );
            if( a_frame->has_position )
                put( &out,
                     ",\"node_lat\":%.7f,\"node_lon\":%.7f,\"node_alt\":%" PRId32
                     ",\"precision_bits\":%" PRIu32,
                     (double)a_frame->latitude_i * 1e-7,
                     (double)a_frame->longitude_i * 1e-7,
                     a_frame->altitude_m,
                     a_frame->precision_bits );
            if( a_frame->has_user )
            {
                put_string( &out, "user_id", a_frame->user_id );
                put_string( &out, "long_name", a_frame->long_name );
                put_string( &out, "short_name", a_frame->short_name );
                put( &out,
                     ",\"hw_model\":%" PRIu32 ",\"role\":%" PRIu32,
                     a_frame->hw_model,
                     a_frame->role );
            }
            if( a_frame->has_device_metrics )
            {
                put( &out, ",\"battery\":%" PRIu32, a_frame->battery_level );
                put_float( &out, "voltage", a_frame->voltage, 3 );
                put_float( &out, "ch_util", a_frame->channel_utilization, 2 );
                put_float( &out, "air_util_tx", a_frame->air_util_tx, 2 );
                put( &out, ",\"uptime_s\":%" PRIu32, a_frame->uptime_s );
            }
            if( a_frame->has_environment )
            {
                put_float( &out, "temp_c", a_frame->temperature_c, 2 );
                put_float( &out, "humidity", a_frame->humidity, 1 );
                put_float( &out, "pressure_hpa", a_frame->pressure_hpa, 1 );
            }
        }
    }
    else if( a_decoded && LORA_PROTO_LORAWAN == a_frame->proto )
    {
        put( &out, ",\"proto\":\"lorawan\"" );
        put_string( &out, "mtype", lora_mtype_name( a_frame->mtype ) );
        if( 0U == a_frame->mtype )
            put( &out,
                 ",\"join_eui\":\"%016" PRIX64 "\",\"dev_eui\":\"%016" PRIX64 "\",\"dev_nonce\":%u",
                 a_frame->join_eui,
                 a_frame->dev_eui,
                 (unsigned)a_frame->dev_nonce );
        else
        {
            put( &out,
                 ",\"dev_addr\":\"%08" PRIX32 "\",\"fctrl\":%u,\"fcnt\":%u,\"payload_len\":%u",
                 a_frame->dev_addr,
                 (unsigned)a_frame->fctrl,
                 (unsigned)a_frame->fcnt,
                 (unsigned)a_frame->payload_length );
            if( a_frame->fport >= 0 )
                put( &out, ",\"fport\":%d", (int)a_frame->fport );
        }
    }
    else
    {
        put( &out, ",\"proto\":\"unknown\",\"payload_hex\":\"" );
        const size_t shown = a_item->packet.length < 64U ? a_item->packet.length : 64U;
        for( size_t index = 0U; index < shown; ++index )
            put( &out, "%02x", a_item->packet.data[ index ] );
        put( &out, "\"" );
    }
    put( &out, "}\n" );

    if( out.overflow || journal_length + out.length > LORA_JOURNAL_BYTES )
    {
        portENTER_CRITICAL( &lock );
        ++status.dropped;
        portEXIT_CRITICAL( &lock );
        return;
    }
    memcpy( journal + journal_length, out.text, out.length );
    journal_length += out.length;
}

static void segment_path( uint32_t a_segment, char *a_path, size_t a_capacity )
{
    snprintf( a_path, a_capacity, LORA_DIRECTORY "/lora-%08" PRIu32 ".jsonl", a_segment );
}

static void find_segment( void )
{
    uint32_t newest = 0U;
    uint32_t oldest = UINT32_MAX;
    size_t count = 0U;
    DIR *directory = opendir( LORA_DIRECTORY );
    if( NULL != directory )
    {
        struct dirent *entry = NULL;
        while( NULL != ( entry = readdir( directory ) ) )
        {
            unsigned long number = 0UL;
            if( 1 == sscanf( entry->d_name, "lora-%8lu.jsonl", &number ) )
            {
                ++count;
                if( number > newest )
                    newest = (uint32_t)number;
                if( number < oldest )
                    oldest = (uint32_t)number;
            }
        }
        closedir( directory );
    }
    segment = 0U == newest ? 1U : newest;
    while( count > LORA_MAX_SEGMENTS && oldest < newest )
    {
        char path[ 64 ];
        segment_path( oldest++, path, sizeof( path ) );
        if( 0 == unlink( path ) )
            --count;
    }
    segment_known = true;
}

static void flush_journal( int64_t a_now )
{
    if( 0U == journal_length || a_now - flushed_us < LORA_FLUSH_US )
        return;
    flushed_us = a_now;
    if( !storage_is_available() )
    {
        journal_length = 0U;
        return;
    }
    if( 0 != mkdir( LORA_DIRECTORY, 0755 ) && EEXIST != errno )
        return;
    if( !segment_known )
        find_segment();
    char path[ 64 ];
    segment_path( segment, path, sizeof( path ) );
    struct stat info;
    if( 0 == stat( path, &info ) && info.st_size >= (off_t)LORA_SEGMENT_BYTES )
    {
        ++segment;
        if( segment > LORA_MAX_SEGMENTS )
        {
            char oldest[ 64 ];
            segment_path( segment - LORA_MAX_SEGMENTS, oldest, sizeof( oldest ) );
            (void)unlink( oldest );
        }
        segment_path( segment, path, sizeof( path ) );
    }
    FILE *file = fopen( path, "a" );
    if( NULL == file )
    {
        ESP_LOGW( TAG, "open %s failed: errno=%d", path, errno );
        segment_known = false;
        return;
    }
    const size_t written = fwrite( journal, 1U, journal_length, file );
    fclose( file );
    uint32_t lines = 0U;
    for( size_t index = 0U; index < written; ++index )
        if( '\n' == journal[ index ] )
            ++lines;
    portENTER_CRITICAL( &lock );
    status.journaled += lines;
    portEXIT_CRITICAL( &lock );
    journal_length = 0U;
}

/* ---------- processing (main task) ---------- */

static void count_rate( int64_t a_now )
{
    const int64_t minute = a_now / 60000000LL;
    if( 0 == rate_minute )
        rate_minute = minute;
    while( rate_minute < minute )
    {
        memmove( rate_bins, rate_bins + 1, sizeof( rate_bins ) - sizeof( rate_bins[ 0 ] ) );
        rate_bins[ LORA_RATE_HISTORY - 1U ] = 0U;
        ++rate_minute;
        if( minute - rate_minute > (int64_t)LORA_RATE_HISTORY )
        {
            memset( rate_bins, 0, sizeof( rate_bins ) );
            rate_minute = minute;
        }
    }
}

/**
 * @brief Whether this Meshtastic message (sender and packet id) was already heard recently.
 * @details Meshtastic nodes rebroadcast each other's packets, so one message often arrives
 *          more than once. Packet ids are random, so the same pair much later is a new message.
 *          A message not seen before is remembered.
 */
static bool mesh_repeat( uint32_t a_from, uint32_t a_id, int64_t a_us )
{
    if( 0U == a_id )
        return false;
    for( size_t index = 0U; index < LORA_SEEN_MAX; ++index )
    {
        const lora_seen_t *entry = &seen[ index ];
        if( 0 != entry->us && entry->from == a_from && entry->id == a_id &&
            a_us - entry->us < LORA_REPEAT_US )
            return true;
    }
    seen[ seen_head ] = ( lora_seen_t ){ .from = a_from, .id = a_id, .us = a_us };
    seen_head = ( seen_head + 1U ) % LORA_SEEN_MAX;
    return false;
}

static void process( const radio_item_t *a_item )
{
    lora_frame_t frame;
    bool decoded = false;
    if( LORA_PROTO_MESHTASTIC == a_item->proto )
        decoded = lora_decode_meshtastic(
            a_item->packet.data, a_item->packet.length, a_item->mesh_hash, &frame );
    else if( LORA_PROTO_LORAWAN == a_item->proto )
        decoded = lora_decode_lorawan( a_item->packet.data, a_item->packet.length, &frame );
    if( !decoded )
        memset( &frame, 0, sizeof( frame ) );

    /* A rebroadcast of a message already heard is counted, and otherwise ignored: it adds no
       node, packet, rate or journal line. */
    if( decoded && LORA_PROTO_MESHTASTIC == frame.proto &&
        mesh_repeat( frame.from, frame.id, a_item->us ) )
    {
        portENTER_CRITICAL( &lock );
        ++status.repeats;
        portEXIT_CRITICAL( &lock );
        return;
    }

    if( decoded && LORA_PROTO_MESHTASTIC == frame.proto )
        update_mesh_node( &frame, a_item );
    else if( decoded && LORA_PROTO_LORAWAN == frame.proto )
        update_lorawan_node( &frame, a_item );

    lora_recent_t *entry = &recent[ recent_head ];
    recent_head = ( recent_head + 1U ) % LORA_RECENT_MAX;
    if( recent_count < LORA_RECENT_MAX )
        ++recent_count;
    *entry = ( lora_recent_t ){
        .us = a_item->us,
        .proto = decoded ? frame.proto : LORA_PROTO_UNKNOWN,
        .from = LORA_PROTO_MESHTASTIC == frame.proto ? frame.from
                : 0U == frame.mtype                  ? frame.dev_eui
                                                     : frame.dev_addr,
        .to = frame.to,
        .port = frame.port,
        .decrypted = frame.decrypted,
        .mtype = frame.mtype,
        .rssi = a_item->packet.rssi_dbm,
        .snr = a_item->packet.snr_db,
        .length = a_item->packet.length,
        .hops = 0U != frame.hop_start && frame.hop_start >= frame.hop_limit
                    ? (uint8_t)( frame.hop_start - frame.hop_limit )
                    : 0xFFU,
        .target = a_item->name,
    };

    count_rate( a_item->us );
    if( rate_bins[ LORA_RATE_HISTORY - 1U ] < UINT16_MAX )
        ++rate_bins[ LORA_RATE_HISTORY - 1U ];

    lora_settings_t current;
    portENTER_CRITICAL( &lock );
    current = settings;
    ++status.packets;
    if( frame.decrypted )
        ++status.decoded;
    status.last_packet_us = a_item->us;
    status.nodes = node_count;
    portEXIT_CRITICAL( &lock );
    if( current.journal && !a_item->injected )
        journal_line( &frame, decoded, a_item );
    ++generation;
}

void lora_service_poll( void )
{
    if( NULL == radio_queue )
        return;
    const int64_t now = esp_timer_get_time();
    count_rate( now );
    radio_item_t *item = NULL;
    for( size_t count = 0U;
         count < LORA_POLL_PER_CALL && pdTRUE == xQueueReceive( radio_queue, &item, 0 );
         ++count )
    {
        process( item );
        heap_caps_free( item );
    }
    flush_journal( now );
}

/* ---------- public ---------- */

static bool settings_valid( const lora_settings_t *a_settings )
{
    return NULL != a_settings && a_settings->plan < LORA_PLAN_COUNT;
}

static void load_settings( void )
{
    settings = ( lora_settings_t ){
        .enabled = true,
        .plan = LORA_PLAN_LONG_FAST,
        .journal = true,
    };
    lora_settings_record_t record;
    size_t length = 0U;
    if( ESP_OK == system_store_read( LORA_SETTINGS_KEY, &record, sizeof( record ), &length ) &&
        sizeof( record ) == length && LORA_SETTINGS_VERSION == record.version &&
        settings_valid( &record.settings ) )
        settings = record.settings;
}

void lora_service_status( lora_status_t *a_status )
{
    portENTER_CRITICAL( &lock );
    *a_status = status;
    portEXIT_CRITICAL( &lock );
    a_status->nodes = node_count;
}

void lora_service_settings( lora_settings_t *a_settings )
{
    portENTER_CRITICAL( &lock );
    *a_settings = settings;
    portEXIT_CRITICAL( &lock );
}

esp_err_t lora_service_set_settings( const lora_settings_t *a_settings )
{
    if( !settings_valid( a_settings ) )
        return ESP_ERR_INVALID_ARG;
    lora_settings_record_t record;
    memset( &record, 0, sizeof( record ) );
    record.settings = *a_settings;
    record.version = LORA_SETTINGS_VERSION;
    const esp_err_t result = system_store_write( LORA_SETTINGS_KEY, &record, sizeof( record ) );
    portENTER_CRITICAL( &lock );
    settings = *a_settings;
    ++settings_generation;
    portEXIT_CRITICAL( &lock );
    if( NULL != radio_task )
        xTaskNotifyGive( radio_task );
    return result;
}

const char *lora_service_plan_name( lora_plan_t a_plan )
{
    return a_plan < LORA_PLAN_COUNT ? plan_names[ a_plan ] : "?";
}

uint32_t lora_service_generation( void )
{
    return generation;
}

static int newest_first( const void *a_left, const void *a_right )
{
    const int64_t left = ( (const lora_node_t *)a_left )->last_us;
    const int64_t right = ( (const lora_node_t *)a_right )->last_us;
    return left == right ? 0 : ( left > right ? -1 : 1 );
}

size_t lora_service_nodes( lora_node_t *a_out, size_t a_capacity )
{
    if( NULL == a_out || NULL == nodes )
        return 0U;
    /* Sort the table itself so the copy keeps the newest when a_capacity is small. */
    qsort( nodes, node_count, sizeof( nodes[ 0 ] ), newest_first );
    const size_t count = node_count < a_capacity ? node_count : a_capacity;
    memcpy( a_out, nodes, count * sizeof( nodes[ 0 ] ) );
    return count;
}

bool lora_service_node( lora_node_kind_t a_kind, uint64_t a_id, lora_node_t *a_out )
{
    if( NULL == nodes )
        return false;
    const lora_node_t *node = find_node( a_kind, a_id, false, 0 );
    if( NULL == node || NULL == a_out )
        return NULL != node;
    *a_out = *node;
    return true;
}

size_t lora_service_recent( lora_recent_t *a_out, size_t a_capacity )
{
    size_t count = 0U;
    for( ; count < recent_count && count < a_capacity; ++count )
        a_out[ count ] = recent[ ( recent_head + LORA_RECENT_MAX - 1U - count ) % LORA_RECENT_MAX ];
    return count;
}

void lora_service_rate_history( uint16_t a_out[ LORA_RATE_HISTORY ] )
{
    count_rate( esp_timer_get_time() );
    memcpy( a_out, rate_bins, sizeof( rate_bins ) );
}

esp_err_t lora_service_request_sweep( void )
{
    esp_err_t result = ESP_OK;
    portENTER_CRITICAL( &lock );
    if( LORA_STATE_LISTENING != status.state || NULL == radio_task )
        result = ESP_ERR_INVALID_STATE;
    else
    {
        sweep_requested = true;
        sweep_running = true;
    }
    portEXIT_CRITICAL( &lock );
    if( ESP_OK == result )
        xTaskNotifyGive( radio_task );
    return result;
}

bool lora_service_sweep( int16_t a_out[ LORA_SWEEP_SLOTS ], int64_t *a_age_us, bool *a_running )
{
    portENTER_CRITICAL( &lock );
    const bool have = 0 != sweep_done_us;
    if( have && NULL != a_out )
        memcpy( a_out, sweep_dbm, sizeof( sweep_dbm ) );
    const int64_t done = sweep_done_us;
    const bool running = sweep_running;
    portEXIT_CRITICAL( &lock );
    if( NULL != a_age_us )
        *a_age_us = have ? esp_timer_get_time() - done : 0;
    if( NULL != a_running )
        *a_running = running;
    return have;
}

void lora_service_clear_nodes( void )
{
    node_count = 0U;
    recent_count = 0U;
    recent_head = 0U;
    ++generation;
}

void lora_service_node_label( const lora_node_t *a_node, char *a_out, size_t a_capacity )
{
    switch( a_node->kind )
    {
        case LORA_NODE_MESH:
            snprintf( a_out, a_capacity, "!%08" PRIx32, (uint32_t)a_node->id );
            break;
        case LORA_NODE_LORAWAN:
            snprintf( a_out, a_capacity, "DevAddr %08" PRIX32, (uint32_t)a_node->id );
            break;
        case LORA_NODE_LORAWAN_JOIN:
        default:
            snprintf( a_out, a_capacity, "DevEUI %016" PRIX64, a_node->id );
            break;
    }
}

#if CONFIG_HOTSPOTTER_SERIAL_CONTROL
static const char *state_name( lora_state_t a_state )
{
    static const char *const names[] = { "off", "starting", "listening", "no_radio", "error" };
    return (unsigned)a_state < 5U ? names[ a_state ] : "?";
}

static void lora_command( int a_argc, char *const a_argv[] )
{
    lora_settings_t updated;
    lora_service_settings( &updated );
    if( a_argc >= 2 && ( 0 == strcmp( a_argv[ 1 ], "on" ) || 0 == strcmp( a_argv[ 1 ], "off" ) ) )
    {
        updated.enabled = 0 == strcmp( a_argv[ 1 ], "on" );
        serial_control_reply( "%s", esp_err_to_name( lora_service_set_settings( &updated ) ) );
        return;
    }
    if( a_argc >= 3 && 0 == strcmp( a_argv[ 1 ], "plan" ) )
    {
        updated.plan = (uint8_t)atoi( a_argv[ 2 ] );
        serial_control_reply( "%s", esp_err_to_name( lora_service_set_settings( &updated ) ) );
        return;
    }
    if( a_argc >= 3 && 0 == strcmp( a_argv[ 1 ], "journal" ) )
    {
        updated.journal = 0 == strcmp( a_argv[ 2 ], "on" );
        serial_control_reply( "%s", esp_err_to_name( lora_service_set_settings( &updated ) ) );
        return;
    }
    if( a_argc >= 2 && 0 == strcmp( a_argv[ 1 ], "sweep" ) )
    {
        esp_err_t result = lora_service_request_sweep();
        if( ESP_OK != result )
        {
            serial_control_reply( "%s", esp_err_to_name( result ) );
            return;
        }
        bool running = true;
        for( int wait = 0; wait < 60 && running; ++wait )
        {
            vTaskDelay( pdMS_TO_TICKS( 50 ) );
            (void)lora_service_sweep( NULL, NULL, &running );
        }
        static int16_t levels[ LORA_SWEEP_SLOTS ];
        if( running || !lora_service_sweep( levels, NULL, NULL ) )
        {
            serial_control_reply( "sweep did not finish" );
            return;
        }
        /* 13 slots (3.25 MHz) per line. */
        for( uint32_t row = 0U; row < LORA_SWEEP_SLOTS; row += 13U )
        {
            char text[ 160 ];
            int length = snprintf( text,
                                   sizeof( text ),
                                   "%" PRIu32 ".%03" PRIu32 ":",
                                   ( 902125000U + row * 250000U ) / 1000000U,
                                   ( ( 902125000U + row * 250000U ) % 1000000U ) / 1000U );
            for( uint32_t slot = row; slot < row + 13U && slot < LORA_SWEEP_SLOTS; ++slot )
                length += snprintf(
                    text + length, sizeof( text ) - (size_t)length, " %d", (int)levels[ slot ] );
            serial_control_reply( "%s", text );
        }
        return;
    }
    if( a_argc >= 3 && 0 == strcmp( a_argv[ 1 ], "inject" ) )
    {
        /* Test aid: process a payload as if the radio received it ("lora inject [wan] <hex>"). */
        const bool lorawan = a_argc >= 4 && 0 == strcmp( a_argv[ 2 ], "wan" );
        const char *hex = a_argv[ lorawan ? 3 : 2 ];
        radio_item_t *item =
            heap_caps_calloc( 1U, sizeof( *item ), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
        if( NULL == item )
        {
            serial_control_reply( "no memory" );
            return;
        }
        size_t length = 0U;
        for( const char *cursor = hex;
             isxdigit( (unsigned char)cursor[ 0 ] ) && isxdigit( (unsigned char)cursor[ 1 ] ) &&
             length < SX1262_MAX_PAYLOAD;
             cursor += 2 )
        {
            const char pair[ 3 ] = { cursor[ 0 ], cursor[ 1 ], '\0' };
            item->packet.data[ length++ ] = (uint8_t)strtoul( pair, NULL, 16 );
        }
        item->packet.length = (uint8_t)length;
        item->packet.rssi_dbm = -85;
        item->packet.snr_db = 4.5f;
        const lora_target_t target = mesh_target( 0U, 0U );
        item->name = lorawan ? "LoRaWAN" : target.name;
        item->proto = lorawan ? LORA_PROTO_LORAWAN : LORA_PROTO_MESHTASTIC;
        item->mesh_hash = target.mesh_hash;
        item->frequency_hz = lorawan ? 903900000U : target.frequency_hz;
        item->spreading_factor = lorawan ? 7U : target.spreading_factor;
        item->bandwidth_khz = lorawan ? 125U : target.bandwidth_khz;
        item->us = esp_timer_get_time();
        item->injected = true;
        if( 0U == length || pdTRUE != xQueueSend( radio_queue, &item, 0 ) )
        {
            heap_caps_free( item );
            serial_control_reply( "rejected" );
            return;
        }
        serial_control_reply( "queued %u bytes", (unsigned)length );
        return;
    }
    if( a_argc >= 2 && 0 == strcmp( a_argv[ 1 ], "wipe" ) )
    {
        /* Delete every journal segment (pending lines too); the node list is kept. */
        journal_length = 0U;
        unsigned removed = 0U;
        DIR *directory = opendir( LORA_DIRECTORY );
        if( NULL != directory )
        {
            struct dirent *entry = NULL;
            char path[ 300 ];
            while( NULL != ( entry = readdir( directory ) ) )
            {
                unsigned long number = 0UL;
                if( 1 != sscanf( entry->d_name, "lora-%8lu.jsonl", &number ) )
                    continue;
                snprintf( path, sizeof( path ), LORA_DIRECTORY "/%s", entry->d_name );
                if( 0 == unlink( path ) )
                    ++removed;
            }
            closedir( directory );
        }
        segment_known = false;
        serial_control_reply( "removed %u segment(s)", removed );
        return;
    }
    if( a_argc >= 2 && 0 == strcmp( a_argv[ 1 ], "clear" ) )
    {
        lora_service_clear_nodes();
        serial_control_reply( "cleared" );
        return;
    }
    if( a_argc >= 2 && 0 == strcmp( a_argv[ 1 ], "nodes" ) )
    {
        static lora_node_t listed[ 24 ];
        const size_t count = lora_service_nodes( listed, 24U );
        const int64_t now = esp_timer_get_time();
        for( size_t index = 0U; index < count; ++index )
        {
            char label[ 32 ];
            lora_service_node_label( &listed[ index ], label, sizeof( label ) );
            serial_control_reply( "%s name=\"%s\" short=\"%s\" hw=%" PRIu32
                                  " hops=%d rssi=%d snr=%.1f pkts=%" PRIu32 " age_s=%lld pos=%s",
                                  label,
                                  listed[ index ].long_name,
                                  listed[ index ].short_name,
                                  listed[ index ].hw_model,
                                  0xFFU == listed[ index ].hops ? -1 : (int)listed[ index ].hops,
                                  (int)listed[ index ].rssi,
                                  (double)listed[ index ].snr,
                                  listed[ index ].packets,
                                  (long long)( ( now - listed[ index ].last_us ) / 1000000LL ),
                                  listed[ index ].has_position ? "yes" : "no" );
        }
        serial_control_reply( "nodes=%u", (unsigned)node_count );
        return;
    }
    if( a_argc >= 2 && 0 == strcmp( a_argv[ 1 ], "recent" ) )
    {
        lora_recent_t listed[ 12 ];
        const size_t count = lora_service_recent( listed, 12U );
        const int64_t now = esp_timer_get_time();
        for( size_t index = 0U; index < count; ++index )
        {
            const char *port = lora_port_name( listed[ index ].port );
            serial_control_reply( "%s from=%08" PRIx64 " port=%s rssi=%d snr=%.1f len=%u "
                                  "hops=%d age_s=%lld",
                                  listed[ index ].target,
                                  listed[ index ].from,
                                  LORA_PROTO_LORAWAN == listed[ index ].proto
                                      ? lora_mtype_name( listed[ index ].mtype )
                                  : listed[ index ].decrypted ? ( NULL != port ? port : "?" )
                                  : LORA_PROTO_UNKNOWN == listed[ index ].proto ? "raw"
                                                                                : "encrypted",
                                  (int)listed[ index ].rssi,
                                  (double)listed[ index ].snr,
                                  (unsigned)listed[ index ].length,
                                  0xFFU == listed[ index ].hops ? -1 : (int)listed[ index ].hops,
                                  (long long)( ( now - listed[ index ].us ) / 1000000LL ) );
        }
        serial_control_reply( "recent=%u", (unsigned)count );
        return;
    }
    lora_status_t snapshot;
    lora_service_status( &snapshot );
    serial_control_reply( "state=%s plan=%u \"%s\" journal=%s target=%s freq=%" PRIu32
                          " sf=%u bw=%u noise=%d",
                          state_name( snapshot.state ),
                          (unsigned)updated.plan,
                          lora_service_plan_name( (lora_plan_t)updated.plan ),
                          updated.journal ? "on" : "off",
                          NULL != snapshot.target ? snapshot.target : "-",
                          snapshot.frequency_hz,
                          (unsigned)snapshot.spreading_factor,
                          (unsigned)snapshot.bandwidth_khz,
                          (int)snapshot.noise_dbm );
    serial_control_reply( "packets=%" PRIu32 " decoded=%" PRIu32 " crc_errors=%" PRIu32
                          " repeats=%" PRIu32 " dropped=%" PRIu32 " journaled=%" PRIu32 " nodes=%u",
                          snapshot.packets,
                          snapshot.decoded,
                          snapshot.crc_errors,
                          snapshot.repeats,
                          snapshot.dropped,
                          snapshot.journaled,
                          (unsigned)snapshot.nodes );
}
#endif

esp_err_t lora_service_init( void )
{
    if( NULL != radio_queue )
        return ESP_OK;
    load_settings();
    nodes =
        heap_caps_calloc( LORA_NODE_MAX, sizeof( *nodes ), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
    journal = heap_caps_malloc( LORA_JOURNAL_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
    line = heap_caps_malloc( LORA_LINE_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
    radio_queue = xQueueCreate( LORA_QUEUE_DEPTH, sizeof( radio_item_t * ) );
    if( NULL == nodes || NULL == journal || NULL == line || NULL == radio_queue )
        return ESP_ERR_NO_MEM;
    status.state = LORA_STATE_STARTING;
#if CONFIG_HOTSPOTTER_SERIAL_CONTROL
    (void)serial_control_register(
        "lora",
        "[on|off|plan <n>|journal on|off|nodes|recent|sweep|clear|wipe|inject [wan] <hex>]: LoRa "
        "scanner",
        lora_command );
#endif
    if( pdPASS !=
        xTaskCreate( radio_main, "lora", LORA_TASK_STACK, NULL, LORA_TASK_PRIORITY, &radio_task ) )
        return ESP_ERR_NO_MEM;
    return ESP_OK;
}
