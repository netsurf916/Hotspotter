/**
    capture_service.c : Background Wi-Fi packet capture to PCAPNG
    Description: The Wi-Fi driver hands every promiscuous frame to capture_service_frame(),
                 which copies it into a preallocated PSRAM slot without blocking; a writer task
                 serializes PCAPNG blocks (one 802.11 + Radiotap interface, Kismet GPS option)
                 into size-capped drive-NNNNNNNN.pcapng segments. The block layout matches
                 RFScout Wardriving, so RFScoutWeb imports both the same way.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "capture_service.h"

#include "services/control/serial_control.h"
#include "services/gps/gps.h"
#include "services/home/home_service.h"
#include "services/storage/persistent_store.h"
#include "services/storage/storage.h"
#include "services/time/time_service.h"
#include "services/wireless/wifi_service.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi_types.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CAPTURE_SETTINGS_KEY "capture/settings"
#define CAPTURE_SETTINGS_VERSION 1U
#define CAPTURE_SLOT_COUNT 96U
#define CAPTURE_SLOT_BYTES 2400U /* Longer frames keep their original length, truncated. */
#define CAPTURE_TASK_STACK 4096U
#define CAPTURE_WRITE_BUFFER ( 16U * 1024U )
#define CAPTURE_SYNC_INTERVAL_US 10000000LL
#define CAPTURE_ERROR_BACKOFF_US 30000000LL
/* Larger than the breadcrumb reserve, so captures give way before the GPS track does. */
#define CAPTURE_FREE_RESERVE ( 256ULL * 1024ULL * 1024ULL )
#define CAPTURE_GPS_FRESH_MS 3000U
#define CAPTURE_LINKTYPE_IEEE802_11_RADIOTAP 127U
#define CAPTURE_RADIOTAP_BYTES 16U
#define CAPTURE_NAME_MAX 32U
#define CAPTURE_REQUEST_TIMEOUT_MS 3000U

typedef struct
{
    uint32_t version;
    capture_settings_t settings;
} capture_settings_record_t;

typedef struct
{
    uint64_t timestamp_us;
    uint16_t captured;
    uint16_t original;
    int8_t rssi;
    int8_t noise_floor;
    uint8_t channel;
    bool gps_valid;
    int32_t latitude_e7;
    int32_t longitude_e7;
    uint8_t payload[ CAPTURE_SLOT_BYTES ];
} capture_slot_t;

typedef enum
{
    WRITER_REQUEST_NONE = 0,
    WRITER_REQUEST_ROTATE,
    WRITER_REQUEST_CLEAR,
    WRITER_REQUEST_CLOSE,
} writer_request_t;

static const char *TAG = "capture";
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static capture_settings_t settings;
static capture_status_t status;
static capture_slot_t *slots;
static QueueHandle_t free_queue;
static QueueHandle_t pending_queue;
static TaskHandle_t writer_task;
static volatile bool accepting;
static volatile bool writer_wants_open;
static volatile writer_request_t writer_request;
static volatile esp_err_t writer_request_result;
static volatile bool writer_failed;
static int64_t error_until_us;

/* Writer-task state. */
static FILE *output;
static char *write_buffer;
static uint8_t frame_scratch[ CAPTURE_RADIOTAP_BYTES + CAPTURE_SLOT_BYTES + 4U ];
static uint32_t next_segment;
static char open_name[ CAPTURE_NAME_MAX ];
static uint64_t open_bytes;
static int64_t last_sync_us;
static uint64_t epoch_origin_us;
static int64_t monotonic_origin_us;

/* GPS snapshot published by the main task for the Wi-Fi callback. */
static bool gps_valid;
static int32_t gps_latitude_e7;
static int32_t gps_longitude_e7;
static int64_t gps_updated_us;

/* Activity: per-second frame counts and per-channel counts over the history window. */
static uint16_t rate_history[ CAPTURE_RATE_HISTORY ];
static uint16_t channel_history[ CAPTURE_RATE_HISTORY ][ CAPTURE_CHANNEL_COUNT ];
static size_t history_head;
static volatile uint32_t second_frames;
static volatile uint32_t second_channels[ CAPTURE_CHANNEL_COUNT ];
static int64_t second_started_us;

/* ---------- helpers ---------- */

static void le16( uint8_t *a_out, uint16_t a_value )
{
    a_out[ 0 ] = (uint8_t)a_value;
    a_out[ 1 ] = (uint8_t)( a_value >> 8 );
}

static void le32( uint8_t *a_out, uint32_t a_value )
{
    for( unsigned index = 0U; index < 4U; ++index )
        a_out[ index ] = (uint8_t)( a_value >> ( 8U * index ) );
}

static void le64( uint8_t *a_out, uint64_t a_value )
{
    le32( a_out, (uint32_t)a_value );
    le32( a_out + 4U, (uint32_t)( a_value >> 32 ) );
}

static bool settings_valid( const capture_settings_t *a_settings )
{
    return NULL != a_settings && a_settings->segment_mib >= 4U && a_settings->segment_mib <= 128U &&
           a_settings->max_segments >= 4U && a_settings->max_segments <= 256U;
}

static void set_state( capture_state_t a_state, const char *a_reason )
{
    portENTER_CRITICAL( &lock );
    status.state = a_state;
    status.reason = NULL != a_reason ? a_reason : "";
    portEXIT_CRITICAL( &lock );
}

static bool parse_segment( const char *a_name, uint32_t *a_number )
{
    unsigned long number = 0UL;
    char tail[ 10 ] = { 0 };
    if( 2 != sscanf( a_name, "drive-%8lu.%9s", &number, tail ) || 0 != strcmp( tail, "pcapng" ) ||
        21U != strlen( a_name ) )
        return false;
    *a_number = (uint32_t)number;
    return true;
}

static void segment_path( const char *a_name, char *a_path, size_t a_capacity )
{
    snprintf( a_path, a_capacity, CAPTURE_DIRECTORY "/%s", a_name );
}

typedef struct
{
    uint32_t count;
    uint32_t oldest;
    uint32_t newest;
    uint64_t bytes;
    bool found;
} segment_scan_t;

static void scan_segments( segment_scan_t *a_scan )
{
    memset( a_scan, 0, sizeof( *a_scan ) );
    DIR *directory = opendir( CAPTURE_DIRECTORY );
    if( NULL == directory )
        return;
    struct dirent *entry = NULL;
    while( NULL != ( entry = readdir( directory ) ) )
    {
        uint32_t number = 0U;
        if( !parse_segment( entry->d_name, &number ) )
            continue;
        char path[ 64 ];
        segment_path( entry->d_name, path, sizeof( path ) );
        struct stat info;
        if( 0 == stat( path, &info ) )
            a_scan->bytes += (uint64_t)info.st_size;
        if( !a_scan->found || number < a_scan->oldest )
            a_scan->oldest = number;
        if( !a_scan->found || number > a_scan->newest )
            a_scan->newest = number;
        a_scan->found = true;
        ++a_scan->count;
    }
    closedir( directory );
}

static bool remove_oldest( void )
{
    segment_scan_t scan;
    scan_segments( &scan );
    if( !scan.found || 0U == scan.count )
        return false;
    char name[ CAPTURE_NAME_MAX ];
    snprintf( name, sizeof( name ), "drive-%08" PRIu32 ".pcapng", scan.oldest );
    if( 0 == strcmp( name, open_name ) )
        return false;
    char path[ 64 ];
    segment_path( name, path, sizeof( path ) );
    const bool removed = 0 == unlink( path );
    if( removed )
        ESP_LOGI( TAG, "retention removed %s", name );
    return removed;
}

/* Make room for one more full segment: count limit and free-space reserve. */
static bool make_room( void )
{
    for( unsigned attempt = 0U; attempt < 300U; ++attempt )
    {
        segment_scan_t scan;
        scan_segments( &scan );
        uint64_t total = 0U;
        uint64_t free_bytes = 0U;
        if( ESP_OK != storage_get_capacity( &total, &free_bytes ) )
            return false;
        const uint64_t needed =
            CAPTURE_FREE_RESERVE + (uint64_t)settings.segment_mib * 1024ULL * 1024ULL;
        if( scan.count < settings.max_segments && free_bytes >= needed )
            return true;
        if( !remove_oldest() )
            return free_bytes >= needed;
    }
    return false;
}

static bool write_bytes( const void *a_data, size_t a_length )
{
    if( 0U == a_length )
        return true;
    if( 1U != fwrite( a_data, a_length, 1U, output ) )
        return false;
    open_bytes += a_length;
    return true;
}

static bool write_headers( void )
{
    /* Section Header Block with a shb_userappl option naming the writer. */
    static const char application[] = "Hotspotter";
    const uint32_t application_length = sizeof( application ) - 1U;
    const uint32_t padded = ( application_length + 3U ) & ~3U;
    const uint32_t total = 28U + 4U + padded + 4U;
    uint8_t block[ 24 ] = { 0 };
    le32( block, 0x0A0D0D0AU );
    le32( block + 4U, total );
    le32( block + 8U, 0x1A2B3C4DU );
    le16( block + 12U, 1U );
    le16( block + 14U, 0U );
    le64( block + 16U, UINT64_MAX );
    uint8_t option[ 4 ];
    le16( option, 4U ); /* shb_userappl */
    le16( option + 2U, (uint16_t)application_length );
    const uint8_t zero[ 4 ] = { 0 };
    uint8_t trailer[ 4 ];
    le32( trailer, total );
    if( !write_bytes( block, sizeof( block ) ) || !write_bytes( option, sizeof( option ) ) ||
        !write_bytes( application, application_length ) ||
        !write_bytes( zero, padded - application_length ) || !write_bytes( zero, 4U ) ||
        !write_bytes( trailer, sizeof( trailer ) ) )
        return false;

    uint8_t interface[ 20 ] = { 0 };
    le32( interface, 1U );
    le32( interface + 4U, sizeof( interface ) );
    le16( interface + 8U, CAPTURE_LINKTYPE_IEEE802_11_RADIOTAP );
    le32( interface + 12U, CAPTURE_SLOT_BYTES + CAPTURE_RADIOTAP_BYTES );
    le32( interface + 16U, sizeof( interface ) );
    return write_bytes( interface, sizeof( interface ) );
}

static void close_segment( void )
{
    if( NULL == output )
        return;
    (void)fflush( output );
    (void)fsync( fileno( output ) );
    fclose( output );
    output = NULL;
    ESP_LOGI( TAG, "closed %s (%" PRIu64 " bytes)", open_name, open_bytes );
    portENTER_CRITICAL( &lock );
    open_name[ 0 ] = '\0';
    status.segment_bytes = 0U;
    portEXIT_CRITICAL( &lock );
    open_bytes = 0U;
}

static bool open_segment( void )
{
    if( 0 != mkdir( CAPTURE_DIRECTORY, 0755 ) && EEXIST != errno )
        return false;
    segment_scan_t scan;
    scan_segments( &scan );
    if( scan.found && scan.newest >= next_segment )
        next_segment = scan.newest + 1U;
    if( 0U == next_segment )
        next_segment = 1U;
    if( !make_room() )
    {
        ESP_LOGW( TAG, "no room on the card for another segment" );
        return false;
    }
    char name[ CAPTURE_NAME_MAX ];
    snprintf( name, sizeof( name ), "drive-%08" PRIu32 ".pcapng", next_segment );
    char path[ 64 ];
    segment_path( name, path, sizeof( path ) );
    output = fopen( path, "wb" );
    if( NULL == output )
        return false;
    if( NULL != write_buffer )
        (void)setvbuf( output, write_buffer, _IOFBF, CAPTURE_WRITE_BUFFER );
    open_bytes = 0U;
    portENTER_CRITICAL( &lock );
    snprintf( open_name, sizeof( open_name ), "%s", name );
    status.segment_number = next_segment;
    portEXIT_CRITICAL( &lock );
    ++next_segment;
    last_sync_us = esp_timer_get_time();
    if( !write_headers() )
    {
        close_segment();
        return false;
    }
    ESP_LOGI( TAG, "recording %s", name );
    return true;
}

static bool write_packet( const capture_slot_t *a_slot )
{
    /* Radiotap: flags (FCS included), channel, antenna signal, antenna noise. */
    uint8_t *frame = frame_scratch;
    memset( frame, 0, CAPTURE_RADIOTAP_BYTES );
    le16( frame + 2U, CAPTURE_RADIOTAP_BYTES );
    le32( frame + 4U, ( 1U << 1U ) | ( 1U << 3U ) | ( 1U << 5U ) | ( 1U << 6U ) );
    frame[ 8 ] = a_slot->captured == a_slot->original ? 0x10U : 0x00U;
    const uint16_t frequency =
        14U == a_slot->channel ? 2484U : (uint16_t)( 2407U + a_slot->channel * 5U );
    le16( frame + 10U, frequency );
    le16( frame + 12U, 0x0080U );
    frame[ 14 ] = (uint8_t)a_slot->rssi;
    frame[ 15 ] = (uint8_t)a_slot->noise_floor;
    memcpy( frame + CAPTURE_RADIOTAP_BYTES, a_slot->payload, a_slot->captured );
    const uint32_t captured = CAPTURE_RADIOTAP_BYTES + a_slot->captured;
    const uint32_t original = CAPTURE_RADIOTAP_BYTES + a_slot->original;
    const uint32_t padded = ( captured + 3U ) & ~3U;

    uint8_t gps_option[ 24 ] = { 0 };
    const uint32_t options = a_slot->gps_valid ? 28U : 0U;
    if( a_slot->gps_valid )
    {
        /* Kismet PCAPNG custom option 2989, PEN 55922, GPS v1 (lon, lat as Fixed3_7). */
        le16( gps_option, 2989U );
        le16( gps_option + 2U, 20U );
        le32( gps_option + 4U, 55922U );
        gps_option[ 8 ] = 0x47U;
        gps_option[ 9 ] = 1U;
        le16( gps_option + 10U, 16U );
        le32( gps_option + 12U, 0x06U );
        le32( gps_option + 16U, (uint32_t)( (int64_t)a_slot->longitude_e7 + 1800000000LL ) );
        le32( gps_option + 20U, (uint32_t)( (int64_t)a_slot->latitude_e7 + 1800000000LL ) );
    }
    const uint32_t length = 32U + padded + options;
    const uint64_t limit = (uint64_t)settings.segment_mib * 1024ULL * 1024ULL;
    if( open_bytes + length > limit )
    {
        close_segment();
        if( !open_segment() )
            return false;
    }
    uint8_t header[ 28 ] = { 0 };
    le32( header, 6U );
    le32( header + 4U, length );
    le32( header + 8U, 0U );
    le32( header + 12U, (uint32_t)( a_slot->timestamp_us >> 32 ) );
    le32( header + 16U, (uint32_t)a_slot->timestamp_us );
    le32( header + 20U, captured );
    le32( header + 24U, original );
    const uint8_t zero[ 4 ] = { 0 };
    uint8_t tail[ 4 ];
    le32( tail, length );
    if( !write_bytes( header, sizeof( header ) ) || !write_bytes( frame, captured ) ||
        !write_bytes( zero, padded - captured ) )
        return false;
    if( a_slot->gps_valid && ( !write_bytes( gps_option, sizeof( gps_option ) ) ||
                               !write_bytes( zero, sizeof( zero ) ) ) )
        return false;
    if( !write_bytes( tail, sizeof( tail ) ) )
        return false;
    portENTER_CRITICAL( &lock );
    ++status.frames_saved;
    status.segment_bytes = open_bytes;
    portEXIT_CRITICAL( &lock );
    return true;
}

static void drain_pending( bool a_write )
{
    capture_slot_t *slot = NULL;
    while( pdTRUE == xQueueReceive( pending_queue, &slot, 0 ) )
    {
        if( a_write && NULL != output && !writer_failed )
        {
            if( !write_packet( slot ) )
                writer_failed = true;
        }
        else
        {
            portENTER_CRITICAL( &lock );
            ++status.frames_dropped;
            portEXIT_CRITICAL( &lock );
        }
        (void)xQueueSend( free_queue, &slot, 0 );
    }
}

static esp_err_t clear_segments( void )
{
    close_segment();
    DIR *directory = opendir( CAPTURE_DIRECTORY );
    if( NULL == directory )
        return ESP_OK;
    esp_err_t result = ESP_OK;
    struct dirent *entry = NULL;
    while( NULL != ( entry = readdir( directory ) ) )
    {
        uint32_t number = 0U;
        if( !parse_segment( entry->d_name, &number ) )
            continue;
        char path[ 64 ];
        segment_path( entry->d_name, path, sizeof( path ) );
        if( 0 != unlink( path ) )
            result = ESP_FAIL;
    }
    closedir( directory );
    return result;
}

static void writer_main( void *a_context )
{
    (void)a_context;
    for( ;; )
    {
        capture_slot_t *slot = NULL;
        if( pdTRUE == xQueueReceive( pending_queue, &slot, pdMS_TO_TICKS( 100U ) ) )
        {
            if( NULL == output && writer_wants_open && !writer_failed && !open_segment() )
                writer_failed = true;
            if( NULL != output && !writer_failed && !write_packet( slot ) )
                writer_failed = true;
            else if( NULL == output )
            {
                portENTER_CRITICAL( &lock );
                ++status.frames_dropped;
                portEXIT_CRITICAL( &lock );
            }
            (void)xQueueSend( free_queue, &slot, 0 );
        }

        const writer_request_t request = writer_request;
        if( WRITER_REQUEST_NONE != request )
        {
            drain_pending( WRITER_REQUEST_CLOSE != request );
            esp_err_t result = ESP_OK;
            if( WRITER_REQUEST_ROTATE == request )
            {
                result = NULL != output ? ESP_OK : ESP_ERR_INVALID_STATE;
                close_segment();
            }
            else if( WRITER_REQUEST_CLEAR == request )
                result = clear_segments();
            else
                close_segment();
            writer_request_result = result;
            writer_request = WRITER_REQUEST_NONE;
        }

        if( writer_failed && NULL != output )
            close_segment();
        if( !writer_wants_open && NULL != output && 0U == uxQueueMessagesWaiting( pending_queue ) )
            close_segment();

        const int64_t now = esp_timer_get_time();
        if( NULL != output && now - last_sync_us >= CAPTURE_SYNC_INTERVAL_US )
        {
            last_sync_us = now;
            if( 0 != fflush( output ) || 0 != fsync( fileno( output ) ) )
                writer_failed = true;
        }
    }
}

static esp_err_t writer_call( writer_request_t a_request )
{
    if( NULL == writer_task )
        return ESP_ERR_INVALID_STATE;
    writer_request_result = ESP_ERR_TIMEOUT;
    writer_request = a_request;
    const int64_t deadline = esp_timer_get_time() + (int64_t)CAPTURE_REQUEST_TIMEOUT_MS * 1000LL;
    while( WRITER_REQUEST_NONE != writer_request && esp_timer_get_time() < deadline )
        vTaskDelay( pdMS_TO_TICKS( 10U ) );
    return WRITER_REQUEST_NONE == writer_request ? writer_request_result : ESP_ERR_TIMEOUT;
}

/* ---------- radio callback ---------- */

void capture_service_frame( const void *a_packet, int a_type )
{
    const wifi_promiscuous_pkt_t *packet = a_packet;
    if( NULL == packet || !accepting )
        return;
    const uint8_t channel = (uint8_t)packet->rx_ctrl.channel;
    ++second_frames;
    if( channel >= 1U && channel <= CAPTURE_CHANNEL_COUNT )
        ++second_channels[ channel - 1U ];

    /* sig_len includes the four-byte FCS. */
    uint32_t length = packet->rx_ctrl.sig_len;
    capture_slot_t *slot = NULL;
    if( 0U == length || pdTRUE != xQueueReceive( free_queue, &slot, 0 ) )
    {
        portENTER_CRITICAL_ISR( &lock );
        ++status.frames_seen;
        ++status.frames_dropped;
        portEXIT_CRITICAL_ISR( &lock );
        return;
    }
    slot->original = (uint16_t)( length > UINT16_MAX ? UINT16_MAX : length );
    slot->captured = (uint16_t)( length > CAPTURE_SLOT_BYTES ? CAPTURE_SLOT_BYTES : length );
    slot->rssi = (int8_t)packet->rx_ctrl.rssi;
    slot->noise_floor = (int8_t)packet->rx_ctrl.noise_floor;
    slot->channel = channel;
    slot->timestamp_us = epoch_origin_us + (uint64_t)( esp_timer_get_time() - monotonic_origin_us );
    memcpy( slot->payload, packet->payload, slot->captured );

    portENTER_CRITICAL_ISR( &lock );
    ++status.frames_seen;
    if( WIFI_PKT_MGMT == a_type )
        ++status.management;
    else if( WIFI_PKT_DATA == a_type )
        ++status.data;
    else if( WIFI_PKT_CTRL == a_type )
        ++status.control;
    status.channel = channel;
    const int64_t gps_age_us = esp_timer_get_time() - gps_updated_us;
    slot->gps_valid =
        settings.gps_tagging && gps_valid && gps_age_us >= 0 && gps_age_us < 2000000LL;
    slot->latitude_e7 = gps_latitude_e7;
    slot->longitude_e7 = gps_longitude_e7;
    portEXIT_CRITICAL_ISR( &lock );

    if( pdTRUE != xQueueSend( pending_queue, &slot, 0 ) )
    {
        (void)xQueueSend( free_queue, &slot, 0 );
        portENTER_CRITICAL_ISR( &lock );
        ++status.frames_dropped;
        portEXIT_CRITICAL_ISR( &lock );
    }
}

/* ---------- main task ---------- */

static void roll_history( void )
{
    const int64_t now = esp_timer_get_time();
    if( now - second_started_us < 1000000LL )
        return;
    second_started_us = now;
    const uint32_t frames = second_frames;
    second_frames = 0U;
    portENTER_CRITICAL( &lock );
    history_head = ( history_head + 1U ) % CAPTURE_RATE_HISTORY;
    rate_history[ history_head ] = (uint16_t)( frames > UINT16_MAX ? UINT16_MAX : frames );
    for( size_t channel = 0U; channel < CAPTURE_CHANNEL_COUNT; ++channel )
    {
        const uint32_t count = second_channels[ channel ];
        second_channels[ channel ] = 0U;
        channel_history[ history_head ][ channel ] =
            (uint16_t)( count > UINT16_MAX ? UINT16_MAX : count );
    }
    status.rate_per_second = frames;
    portEXIT_CRITICAL( &lock );
}

static void publish_gps( void )
{
    gps_snapshot_t gps = { 0 };
    const bool fresh = gps_snapshot_get( &gps ) && gps.location_valid &&
                       gps.location_age_ms <= CAPTURE_GPS_FRESH_MS;
    portENTER_CRITICAL( &lock );
    gps_valid = fresh;
    if( fresh )
    {
        gps_latitude_e7 = (int32_t)( gps.latitude_deg * 10000000.0 );
        gps_longitude_e7 = (int32_t)( gps.longitude_deg * 10000000.0 );
    }
    gps_updated_us = esp_timer_get_time();
    portEXIT_CRITICAL( &lock );
}

static void refresh_storage_totals( void )
{
    static int64_t last_us;
    const int64_t now = esp_timer_get_time();
    if( now - last_us < 5000000LL )
        return;
    last_us = now;
    segment_scan_t scan = { 0 };
    if( storage_is_available() )
        scan_segments( &scan );
    portENTER_CRITICAL( &lock );
    status.segment_count = scan.count;
    status.total_bytes = scan.bytes;
    portEXIT_CRITICAL( &lock );
}

void capture_service_poll( void )
{
    if( NULL == writer_task )
        return;
    roll_history();
    publish_gps();
    refresh_storage_totals();

    hotspotter_wifi_status_t wifi;
    wifi_service_status( &wifi );
    const bool radio_busy =
        HOTSPOTTER_WIFI_CONNECTING == wifi.state || HOTSPOTTER_WIFI_CONNECTED == wifi.state;
    const int64_t now = esp_timer_get_time();

    if( writer_failed )
    {
        writer_failed = false;
        error_until_us = now + CAPTURE_ERROR_BACKOFF_US;
        ESP_LOGW( TAG, "storage write failed; retrying in 30 s" );
    }

    capture_state_t state = CAPTURE_STATE_RECORDING;
    const char *reason = "";
    if( !settings.enabled )
    {
        state = CAPTURE_STATE_OFF;
    }
    else if( !storage_is_available() )
    {
        state = CAPTURE_STATE_WAITING;
        reason = "No SD card";
    }
    else if( !time_service_valid() )
    {
        state = CAPTURE_STATE_WAITING;
        reason = "Waiting for GPS or network time";
    }
    else if( now < error_until_us )
    {
        state = CAPTURE_STATE_ERROR;
        reason = "Card write failed; retrying";
    }
    else if( settings.pause_at_home && home_service_present() )
    {
        state = CAPTURE_STATE_PAUSED;
        reason = "At Home";
    }
    else if( radio_busy )
    {
        state = CAPTURE_STATE_PAUSED;
        reason = "Radio joined to a network";
    }

    /* Anchor packet time to UTC once; later clock corrections cannot reorder packets. */
    if( 0U == epoch_origin_us && time_service_valid() )
    {
        time_t utc = 0;
        if( time_service_get( &utc ) )
        {
            monotonic_origin_us = esp_timer_get_time();
            epoch_origin_us = (uint64_t)utc * 1000000ULL;
        }
    }
    if( 0U == epoch_origin_us && CAPTURE_STATE_RECORDING == state )
        state = CAPTURE_STATE_WAITING;

    /* Keep the segment open across short pauses; close it when capture stops entirely. */
    writer_wants_open = CAPTURE_STATE_RECORDING == state || CAPTURE_STATE_PAUSED == state;
    accepting = CAPTURE_STATE_RECORDING == state;
    set_state( state, reason );
}

/* ---------- public ---------- */

static void load_settings( void )
{
    settings = ( capture_settings_t ){
        .enabled = true,
        .segment_mib = 16U,
        .max_segments = 64U,
        .gps_tagging = true,
        .pause_at_home = true,
    };
    capture_settings_record_t record;
    size_t length = 0U;
    if( ESP_OK == system_store_read( CAPTURE_SETTINGS_KEY, &record, sizeof( record ), &length ) &&
        sizeof( record ) == length && CAPTURE_SETTINGS_VERSION == record.version &&
        settings_valid( &record.settings ) )
        settings = record.settings;
}

#if CONFIG_HOTSPOTTER_SERIAL_CONTROL
static const char *state_name( capture_state_t a_state )
{
    static const char *const names[] = { "off", "waiting", "recording", "paused", "error" };
    return (unsigned)a_state < 5U ? names[ a_state ] : "?";
}

static void capture_command( int a_argc, char *const a_argv[] )
{
    if( a_argc >= 2 && ( 0 == strcmp( a_argv[ 1 ], "on" ) || 0 == strcmp( a_argv[ 1 ], "off" ) ) )
    {
        capture_settings_t updated = settings;
        updated.enabled = 0 == strcmp( a_argv[ 1 ], "on" );
        serial_control_reply( "%s", esp_err_to_name( capture_service_set_settings( &updated ) ) );
        return;
    }
    if( a_argc >= 2 && 0 == strcmp( a_argv[ 1 ], "rotate" ) )
    {
        serial_control_reply( "%s", esp_err_to_name( capture_service_rotate() ) );
        return;
    }
    capture_status_t snapshot;
    capture_service_status( &snapshot );
    serial_control_reply( "state=%s reason=\"%s\" seen=%" PRIu64 " saved=%" PRIu64
                          " dropped=%" PRIu64 " rate=%" PRIu32 " ch=%u",
                          state_name( snapshot.state ),
                          snapshot.reason,
                          snapshot.frames_seen,
                          snapshot.frames_saved,
                          snapshot.frames_dropped,
                          snapshot.rate_per_second,
                          snapshot.channel );
    serial_control_reply( "segment=%" PRIu32 " bytes=%" PRIu64 " segments=%" PRIu32
                          " total=%" PRIu64 " mgmt=%" PRIu32 " data=%" PRIu32 " ctrl=%" PRIu32,
                          snapshot.segment_number,
                          snapshot.segment_bytes,
                          snapshot.segment_count,
                          snapshot.total_bytes,
                          snapshot.management,
                          snapshot.data,
                          snapshot.control );
}
#endif

esp_err_t capture_service_init( void )
{
    if( NULL != writer_task )
        return ESP_OK;
    load_settings();
    slots = heap_caps_calloc(
        CAPTURE_SLOT_COUNT, sizeof( *slots ), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
    write_buffer = heap_caps_malloc( CAPTURE_WRITE_BUFFER, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
    free_queue = xQueueCreate( CAPTURE_SLOT_COUNT, sizeof( capture_slot_t * ) );
    pending_queue = xQueueCreate( CAPTURE_SLOT_COUNT, sizeof( capture_slot_t * ) );
    if( NULL == slots || NULL == free_queue || NULL == pending_queue )
        return ESP_ERR_NO_MEM;
    for( size_t index = 0U; index < CAPTURE_SLOT_COUNT; ++index )
    {
        capture_slot_t *slot = &slots[ index ];
        (void)xQueueSend( free_queue, &slot, 0 );
    }
    memset( &status, 0, sizeof( status ) );
    status.reason = "";
    second_started_us = esp_timer_get_time();
    if( pdPASS != xTaskCreatePinnedToCore(
                      writer_main, "capture", CAPTURE_TASK_STACK, NULL, 3U, &writer_task, 1 ) )
    {
        writer_task = NULL;
        return ESP_ERR_NO_MEM;
    }
#if CONFIG_HOTSPOTTER_SERIAL_CONTROL
    (void)serial_control_register(
        "capture", "[on|off|rotate]: capture status or control", capture_command );
#endif
    return ESP_OK;
}

void capture_service_status( capture_status_t *a_status )
{
    if( NULL == a_status )
        return;
    portENTER_CRITICAL( &lock );
    *a_status = status;
    portEXIT_CRITICAL( &lock );
    if( NULL == a_status->reason )
        a_status->reason = "";
}

void capture_service_settings( capture_settings_t *a_settings )
{
    if( NULL != a_settings )
        *a_settings = settings;
}

esp_err_t capture_service_set_settings( const capture_settings_t *a_settings )
{
    if( !settings_valid( a_settings ) )
        return ESP_ERR_INVALID_ARG;
    const capture_settings_record_t record = { .version = CAPTURE_SETTINGS_VERSION,
                                               .settings = *a_settings };
    const esp_err_t result = system_store_write( CAPTURE_SETTINGS_KEY, &record, sizeof( record ) );
    if( ESP_OK != result )
        return result;
    settings = *a_settings;
    return ESP_OK;
}

void capture_service_rate_history( uint16_t a_out[ CAPTURE_RATE_HISTORY ] )
{
    portENTER_CRITICAL( &lock );
    for( size_t index = 0U; index < CAPTURE_RATE_HISTORY; ++index )
        a_out[ index ] = rate_history[ ( history_head + 1U + index ) % CAPTURE_RATE_HISTORY ];
    portEXIT_CRITICAL( &lock );
}

void capture_service_channel_activity( uint32_t a_out[ CAPTURE_CHANNEL_COUNT ] )
{
    memset( a_out, 0, CAPTURE_CHANNEL_COUNT * sizeof( a_out[ 0 ] ) );
    portENTER_CRITICAL( &lock );
    for( size_t second = 0U; second < CAPTURE_RATE_HISTORY; ++second )
        for( size_t channel = 0U; channel < CAPTURE_CHANNEL_COUNT; ++channel )
            a_out[ channel ] += channel_history[ second ][ channel ];
    portEXIT_CRITICAL( &lock );
}

esp_err_t capture_service_rotate( void )
{
    return writer_call( WRITER_REQUEST_ROTATE );
}

bool capture_service_is_open_segment( const char *a_name )
{
    if( NULL == a_name )
        return false;
    portENTER_CRITICAL( &lock );
    const bool open = '\0' != open_name[ 0 ] && 0 == strcmp( open_name, a_name );
    portEXIT_CRITICAL( &lock );
    return open;
}

esp_err_t capture_service_clear( void )
{
    const esp_err_t result = writer_call( WRITER_REQUEST_CLEAR );
    portENTER_CRITICAL( &lock );
    status.segment_count = 0U;
    status.total_bytes = 0U;
    portEXIT_CRITICAL( &lock );
    return result;
}
