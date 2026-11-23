/**
    gateway_probe.c : Experimental gateway camera hint
    Description: One worker-owned HTTP HEAD / to the DHCP gateway on port 80 under a 2.5 s
                 whole-request deadline, driven in short read slices so cancellation and the
                 deadline are observed between them. Status and headers are captured with the
                 same bounds as RFScout's probe_http_capture and classified by
                 gateway_probe_rules.h. The worker never touches the filesystem; the main task
                 writes the report from gateway_probe_poll().
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "gateway_probe.h"
#include "gateway_probe_rules.h"

#include "services/storage/storage.h"
#include "services/time/time_service.h"
#include "services/wireless/wifi_service.h"

#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define GATEWAY_PROBE_PARENT_DIRECTORY STORAGE_MOUNT_POINT "/hotspots"
/* Whole request, from the worker's first instruction; RFScout's scheduler guard is 3.5 s. */
#define GATEWAY_PROBE_DEADLINE_US 2500000LL
/* Each blocking header read lasts at most this long, bounding cancellation latency. */
#define GATEWAY_PROBE_SLICE_MS 250
#define GATEWAY_PROBE_TASK_STACK 5120U
#define GATEWAY_PROBE_TASK_PRIORITY 4U
#define GATEWAY_PROBE_MAX_FILES 256U
/* Deleting more than this many old reports in one poll means the directory is not ours. */
#define GATEWAY_PROBE_RETENTION_PASSES 8U
#define GATEWAY_PROBE_CAPTURE_MAX 3072U
#define GATEWAY_PROBE_FIELD_MAX 1024U
#define GATEWAY_PROBE_NAME_MAX 80U
#define GATEWAY_PROBE_PATH_MAX 128U

static const char *TAG = "gateway_probe";

/** Parsed HEAD response headers, sanitized and bounded; not wire-exact. */
typedef struct
{
    char data[ GATEWAY_PROBE_CAPTURE_MAX + 1U ];
    size_t length;
    bool truncated;
} gateway_probe_capture_t;

/** What the main task needs to write one report, copied under the lock. */
typedef struct
{
    gateway_probe_result_t result;
    uint32_t gateway;
    uint8_t bssid[ 6 ];
    int64_t uptime_us;
    time_t epoch;
    bool epoch_valid;
} gateway_probe_report_t;

static portMUX_TYPE state_lock = portMUX_INITIALIZER_UNLOCKED;

/* Guarded by state_lock. */
static gateway_probe_result_t probe_result;
static bool worker_running;
static bool cancel_requested;
static bool report_pending;
static bool report_writing;
static uint32_t probe_gateway;
static uint8_t probe_bssid[ 6 ];
static int64_t probe_uptime_us;
static time_t probe_epoch;
static bool probe_epoch_valid;

/* Owned by the worker while worker_running; afterwards by the report writer. Only one worker
   exists at a time, and a new one starts only once the previous report was written. */
static gateway_probe_capture_t *capture;
static uint32_t worker_evidence;
static int64_t worker_deadline_us;
static char probe_url[ 32 ];

static void capture_reset( void )
{
    capture->length = 0U;
    capture->truncated = false;
    capture->data[ 0 ] = '\0';
}

/** @brief Append one byte; control bytes inside fields become spaces. */
static void capture_byte( char a_byte, bool a_delimiter )
{
    if( capture->length >= GATEWAY_PROBE_CAPTURE_MAX )
    {
        capture->truncated = true;
        return;
    }
    const unsigned char value = (unsigned char)a_byte;
    capture->data[ capture->length++ ] =
        ( !a_delimiter && ( ( value < 0x20U ) || ( 0x7FU == value ) ) ) ? ' ' : a_byte;
    capture->data[ capture->length ] = '\0';
}

static void capture_field( const char *a_field )
{
    size_t index = 0U;
    while( ( index < GATEWAY_PROBE_FIELD_MAX ) && ( '\0' != a_field[ index ] ) )
    {
        capture_byte( a_field[ index++ ], false );
    }
    if( '\0' != a_field[ index ] )
    {
        capture->truncated = true;
    }
}

static void capture_header( const char *a_key, const char *a_value )
{
    capture_field( a_key );
    capture_byte( ':', true );
    capture_byte( ' ', true );
    capture_field( a_value );
    capture_byte( '\r', true );
    capture_byte( '\n', true );
}

static bool cancel_pending( void )
{
    portENTER_CRITICAL( &state_lock );
    const bool cancelled = cancel_requested;
    portEXIT_CRITICAL( &state_lock );
    return cancelled;
}

/** @brief Remaining whole-request allowance in milliseconds, at least 1; 0 once expired. */
static int remaining_ms( void )
{
    const int64_t remaining_us = worker_deadline_us - esp_timer_get_time();
    if( remaining_us <= 0 )
    {
        return 0;
    }
    return (int)( ( remaining_us + 999LL ) / 1000LL );
}

static esp_err_t probe_http_event( esp_http_client_event_t *a_event )
{
    if( ( NULL == a_event ) || ( HTTP_EVENT_ON_HEADER != a_event->event_id ) ||
        ( NULL == a_event->header_key ) || ( NULL == a_event->header_value ) )
    {
        return ESP_OK; /* HEAD has no body; nothing else is retained. */
    }
    worker_evidence |= gateway_probe_rules_header_evidence(
        a_event->header_key,
        strnlen( a_event->header_key, GATEWAY_PROBE_RULES_FIELD_MAX_LENGTH + 1U ),
        a_event->header_value,
        strnlen( a_event->header_value, GATEWAY_PROBE_RULES_FIELD_MAX_LENGTH + 1U ) );
    capture_header( a_event->header_key, a_event->header_value );
    return ESP_OK;
}

/**
 * @brief Send HEAD and read only the response headers before the deadline.
 * @details The TCP connect and request write cannot be interrupted, so they get exactly the
 *          remaining allowance. Header reads then run in slices; between slices the worker
 *          checks cancellation and the deadline.
 */
static esp_err_t run_request( esp_http_client_handle_t a_client, int *a_http_status )
{
    if( cancel_pending() )
    {
        return ESP_ERR_INVALID_STATE;
    }
    int allowance_ms = remaining_ms();
    if( 0 == allowance_ms )
    {
        return ESP_ERR_TIMEOUT;
    }
    (void)esp_http_client_set_timeout_ms( a_client, allowance_ms );
    const esp_err_t opened = esp_http_client_open( a_client, 0 );
    if( ESP_OK != opened )
    {
        return opened;
    }

    /* esp_http_client_fetch_headers() forgets a status line parsed in an earlier slice when it
       is called again, so remember the last one seen. */
    int observed_status = 0;
    while( true )
    {
        if( cancel_pending() )
        {
            return ESP_ERR_INVALID_STATE;
        }
        allowance_ms = remaining_ms();
        if( 0 == allowance_ms )
        {
            return ESP_ERR_TIMEOUT;
        }
        (void)esp_http_client_set_timeout_ms(
            a_client,
            allowance_ms < GATEWAY_PROBE_SLICE_MS ? allowance_ms : GATEWAY_PROBE_SLICE_MS );
        const int64_t headers = esp_http_client_fetch_headers( a_client );
        if( headers >= 0 )
        {
            break;
        }
        if( -(int64_t)ESP_ERR_HTTP_EAGAIN != headers )
        {
            return ESP_ERR_HTTP_FETCH_HEADER;
        }
        const int partial_status = esp_http_client_get_status_code( a_client );
        if( gateway_probe_rules_status_valid( partial_status ) )
        {
            observed_status = partial_status;
        }
    }

    const int final_status = esp_http_client_get_status_code( a_client );
    *a_http_status =
        gateway_probe_rules_status_valid( final_status ) ? final_status : observed_status;
    return ESP_OK;
}

static void probe_worker( void *a_context )
{
    (void)a_context;

    worker_deadline_us = esp_timer_get_time() + GATEWAY_PROBE_DEADLINE_US;
    const esp_http_client_config_t config = {
        .url = probe_url,
        .method = HTTP_METHOD_HEAD,
        .event_handler = probe_http_event,
        .timeout_ms = (int)( GATEWAY_PROBE_DEADLINE_US / 1000LL ),
        .disable_auto_redirect = true,
        .max_redirection_count = 0,
        .keep_alive_enable = false,
        .user_agent = "Hotspotter",
    };

    esp_err_t transport = ESP_ERR_NO_MEM;
    int http_status = 0;
    esp_http_client_handle_t client = esp_http_client_init( &config );
    if( NULL != client )
    {
        transport = run_request( client, &http_status );
        esp_http_client_cleanup( client );
    }

    if( ESP_OK == transport && !gateway_probe_rules_status_valid( http_status ) )
    {
        transport = ESP_FAIL;
    }
    if( ESP_OK != transport || !gateway_probe_rules_status_valid( http_status ) )
    {
        http_status = 0;
    }
    ESP_LOGD( TAG, "HEAD done: %s http=%d", esp_err_to_name( transport ), http_status );

    portENTER_CRITICAL( &state_lock );
    probe_result.state = cancel_requested ? GATEWAY_PROBE_CANCELLED : GATEWAY_PROBE_DONE;
    probe_result.transport = transport;
    probe_result.http_status = http_status;
    probe_result.camera_evidence =
        ( GATEWAY_PROBE_DONE == probe_result.state && ESP_OK == transport ) ? worker_evidence : 0U;
    report_pending = true;
    worker_running = false;
    portEXIT_CRITICAL( &state_lock );

    vTaskDelete( NULL );
}

esp_err_t gateway_probe_start( uint32_t a_gateway, const uint8_t a_bssid[ 6 ] )
{
    if( NULL == a_bssid )
    {
        return ESP_ERR_INVALID_ARG;
    }
    if( gateway_probe_active() )
    {
        return ESP_ERR_INVALID_STATE;
    }

    hotspotter_wifi_status_t station;
    wifi_service_status( &station );
    if( HOTSPOTTER_WIFI_CONNECTED != station.state ||
        !gateway_probe_rules_gateway_eligible(
            station.ipv4_address, station.ipv4_netmask, a_gateway ) )
    {
        return ESP_ERR_INVALID_ARG;
    }

    /* Flush the previous report first: the new worker reuses the capture buffer. */
    gateway_probe_poll();

    if( NULL == capture )
    {
        capture = heap_caps_calloc( 1U, sizeof( *capture ), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
        if( NULL == capture )
        {
            capture = calloc( 1U, sizeof( *capture ) );
        }
        if( NULL == capture )
        {
            return ESP_ERR_NO_MEM;
        }
    }

    time_t epoch = 0;
    const bool epoch_valid = time_service_valid() && time_service_get( &epoch );
    const int64_t uptime_us = esp_timer_get_time();

    portENTER_CRITICAL( &state_lock );
    if( worker_running || report_pending || report_writing )
    {
        portEXIT_CRITICAL( &state_lock );
        return ESP_ERR_INVALID_STATE;
    }
    memset( &probe_result, 0, sizeof( probe_result ) );
    probe_result.state = GATEWAY_PROBE_RUNNING;
    probe_result.transport = ESP_ERR_INVALID_STATE;
    worker_running = true;
    cancel_requested = false;
    probe_gateway = a_gateway;
    memcpy( probe_bssid, a_bssid, sizeof( probe_bssid ) );
    probe_uptime_us = uptime_us;
    probe_epoch = epoch;
    probe_epoch_valid = epoch_valid;
    portEXIT_CRITICAL( &state_lock );

    /* No worker runs and no report is pending, so nothing else touches these yet. */
    capture_reset();
    worker_evidence = 0U;
    /* lwIP addresses are network byte order: first octet in the low byte on ESP32-S3. */
    (void)snprintf( probe_url,
                    sizeof( probe_url ),
                    "http://%u.%u.%u.%u/",
                    (unsigned)( a_gateway & 0xFFU ),
                    (unsigned)( ( a_gateway >> 8U ) & 0xFFU ),
                    (unsigned)( ( a_gateway >> 16U ) & 0xFFU ),
                    (unsigned)( ( a_gateway >> 24U ) & 0xFFU ) );

    if( pdPASS != xTaskCreate( probe_worker,
                               "gw_probe",
                               GATEWAY_PROBE_TASK_STACK,
                               NULL,
                               GATEWAY_PROBE_TASK_PRIORITY,
                               NULL ) )
    {
        portENTER_CRITICAL( &state_lock );
        memset( &probe_result, 0, sizeof( probe_result ) );
        probe_result.state = GATEWAY_PROBE_IDLE;
        worker_running = false;
        portEXIT_CRITICAL( &state_lock );
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void gateway_probe_cancel( void )
{
    portENTER_CRITICAL( &state_lock );
    if( worker_running )
    {
        cancel_requested = true;
    }
    portEXIT_CRITICAL( &state_lock );
}

void gateway_probe_result( gateway_probe_result_t *a_result )
{
    if( NULL == a_result )
    {
        return;
    }
    portENTER_CRITICAL( &state_lock );
    *a_result = probe_result;
    portEXIT_CRITICAL( &state_lock );
}

bool gateway_probe_active( void )
{
    portENTER_CRITICAL( &state_lock );
    const bool active = worker_running;
    portEXIT_CRITICAL( &state_lock );
    return active;
}

void gateway_probe_reset( void )
{
    /* Never drop a finished probe's report. */
    gateway_probe_poll();

    portENTER_CRITICAL( &state_lock );
    if( !worker_running && !report_pending && !report_writing )
    {
        memset( &probe_result, 0, sizeof( probe_result ) );
        probe_result.state = GATEWAY_PROBE_IDLE;
        cancel_requested = false;
    }
    portEXIT_CRITICAL( &state_lock );
}

static bool is_report_name( const char *a_name )
{
    const size_t length = strnlen( a_name, GATEWAY_PROBE_NAME_MAX );
    return ( length >= 8U ) && ( length < GATEWAY_PROBE_NAME_MAX ) &&
           ( 0 == strncmp( a_name, "gw-", 3U ) ) &&
           ( 0 == strcmp( &a_name[ length - 5U ], ".http" ) );
}

/**
 * @brief Delete the oldest reports (by name) until one more fits under the file limit.
 * @return False when the directory cannot be read or cleaned up; the report is then skipped.
 */
static bool enforce_retention( void )
{
    for( uint32_t pass = 0U; pass < GATEWAY_PROBE_RETENTION_PASSES; ++pass )
    {
        DIR *directory = opendir( GATEWAY_PROBE_DIRECTORY );
        if( NULL == directory )
        {
            return false;
        }
        size_t count = 0U;
        char oldest[ GATEWAY_PROBE_NAME_MAX ] = { 0 };
        const struct dirent *entry = NULL;
        while( NULL != ( entry = readdir( directory ) ) )
        {
            if( !is_report_name( entry->d_name ) )
            {
                continue;
            }
            ++count;
            if( '\0' == oldest[ 0 ] || 0 > strcmp( entry->d_name, oldest ) )
            {
                (void)snprintf( oldest, sizeof( oldest ), "%.79s", entry->d_name );
            }
        }
        (void)closedir( directory );

        if( count < GATEWAY_PROBE_MAX_FILES )
        {
            return true;
        }
        char path[ GATEWAY_PROBE_PATH_MAX ];
        const int length = snprintf( path, sizeof( path ), GATEWAY_PROBE_DIRECTORY "/%s", oldest );
        if( length < 0 || (size_t)length >= sizeof( path ) || 0 != unlink( path ) )
        {
            return false;
        }
    }
    return false;
}

static bool write_all( int a_fd, const char *a_data, size_t a_length )
{
    size_t written = 0U;
    while( written < a_length )
    {
        const ssize_t chunk = write( a_fd, &a_data[ written ], a_length - written );
        if( chunk <= 0 )
        {
            return false;
        }
        written += (size_t)chunk;
    }
    return true;
}

static bool make_directory( const char *a_path )
{
    if( 0 != mkdir( a_path, 0755 ) && EEXIST != errno )
    {
        ESP_LOGD( TAG, "mkdir %s failed: errno=%d", a_path, errno );
        return false;
    }
    return true;
}

/** @brief Write one report in RFScout's layout. Main task only. */
static void write_report( const gateway_probe_report_t *a_report )
{
    if( !make_directory( GATEWAY_PROBE_PARENT_DIRECTORY ) ||
        !make_directory( GATEWAY_PROBE_DIRECTORY ) || !enforce_retention() )
    {
        return;
    }

    char stamp[ 20 ] = { 0 };
    if( a_report->epoch_valid )
    {
        struct tm utc;
        if( NULL != gmtime_r( &a_report->epoch, &utc ) )
        {
            (void)strftime( stamp, sizeof( stamp ), "%Y%m%dT%H%M%SZ", &utc );
        }
    }
    if( '\0' == stamp[ 0 ] )
    {
        /* Zero-padded so name order stays chronological within one boot. */
        (void)snprintf( stamp,
                        sizeof( stamp ),
                        "u%010llu",
                        (unsigned long long)( a_report->uptime_us / 1000000LL ) );
    }

    const uint8_t *bssid = a_report->bssid;
    char path[ GATEWAY_PROBE_PATH_MAX ];
    const int path_length =
        snprintf( path,
                  sizeof( path ),
                  GATEWAY_PROBE_DIRECTORY "/gw-%s-%02X%02X%02X%02X%02X%02X-%012llX.http",
                  stamp,
                  bssid[ 0 ],
                  bssid[ 1 ],
                  bssid[ 2 ],
                  bssid[ 3 ],
                  bssid[ 4 ],
                  bssid[ 5 ],
                  (unsigned long long)a_report->uptime_us );
    if( path_length < 0 || (size_t)path_length >= sizeof( path ) )
    {
        return;
    }

    const uint32_t gateway = a_report->gateway;
    const gateway_probe_result_t *result = &a_report->result;
    char note[ 448 ];
    const int note_length =
        snprintf( note,
                  sizeof( note ),
                  "# Hotspotter DHCP gateway HEAD probe (parsed response headers; not wire-exact)\n"
                  "# time=%s%s bssid=%02X:%02X:%02X:%02X:%02X:%02X\n"
                  "# uptime_us=%llu gateway=%u.%u.%u.%u camera_evidence=%lu\n"
                  "# transport=%s completion=%s http_status=%d capture_available=1 truncated=%d\n",
                  stamp,
                  'u' == stamp[ 0 ] ? " (monotonic; UTC unavailable)" : " UTC",
                  bssid[ 0 ],
                  bssid[ 1 ],
                  bssid[ 2 ],
                  bssid[ 3 ],
                  bssid[ 4 ],
                  bssid[ 5 ],
                  (unsigned long long)a_report->uptime_us,
                  (unsigned)( gateway & 0xFFU ),
                  (unsigned)( ( gateway >> 8U ) & 0xFFU ),
                  (unsigned)( ( gateway >> 16U ) & 0xFFU ),
                  (unsigned)( ( gateway >> 24U ) & 0xFFU ),
                  (unsigned long)result->camera_evidence,
                  esp_err_to_name( result->transport ),
                  GATEWAY_PROBE_CANCELLED == result->state ? "cancelled" : "done",
                  result->http_status,
                  capture->truncated ? 1 : 0 );
    if( note_length < 0 || (size_t)note_length >= sizeof( note ) )
    {
        return;
    }

    /* Written under a temporary name and renamed when complete, so an upload never reads a
       half-written report (the uploader only takes names ending in .http). */
    char temporary[ 160 ];
    const int temporary_length = snprintf( temporary, sizeof( temporary ), "%s.part", path );
    if( temporary_length < 0 || (size_t)temporary_length >= sizeof( temporary ) )
    {
        return;
    }
    (void)unlink( temporary );
    const int fd = open( temporary, O_WRONLY | O_CREAT | O_EXCL, 0644 );
    if( fd < 0 )
    {
        ESP_LOGD( TAG, "cannot create %s: errno=%d", temporary, errno );
        return;
    }
    bool written = write_all( fd, note, (size_t)note_length );
    if( written && result->http_status > 0 )
    {
        /* The HTTP client does not expose the reason phrase or protocol version. */
        char status_line[ 32 ];
        const int status_length = snprintf(
            status_line, sizeof( status_line ), "\nHTTP status: %d\r\n", result->http_status );
        written = status_length > 0 && (size_t)status_length < sizeof( status_line ) &&
                  write_all( fd, status_line, (size_t)status_length );
    }
    if( written && capture->length > 0U )
    {
        written = write_all( fd, capture->data, capture->length );
    }
    const bool closed = 0 == close( fd );
    if( !written || !closed || 0 != rename( temporary, path ) )
    {
        ESP_LOGW( TAG, "gateway report write incomplete" );
        (void)unlink( temporary );
    }
}

void gateway_probe_poll( void )
{
    gateway_probe_report_t report;
    portENTER_CRITICAL( &state_lock );
    if( !report_pending || worker_running || report_writing )
    {
        portEXIT_CRITICAL( &state_lock );
        return;
    }
    report_pending = false;
    report_writing = true;
    report.result = probe_result;
    report.gateway = probe_gateway;
    memcpy( report.bssid, probe_bssid, sizeof( report.bssid ) );
    report.uptime_us = probe_uptime_us;
    report.epoch = probe_epoch;
    report.epoch_valid = probe_epoch_valid;
    portEXIT_CRITICAL( &state_lock );

    /* SD problems never affect checks; without a card the report is dropped. */
    if( storage_is_available() && NULL != capture )
    {
        write_report( &report );
    }

    portENTER_CRITICAL( &state_lock );
    report_writing = false;
    portEXIT_CRITICAL( &state_lock );
}
