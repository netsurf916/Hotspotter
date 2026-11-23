/**
    upload_service.c : RFScoutWeb upload client
    Description: Runs one upload at a time. The main task owns the run: it requests a network
                 from the connectivity service, checks a Home on automatic runs, waits for a
                 valid clock, then starts a worker task that enrolls and sends every enabled
                 source over one kept TLS connection, and finally decides between done, a timed
                 retry and a final failure. The worker owns every SD read, every HTTP request
                 and its PSRAM buffers; it reports through a portMUX-protected status copy.
                 All bookkeeping (source identities, dataset descriptors, checkpoints, capture
                 and gateway probe receipts) lives in /sdcard/upload, so a formatted or replaced
                 card starts every source again under a new seq epoch.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "upload_service.h"

#include "upload_record.h"

#include "firmware_identity.h"
#include "sdkconfig.h"
#include "services/capture/capture_service.h"
#include "services/connectivity/connectivity_service.h"
#include "services/connectivity/gateway_probe.h"
#include "services/home/home_service.h"
#include "services/lora/lora_service.h"
#include "services/storage/persistent_store.h"
#include "services/storage/storage.h"
#include "services/time/time_service.h"
#include "services/wireless/wifi_service.h"
#if CONFIG_HOTSPOTTER_SERIAL_CONTROL
#include "services/control/serial_control.h"
#endif

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "psa/crypto.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

/* --- Settings in internal flash --------------------------------------------------------------- */

#define UPLOAD_TOKEN_KEY "upload/token"
#define UPLOAD_ENDPOINT_KEY "upload/endpoint"
#define UPLOAD_SOURCES_KEY "upload/sources"
#define UPLOAD_LAST_KEY "upload/last"
/* Version 1 of the stored source mask predates Probes: bit 4 was Logs. */
#define UPLOAD_SOURCES_V1_MAGIC 0x55535231U
#define UPLOAD_SOURCES_MAGIC 0x55535232U
#define UPLOAD_LAST_MAGIC 0x554C5331U
#define UPLOAD_SOURCES_ALL ( ( 1U << UPLOAD_SOURCE_COUNT ) - 1U )
#define UPLOAD_TOKEN_BYTES 32U
#define UPLOAD_TOKEN_HEX_LENGTH ( UPLOAD_TOKEN_BYTES * 2U )
#define UPLOAD_DEVICE_ID_LENGTH 23U /* "hotspotter-" + 12 hex digits */
#define UPLOAD_FINGERPRINT_LENGTH 19U
#define UPLOAD_ENROLLMENT_ID_LENGTH 32U
#define UPLOAD_NICKNAME "Hotspotter"

/* --- Run policy ------------------------------------------------------------------------------- */

#define UPLOAD_ATTEMPTS_MAX 8U
#define UPLOAD_JOIN_TIMEOUT_US ( 45LL * 1000000LL )
/* The broker reports UNAVAILABLE at once when no candidate is in the latest scan. */
#define UPLOAD_UNAVAILABLE_GRACE_US ( 3LL * 1000000LL )
#define UPLOAD_CLOCK_TIMEOUT_US ( 20LL * 1000000LL )
/* How long a working attempt tolerates losing its connection before it is abandoned. */
#define UPLOAD_NETWORK_LOST_US ( 8LL * 1000000LL )
/* stop() waits this long for the worker; one still in a TLS handshake exits by itself. */
#define UPLOAD_STOP_WAIT_MS 1500U
#define UPLOAD_ROTATE_WAIT_MS 2000U
#define UPLOAD_REASON_MAX 40U

/* --- Worker and HTTP -------------------------------------------------------------------------- */

#define UPLOAD_TASK_STACK 8192U
#define UPLOAD_TASK_PRIORITY 3U
/* Records per POST; the server accepts up to 256 records and 1 MiB per batch. */
#define UPLOAD_BATCH_MAX 128U
#define UPLOAD_BODY_MAX ( 256U * 1024U )
/* The file read buffer; a line must fit in it, longer lines are skipped. History lines are
   at most 1.5 KiB and log records 768 bytes. */
#define UPLOAD_FILE_BUFFER_BYTES 8192U
/* Room kept free for the next record: a line of control characters grows six-fold when its
   strings are escaped, plus the extracted fields. */
#define UPLOAD_RECORD_ROOM ( 6U * UPLOAD_FILE_BUFFER_BYTES + 1024U )
#define UPLOAD_IO_BUFFER_BYTES ( 16U * 1024U )
#define UPLOAD_STREAM_PART_BYTES 4096U
#define UPLOAD_RESPONSE_MAX 4096U
#define UPLOAD_URL_MAX ( UPLOAD_ENDPOINT_MAX + 32U )
#define UPLOAD_ENROLL_BODY_MAX 192U
#define UPLOAD_HTTP_TIMEOUT_MS 15000
/* TCP connect plus TLS handshake; this phase cannot be interrupted. */
#define UPLOAD_HTTP_CONNECT_TIMEOUT_MS 8000
/* Longest single blocking read, so cancellation reaches the worker promptly. */
#define UPLOAD_HTTP_IO_SLICE_MS 1000
#define UPLOAD_HTTP_INTERRUPT_TIMEOUT_MS 1
/* The server parses and indexes a whole capture before it answers. */
#define UPLOAD_CAPTURE_IDLE_TIMEOUT_MS 180000
#define UPLOAD_CAPTURE_SIZE_MAX ( 256ULL * 1024ULL * 1024ULL )
#define UPLOAD_SHA256_BYTES 32U
/* cJSON cannot tell a malformed line from a failed allocation: below this much contiguous
   internal heap an unparsable line is never skipped. */
#define UPLOAD_LOW_MEMORY_BYTES 4096U

/* --- SD bookkeeping --------------------------------------------------------------------------- */

#define UPLOAD_DIRECTORY STORAGE_MOUNT_POINT "/upload"
#define UPLOAD_HISTORY_DIRECTORY STORAGE_MOUNT_POINT "/hotspots/history"
#define UPLOAD_SIGHTINGS_DIRECTORY STORAGE_MOUNT_POINT "/sightings"
#define UPLOAD_TRACK_DIRECTORY STORAGE_MOUNT_POINT "/breadcrumbs"
#define UPLOAD_NAME_MAX 47U
#define UPLOAD_PATH_MAX 112U
#define UPLOAD_FILE_LIST_MAX 512U
#define UPLOAD_META_LIST_MAX 128U
#define UPLOAD_DATASET_MAX 8U
#define UPLOAD_RECEIPT_MAX 512U
#define UPLOAD_ANCHOR_BYTES 256U
#define UPLOAD_IDENTITY_MAGIC 0x55534931U
#define UPLOAD_SLOT_MAGIC 0x55534C31U
#define UPLOAD_DATASET_MAGIC 0x55445331U
#define UPLOAD_DATASET_VERSION 1U
#define UPLOAD_CURSOR_MAGIC 0x55435231U
#define UPLOAD_RECEIPTS_MAGIC 0x55525031U
#define UPLOAD_PROBE_RECEIPTS_MAGIC 0x55505231U
/* Gateway probe reports listed (and receipts kept) per run, per POST, and their largest size. */
#define UPLOAD_PROBE_MAX 1024U
#define UPLOAD_PROBE_BATCH 32U
#define UPLOAD_PROBE_TEXT_MAX 4096U
#define UPLOAD_FNV32_SEED 2166136261U
#define UPLOAD_FNV32_PRIME 16777619U
#define UPLOAD_FNV64_SEED UINT64_C( 14695981039346656037 )
#define UPLOAD_FNV64_PRIME UINT64_C( 1099511628211 )

/* --- Types ------------------------------------------------------------------------------------ */

/** Sources to send. Bits outside known were added after the choice was saved and start on. */
typedef struct
{
    uint32_t magic;
    uint32_t mask;
    uint32_t known;
} upload_sources_record_t;

/** Version 1: magic and mask only, Logs at bit 4. */
typedef struct
{
    uint32_t magic;
    uint32_t mask;
} upload_sources_record_v1_t;

/** Outcome of the last runs, kept across reboots for the Sync view. */
typedef struct
{
    uint32_t magic;
    uint32_t endpoint_hash; /**< Enrollment below belongs to this endpoint. */
    int64_t last_success_utc;
    uint32_t last_sent;
    uint32_t last_accepted;
    uint32_t enrollment;
    uint32_t reserved;
} upload_last_record_t;

typedef enum
{
    UPLOAD_RUN_IDLE = 0,
    UPLOAD_RUN_CONNECTING, /**< Waiting for the requested network. */
    UPLOAD_RUN_CLOCK,      /**< Connected; waiting for network time. */
    UPLOAD_RUN_WORKING,    /**< The worker task enrolls and sends. */
    UPLOAD_RUN_RETRY_WAIT, /**< Network released; the next attempt is scheduled. */
} upload_run_phase_t;

/** Main-task run state; only the poll loop and the public entry points touch it. */
typedef struct
{
    upload_run_phase_t phase;
    bool automatic;
    bool targeted;
    uint8_t target[ 6 ];
    uint8_t attempt; /**< Attempts started so far. */
    int64_t phase_started_us;
    int64_t unavailable_since_us;
    int64_t network_lost_since_us;
    int64_t retry_at_us;
    int32_t retry_shown_s;
    bool clock_sync_started;
    uint32_t sources; /**< Sources this run sends, fixed when it starts. */
    char ssid_shown[ HOTSPOTTER_WIFI_SSID_MAX_LENGTH + 1U ];
    char reason[ UPLOAD_REASON_MAX ];
} upload_run_t;

typedef enum
{
    UPLOAD_OUTCOME_NONE = 0,
    UPLOAD_OUTCOME_DONE,
    UPLOAD_OUTCOME_PENDING,
    UPLOAD_OUTCOME_REVOKED,
    UPLOAD_OUTCOME_CONFLICT,
    UPLOAD_OUTCOME_FAILED,
    UPLOAD_OUTCOME_CANCELLED,
} upload_outcome_t;

typedef struct
{
    upload_outcome_t outcome;
    esp_err_t error;
    int http_status;
    uint32_t sent;
    uint32_t accepted;
    uint32_t files_sent;
    char reason[ UPLOAD_REASON_MAX ];
} upload_result_t;

/** Snapshot handed to the worker; written only while no worker runs. */
typedef struct
{
    char endpoint[ UPLOAD_ENDPOINT_MAX + 1U ];
    char token_hex[ UPLOAD_TOKEN_HEX_LENGTH + 1U ];
    char device_id[ UPLOAD_DEVICE_ID_LENGTH + 1U ];
    char enrollment_id[ UPLOAD_ENROLLMENT_ID_LENGTH + 1U ];
    uint32_t sources;
    uint64_t dataset_key;
} upload_task_args_t;

/** Card-local identity of one source; a new one gives that source a new seq epoch. */
typedef struct
{
    uint32_t magic;
    uint8_t id[ 16 ];
    uint32_t checksum;
} upload_identity_t;

/** Header of one of two alternating, integrity-checked bookkeeping slots. */
typedef struct
{
    uint32_t magic;
    uint32_t generation;
    uint32_t length;
    uint32_t checksum; /**< FNV-1a over the fields above and the payload. */
} upload_slot_header_t;

typedef struct
{
    uint32_t generation;
    uint8_t slot;
    bool loaded;
} upload_slots_t;

/** Per dataset and source: what the server has acknowledged. */
typedef struct
{
    uint32_t magic;
    uint32_t tag;
    uint64_t dataset_key;
    uint8_t source_id[ 16 ];
    uint32_t segment;       /**< File key: segment number, day or log sequence. */
    uint32_t line;          /**< Lines of that file already sent. */
    uint32_t offset;        /**< Byte offset just past them. */
    uint32_t anchor_length; /**< Leading bytes of that file covered by anchor_hash. */
    uint32_t anchor_hash;   /**< Detects a file replaced under the same name. */
    uint32_t reserved;
} upload_cursor_t;

typedef struct
{
    uint32_t number;
    uint32_t mtime;
    uint64_t size;
} upload_receipt_t;

/** Captures the server archived for one dataset, matched by number, size and mtime. */
typedef struct
{
    uint32_t magic;
    uint32_t count;
    uint64_t dataset_key;
    upload_receipt_t entries[ UPLOAD_RECEIPT_MAX ];
} upload_receipts_t;

/** Gateway probe reports the server acknowledged for one dataset, by name hash. */
typedef struct
{
    uint32_t magic;
    uint32_t count;
    uint64_t dataset_key;
    uint64_t hashes[ UPLOAD_PROBE_MAX ];
} upload_probe_receipts_t;

typedef struct
{
    uint64_t hash;
    bool sent;
    char name[ UPLOAD_RECORD_PROBE_NAME_MAX + 1U ];
} upload_probe_entry_t;

/** Probe scratch in PSRAM, allocated for one pass over the reports. */
typedef struct
{
    upload_probe_receipts_t receipts;
    upload_probe_entry_t entries[ UPLOAD_PROBE_MAX ];
    char text[ UPLOAD_PROBE_TEXT_MAX + 1U ];
} upload_probe_work_t;

/** "ds-<key>.set": names one backend so the card can enumerate and prune datasets. The token
    is a secret and is never written to the card. */
typedef struct
{
    uint32_t magic;
    uint32_t version;
    uint64_t key;
    uint32_t last_used;
    char endpoint[ UPLOAD_ENDPOINT_MAX + 1U ];
    char enrollment_id[ UPLOAD_ENROLLMENT_ID_LENGTH + 1U ];
    uint32_t checksum;
} upload_dataset_t;

typedef struct
{
    uint32_t key;
    uint32_t mtime;
    uint64_t size;
    char name[ UPLOAD_NAME_MAX + 1U ];
} upload_file_entry_t;

typedef struct
{
    uint64_t key;
    uint32_t last_used;
} upload_dataset_entry_t;

/** Worker scratch in PSRAM, allocated per attempt. */
typedef struct
{
    char response[ UPLOAD_RESPONSE_MAX + 1U ];
    char io[ UPLOAD_IO_BUFFER_BYTES ];
    char file_buffer[ UPLOAD_FILE_BUFFER_BYTES ];
    upload_file_entry_t files[ UPLOAD_FILE_LIST_MAX ];
    char meta_names[ UPLOAD_META_LIST_MAX ][ UPLOAD_NAME_MAX + 1U ];
    upload_dataset_entry_t datasets[ UPLOAD_META_LIST_MAX ];
    upload_receipts_t receipts;
} upload_work_t;

/** Order one file of a record source; false when the file is not part of it. */
typedef bool ( *upload_file_key_fn )( const char *a_directory,
                                      const char *a_name,
                                      uint32_t *a_key );

typedef struct
{
    upload_source_t source;
    uint8_t tag;
    upload_record_kind_t kind;
    const char *directory;
    upload_file_key_fn file_key;
} upload_stream_t;

/** Forward-only position in a record source. Files are reopened for every batch, so no
    handle is held across HTTP requests while writers append or rotate. */
typedef struct
{
    const upload_stream_t *stream;
    size_t count;          /**< Files listed in work->files. */
    size_t index;          /**< File being read. */
    uint32_t offset;       /**< Just past the last line returned. */
    uint32_t line;         /**< Index of the next line. */
    uint32_t line_offset;  /**< Where the last line returned starts. */
    uint32_t skip_below;   /**< Lines below this index were sent before the file got shorter. */
    uint64_t newest_limit; /**< Size of the newest file when the stream began. Lines appended
                                later (this upload's own log lines, for one) wait for the next
                                run, so a stream always ends. */
    bool anchor_known;
    uint32_t anchor_length;
    uint32_t anchor_hash;
    bool finished;
} upload_reader_t;

typedef struct
{
    FILE *file;
    psa_hash_operation_t hash;
    uint64_t size;
    uint64_t sent;
    esp_err_t error;
    uint8_t percent;
} upload_capture_stream_t;

typedef int ( *upload_body_read_fn )( void *a_context, char *a_buffer, size_t a_capacity );

typedef struct
{
    const char *content_type; /**< NULL means application/json. */
    const char *filename;     /**< X-Filename, or NULL. */
    const char *body;
    size_t body_length;
    upload_body_read_fn body_read; /**< Streamed body source instead of body. */
    void *body_context;
    int idle_timeout_ms; /**< 0 means UPLOAD_HTTP_TIMEOUT_MS. */
} upload_request_t;

/* --- State ------------------------------------------------------------------------------------ */

static const char *TAG = "upload";

static const char *const source_names[ UPLOAD_SOURCE_COUNT ] = {
    [UPLOAD_SOURCE_HISTORY] = "Hotspots",
    [UPLOAD_SOURCE_SIGHTINGS] = "Sightings",
    [UPLOAD_SOURCE_TRACK] = "Track",
    [UPLOAD_SOURCE_CAPTURES] = "Captures",
    [UPLOAD_SOURCE_PROBES] = "Probes",
    [UPLOAD_SOURCE_LOGS] = "Logs",
    [UPLOAD_SOURCE_LORA] = "LoRa",
};

/* Guarded by state_lock: read from any task. */
static portMUX_TYPE state_lock = portMUX_INITIALIZER_UNLOCKED;
static upload_status_t status;
static bool run_active;
static char endpoint[ UPLOAD_ENDPOINT_MAX + 1U ];
static uint32_t sources_mask = UPLOAD_SOURCES_ALL;
static bool worker_running;
static bool worker_finished;
static upload_result_t finished_result;
static bool cancel_requested;
static bool network_abort;
static esp_http_client_handle_t active_client;
static bool rotate_requested;
static bool rotate_done;

/* Set once by init, then read-only. */
static bool initialized;
static char token_hex[ UPLOAD_TOKEN_HEX_LENGTH + 1U ];
static char device_id[ UPLOAD_DEVICE_ID_LENGTH + 1U ];
static char fingerprint[ UPLOAD_FINGERPRINT_LENGTH + 1U ];

/* Main task only. */
static bool token_persisted;
static upload_last_record_t last_record;
static upload_run_t run;

/* Worker only, while it runs. */
static upload_task_args_t task_args;
static upload_result_t outcome;
static upload_work_t *work;
static char *batch_body;
static size_t batch_length;
static size_t response_length;
static bool response_truncated;
static esp_http_client_handle_t session_client;
static upload_identity_t stream_identity;
static uint32_t stream_epoch;
static upload_cursor_t cursor;
static upload_slots_t cursor_slots;
static char cursor_stem[ 40 ];
static upload_reader_t reader;
static uint32_t stream_sent;

/* --- Small helpers ---------------------------------------------------------------------------- */

static uint32_t fnv32( uint32_t a_hash, const void *a_data, size_t a_length )
{
    const uint8_t *bytes = a_data;
    for( size_t index = 0U; index < a_length; ++index )
    {
        a_hash = ( a_hash ^ bytes[ index ] ) * UPLOAD_FNV32_PRIME;
    }
    return a_hash;
}

static uint32_t hash32( const void *a_data, size_t a_length )
{
    return fnv32( UPLOAD_FNV32_SEED, a_data, a_length );
}

static void hex_encode( const uint8_t *a_bytes, size_t a_length, char *a_out )
{
    static const char digits[] = "0123456789abcdef";
    for( size_t index = 0U; index < a_length; ++index )
    {
        a_out[ index * 2U ] = digits[ a_bytes[ index ] >> 4U ];
        a_out[ index * 2U + 1U ] = digits[ a_bytes[ index ] & 0x0FU ];
    }
    a_out[ a_length * 2U ] = '\0';
}

static bool all_hex( const char *a_text, size_t a_length )
{
    for( size_t index = 0U; index < a_length; ++index )
    {
        if( 0 == isxdigit( (unsigned char)a_text[ index ] ) )
        {
            return false;
        }
    }
    return true;
}

/** @brief Bounded, always-terminated copy; safe inside a critical section (no stdio). */
static void copy_text( char *a_out, size_t a_capacity, const char *a_text )
{
    if( 0U == a_capacity )
    {
        return;
    }
    const size_t length = NULL != a_text ? strnlen( a_text, a_capacity - 1U ) : 0U;
    if( 0U < length )
    {
        memmove( a_out, a_text, length );
    }
    a_out[ length ] = '\0';
}

static int64_t now_us( void )
{
    return esp_timer_get_time();
}

static void build_url( const char *a_endpoint, const char *a_path, char *a_out, size_t a_capacity )
{
    (void)snprintf( a_out, a_capacity, "%s%s", a_endpoint, a_path );
}

static void compute_device_id( void )
{
    uint8_t mac[ 6 ] = { 0 };
    (void)esp_efuse_mac_get_default( mac );
    (void)snprintf( device_id,
                    sizeof( device_id ),
                    "hotspotter-%02x%02x%02x%02x%02x%02x",
                    mac[ 0 ],
                    mac[ 1 ],
                    mac[ 2 ],
                    mac[ 3 ],
                    mac[ 4 ],
                    mac[ 5 ] );
}

/** Fingerprint: the first 8 bytes of SHA-256 over the token string exactly as enrolled. */
static void compute_fingerprint( void )
{
    uint8_t digest[ PSA_HASH_LENGTH( PSA_ALG_SHA_256 ) ];
    size_t digest_length = 0U;
    const psa_status_t result = psa_hash_compute( PSA_ALG_SHA_256,
                                                  (const uint8_t *)token_hex,
                                                  strlen( token_hex ),
                                                  digest,
                                                  sizeof( digest ),
                                                  &digest_length );
    char text[ UPLOAD_FINGERPRINT_LENGTH + 1U ] = "unavailable";
    if( PSA_SUCCESS == result && sizeof( digest ) == digest_length )
    {
        (void)snprintf( text,
                        sizeof( text ),
                        "%02x%02x-%02x%02x-%02x%02x-%02x%02x",
                        digest[ 0 ],
                        digest[ 1 ],
                        digest[ 2 ],
                        digest[ 3 ],
                        digest[ 4 ],
                        digest[ 5 ],
                        digest[ 6 ],
                        digest[ 7 ] );
    }
    portENTER_CRITICAL( &state_lock );
    copy_text( fingerprint, sizeof( fingerprint ), text );
    portEXIT_CRITICAL( &state_lock );
}

/**
 * @brief Validate and normalize an endpoint: https:// (any case), no whitespace or quotes
 *        inside, surrounding whitespace dropped, trailing '/' added.
 */
static esp_err_t normalize_endpoint( const char *a_text, char a_out[ UPLOAD_ENDPOINT_MAX + 1U ] )
{
    if( NULL == a_text )
    {
        return ESP_ERR_INVALID_ARG;
    }
    while( 0 != isspace( (unsigned char)*a_text ) )
    {
        ++a_text;
    }
    size_t length = strnlen( a_text, UPLOAD_ENDPOINT_MAX + 2U );
    while( length > 0U && 0 != isspace( (unsigned char)a_text[ length - 1U ] ) )
    {
        --length;
    }
    const size_t scheme = sizeof( "https://" ) - 1U;
    if( length <= scheme || length > UPLOAD_ENDPOINT_MAX ||
        0 != strncasecmp( a_text, "https://", scheme ) )
    {
        return ESP_ERR_INVALID_ARG;
    }
    for( size_t index = scheme; index < length; ++index )
    {
        const unsigned char character = (unsigned char)a_text[ index ];
        if( 0 != isspace( character ) || 0 != iscntrl( character ) || '"' == character ||
            '\\' == character )
        {
            return ESP_ERR_INVALID_ARG;
        }
    }
    if( '/' == a_text[ scheme ] )
    {
        return ESP_ERR_INVALID_ARG; /* No host. */
    }
    const bool slash = '/' == a_text[ length - 1U ];
    if( !slash && length + 1U > UPLOAD_ENDPOINT_MAX )
    {
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy( a_out, "https://", scheme );
    memcpy( a_out + scheme, a_text + scheme, length - scheme );
    a_out[ length ] = '\0';
    if( !slash )
    {
        a_out[ length ] = '/';
        a_out[ length + 1U ] = '\0';
    }
    return ESP_OK;
}

/* --- Status publication ----------------------------------------------------------------------- */

static void set_message_locked( const char *a_text )
{
    copy_text( status.message, sizeof( status.message ), a_text );
}

/** @brief Main-task status message. */
static void main_message( const char *a_format, ... ) __attribute__( ( format( printf, 1, 2 ) ) );
static void main_message( const char *a_format, ... )
{
    char text[ sizeof( status.message ) ];
    va_list arguments;
    va_start( arguments, a_format );
    (void)vsnprintf( text, sizeof( text ), a_format, arguments );
    va_end( arguments );
    portENTER_CRITICAL( &state_lock );
    set_message_locked( text );
    portEXIT_CRITICAL( &state_lock );
}

static void main_state( upload_state_t a_state )
{
    portENTER_CRITICAL( &state_lock );
    status.state = a_state;
    portEXIT_CRITICAL( &state_lock );
}

static bool worker_aborted( void )
{
    portENTER_CRITICAL( &state_lock );
    const bool aborted = cancel_requested || network_abort;
    portEXIT_CRITICAL( &state_lock );
    return aborted;
}

/** @brief Worker status message; dropped once the run was stopped from the main task. */
static void worker_message( const char *a_format, ... ) __attribute__( ( format( printf, 1, 2 ) ) );
static void worker_message( const char *a_format, ... )
{
    char text[ sizeof( status.message ) ];
    va_list arguments;
    va_start( arguments, a_format );
    (void)vsnprintf( text, sizeof( text ), a_format, arguments );
    va_end( arguments );
    portENTER_CRITICAL( &state_lock );
    if( !cancel_requested )
    {
        set_message_locked( text );
    }
    portEXIT_CRITICAL( &state_lock );
}

static void worker_state( upload_state_t a_state, const char *a_phase )
{
    portENTER_CRITICAL( &state_lock );
    if( !cancel_requested )
    {
        status.state = a_state;
        status.phase = NULL != a_phase ? a_phase : "";
    }
    portEXIT_CRITICAL( &state_lock );
}

static void worker_enrollment( upload_enrollment_t a_enrollment, int a_http_status )
{
    portENTER_CRITICAL( &state_lock );
    if( !cancel_requested )
    {
        status.enrollment = a_enrollment;
        status.http_status = a_http_status;
    }
    portEXIT_CRITICAL( &state_lock );
}

static void worker_counts( void )
{
    portENTER_CRITICAL( &state_lock );
    if( !cancel_requested )
    {
        status.sent = outcome.sent;
        status.accepted = outcome.accepted;
    }
    portEXIT_CRITICAL( &state_lock );
}

static void worker_files( uint32_t a_sent, uint32_t a_pending, uint8_t a_percent )
{
    portENTER_CRITICAL( &state_lock );
    if( !cancel_requested )
    {
        status.files_sent = a_sent;
        status.files_pending = a_pending;
        status.file_percent = a_percent;
    }
    portEXIT_CRITICAL( &state_lock );
}

/** @brief Record why the attempt failed; the first reason wins. */
static void worker_fail( esp_err_t a_error, int a_http_status, const char *a_format, ... )
    __attribute__( ( format( printf, 3, 4 ) ) );
static void worker_fail( esp_err_t a_error, int a_http_status, const char *a_format, ... )
{
    if( UPLOAD_OUTCOME_NONE != outcome.outcome )
    {
        return;
    }
    outcome.outcome = UPLOAD_OUTCOME_FAILED;
    outcome.error = ESP_OK != a_error ? a_error : ESP_FAIL;
    outcome.http_status = a_http_status;
    va_list arguments;
    va_start( arguments, a_format );
    (void)vsnprintf( outcome.reason, sizeof( outcome.reason ), a_format, arguments );
    va_end( arguments );
}

/** @brief Name a failed request for the UI: the HTTP status, else the transport error. */
static void worker_fail_request( esp_err_t a_error, int a_http_status )
{
    if( a_http_status > 0 && 200 != a_http_status )
    {
        worker_fail( a_error, a_http_status, "HTTP %d", a_http_status );
        return;
    }
    switch( a_error )
    {
        case ESP_ERR_TIMEOUT:
            worker_fail( a_error, a_http_status, "Server timed out" );
            break;
        case ESP_ERR_INVALID_RESPONSE:
            worker_fail( a_error, a_http_status, "Unexpected server reply" );
            break;
        case ESP_ERR_NO_MEM:
            worker_fail( a_error, a_http_status, "Out of memory" );
            break;
        case ESP_ERR_HTTP_CONNECT:
            worker_fail( a_error, a_http_status, "Could not reach the server" );
            break;
        default:
            worker_fail( a_error, a_http_status, "Connection failed" );
            break;
    }
}

/* --- Settings persistence (main task) --------------------------------------------------------- */

static bool load_token( void )
{
    char stored[ UPLOAD_TOKEN_HEX_LENGTH + 1U ] = { 0 };
    size_t length = 0U;
    if( ESP_OK != system_store_read( UPLOAD_TOKEN_KEY, stored, sizeof( stored ), &length ) ||
        UPLOAD_TOKEN_HEX_LENGTH != length || !all_hex( stored, UPLOAD_TOKEN_HEX_LENGTH ) )
    {
        return false;
    }
    for( size_t index = 0U; index < UPLOAD_TOKEN_HEX_LENGTH; ++index )
    {
        token_hex[ index ] = (char)tolower( (unsigned char)stored[ index ] );
    }
    token_hex[ UPLOAD_TOKEN_HEX_LENGTH ] = '\0';
    return true;
}

/**
 * @brief Make sure the token in use is the stored one.
 * @details When the internal store was not ready at init, a stored token may exist that the
 *          RAM token does not match. The stored one wins: a server keeps the first token it
 *          approved, so overwriting it would lose the enrollment.
 */
static void persist_token( void )
{
    if( token_persisted )
    {
        return;
    }
    if( load_token() )
    {
        token_persisted = true;
        compute_fingerprint();
        return;
    }
    const esp_err_t result =
        system_store_write( UPLOAD_TOKEN_KEY, token_hex, UPLOAD_TOKEN_HEX_LENGTH );
    token_persisted = ESP_OK == result;
    if( !token_persisted )
    {
        ESP_LOGW(
            TAG, "upload token not yet persisted (%s); retried later", esp_err_to_name( result ) );
    }
}

static void load_endpoint( void )
{
    char stored[ UPLOAD_ENDPOINT_MAX + 1U ] = { 0 };
    size_t length = 0U;
    char normalized[ UPLOAD_ENDPOINT_MAX + 1U ];
    if( ESP_OK ==
            system_store_read( UPLOAD_ENDPOINT_KEY, stored, sizeof( stored ) - 1U, &length ) &&
        length < sizeof( stored ) )
    {
        stored[ length ] = '\0';
        if( ESP_OK == normalize_endpoint( stored, normalized ) )
        {
            copy_text( endpoint, sizeof( endpoint ), normalized );
            return;
        }
    }
    copy_text( endpoint, sizeof( endpoint ), UPLOAD_DEFAULT_ENDPOINT );
}

static uint32_t load_sources( void )
{
    upload_sources_record_t stored = { 0 };
    size_t length = 0U;
    if( ESP_OK != system_store_read( UPLOAD_SOURCES_KEY, &stored, sizeof( stored ), &length ) )
    {
        return UPLOAD_SOURCES_ALL;
    }
    if( sizeof( stored ) == length && UPLOAD_SOURCES_MAGIC == stored.magic )
    {
        /* A source the saved choice did not know yet starts on. */
        return ( stored.mask & stored.known & UPLOAD_SOURCES_ALL ) |
               ( UPLOAD_SOURCES_ALL & ~stored.known );
    }
    if( sizeof( upload_sources_record_v1_t ) == length && UPLOAD_SOURCES_V1_MAGIC == stored.magic )
    {
        /* Bits 0..3 are unchanged; Logs moved from bit 4 to make room for Probes, which is on. */
        const uint32_t kept = stored.mask & ( ( 1U << UPLOAD_SOURCE_PROBES ) - 1U );
        const uint32_t logs =
            0U != ( stored.mask & ( 1U << UPLOAD_SOURCE_PROBES ) ) ? 1U << UPLOAD_SOURCE_LOGS : 0U;
        return kept | logs | ( 1U << UPLOAD_SOURCE_PROBES );
    }
    return UPLOAD_SOURCES_ALL;
}

static void load_last( void )
{
    upload_last_record_t stored = { 0 };
    size_t length = 0U;
    memset( &last_record, 0, sizeof( last_record ) );
    last_record.magic = UPLOAD_LAST_MAGIC;
    last_record.endpoint_hash = hash32( endpoint, strlen( endpoint ) );
    if( ESP_OK == system_store_read( UPLOAD_LAST_KEY, &stored, sizeof( stored ), &length ) &&
        sizeof( stored ) == length && UPLOAD_LAST_MAGIC == stored.magic )
    {
        last_record.last_success_utc = stored.last_success_utc;
        last_record.last_sent = stored.last_sent;
        last_record.last_accepted = stored.last_accepted;
        /* An enrollment state belongs to the endpoint that reported it. */
        if( stored.endpoint_hash == last_record.endpoint_hash &&
            stored.enrollment <= (uint32_t)UPLOAD_ENROLLMENT_BUSY )
        {
            last_record.enrollment = stored.enrollment;
        }
    }
}

static void persist_last( upload_enrollment_t a_enrollment )
{
    char current[ UPLOAD_ENDPOINT_MAX + 1U ];
    portENTER_CRITICAL( &state_lock );
    copy_text( current, sizeof( current ), endpoint );
    portEXIT_CRITICAL( &state_lock );
    last_record.enrollment = (uint32_t)a_enrollment;
    last_record.endpoint_hash = hash32( current, strlen( current ) );
    const esp_err_t result =
        system_store_write( UPLOAD_LAST_KEY, &last_record, sizeof( last_record ) );
    if( ESP_OK != result )
    {
        ESP_LOGW( TAG, "could not save the upload summary: %s", esp_err_to_name( result ) );
    }
}

static const char *idle_message( upload_enrollment_t a_enrollment )
{
    switch( a_enrollment )
    {
        case UPLOAD_ENROLLMENT_APPROVED:
            return "Ready";
        case UPLOAD_ENROLLMENT_PENDING:
            return "Waiting for approval";
        case UPLOAD_ENROLLMENT_REVOKED:
            return "Revoked by the server";
        case UPLOAD_ENROLLMENT_CONFLICT:
            return "Conflict: an admin must Remove it";
        default:
            return "Not enrolled yet; Upload now enrolls";
    }
}

/* --- SD files --------------------------------------------------------------------------------- */

static void upload_path( const char *a_name, char *a_out, size_t a_capacity )
{
    (void)snprintf( a_out, a_capacity, UPLOAD_DIRECTORY "/%s", a_name );
}

static esp_err_t ensure_upload_directory( void )
{
    struct stat info;
    if( 0 == stat( UPLOAD_DIRECTORY, &info ) )
    {
        return S_ISDIR( info.st_mode ) ? ESP_OK : ESP_ERR_INVALID_STATE;
    }
    if( 0 == mkdir( UPLOAD_DIRECTORY, 0755 ) || EEXIST == errno )
    {
        return ESP_OK;
    }
    ESP_LOGW( TAG, "cannot create %s: errno=%d", UPLOAD_DIRECTORY, errno );
    return ESP_FAIL;
}

/** @brief Read a bookkeeping file that must be exactly a_length bytes. */
static esp_err_t meta_read( const char *a_path, void *a_data, size_t a_length )
{
    FILE *file = fopen( a_path, "rb" );
    if( NULL == file )
    {
        return ENOENT == errno ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    uint8_t extra = 0U;
    const size_t read = fread( a_data, 1U, a_length, file );
    const bool exact = read == a_length && 0U == fread( &extra, 1U, 1U, file );
    const bool failed = 0 != ferror( file );
    (void)fclose( file );
    if( failed )
    {
        return ESP_FAIL;
    }
    return exact ? ESP_OK : ESP_ERR_INVALID_SIZE;
}

/** @brief Replace a bookkeeping file and make it durable. */
static esp_err_t meta_write( const char *a_path,
                             const void *a_head,
                             size_t a_head_length,
                             const void *a_data,
                             size_t a_length )
{
    FILE *file = fopen( a_path, "wb" );
    if( NULL == file )
    {
        return ESP_FAIL;
    }
    bool ok = a_head_length == fwrite( a_head, 1U, a_head_length, file );
    if( ok && 0U < a_length )
    {
        ok = a_length == fwrite( a_data, 1U, a_length, file );
    }
    ok = ok && 0 == fflush( file ) && 0 == fsync( fileno( file ) );
    if( 0 != fclose( file ) )
    {
        ok = false;
    }
    return ok ? ESP_OK : ESP_FAIL;
}

static void slot_path( const char *a_stem, unsigned a_slot, char *a_out, size_t a_capacity )
{
    (void)snprintf( a_out, a_capacity, UPLOAD_DIRECTORY "/%s-%u.bin", a_stem, a_slot );
}

static uint32_t slot_checksum( const upload_slot_header_t *a_header, const void *a_payload )
{
    uint32_t hash =
        fnv32( UPLOAD_FNV32_SEED, a_header, offsetof( upload_slot_header_t, checksum ) );
    return fnv32( hash, a_payload, a_header->length );
}

/**
 * @brief Load the newest intact slot of a_stem into a_payload.
 * @details Missing, torn or unreadable slots are ignored; a_slots->loaded says whether one
 *          verified. The payload's own meaning (dataset, source) is the caller's to check.
 */
static void
slots_load( const char *a_stem, void *a_payload, size_t a_length, upload_slots_t *a_slots )
{
    upload_slot_header_t headers[ 2 ] = { 0 };
    bool present[ 2 ] = { false, false };
    char path[ UPLOAD_PATH_MAX ];
    memset( a_slots, 0, sizeof( *a_slots ) );
    for( unsigned slot = 0U; slot < 2U; ++slot )
    {
        slot_path( a_stem, slot, path, sizeof( path ) );
        FILE *file = fopen( path, "rb" );
        if( NULL == file )
        {
            continue;
        }
        present[ slot ] = sizeof( headers[ slot ] ) ==
                              fread( &headers[ slot ], 1U, sizeof( headers[ slot ] ), file ) &&
                          UPLOAD_SLOT_MAGIC == headers[ slot ].magic &&
                          a_length == headers[ slot ].length;
        (void)fclose( file );
    }
    unsigned order[ 2 ] = { 0U, 1U };
    if( present[ 0 ] && present[ 1 ] &&
        (int32_t)( headers[ 1 ].generation - headers[ 0 ].generation ) > 0 )
    {
        order[ 0 ] = 1U;
        order[ 1 ] = 0U;
    }
    for( unsigned candidate = 0U; candidate < 2U; ++candidate )
    {
        const unsigned slot = order[ candidate ];
        if( !present[ slot ] )
        {
            continue;
        }
        slot_path( a_stem, slot, path, sizeof( path ) );
        FILE *file = fopen( path, "rb" );
        if( NULL == file )
        {
            continue;
        }
        const bool read = 0 == fseek( file, (long)sizeof( upload_slot_header_t ), SEEK_SET ) &&
                          a_length == fread( a_payload, 1U, a_length, file );
        (void)fclose( file );
        if( read && slot_checksum( &headers[ slot ], a_payload ) == headers[ slot ].checksum )
        {
            a_slots->generation = headers[ slot ].generation;
            a_slots->slot = (uint8_t)slot;
            a_slots->loaded = true;
            return;
        }
    }
    memset( a_payload, 0, a_length );
}

/** @brief Write a_payload to the slot not holding the newest copy. */
static esp_err_t
slots_save( const char *a_stem, const void *a_payload, size_t a_length, upload_slots_t *a_slots )
{
    upload_slot_header_t header = {
        .magic = UPLOAD_SLOT_MAGIC,
        .generation = a_slots->generation + 1U,
        .length = (uint32_t)a_length,
    };
    header.checksum = slot_checksum( &header, a_payload );
    const unsigned slot = a_slots->loaded ? 1U - a_slots->slot : 0U;
    char path[ UPLOAD_PATH_MAX ];
    slot_path( a_stem, slot, path, sizeof( path ) );
    const esp_err_t result = meta_write( path, &header, sizeof( header ), a_payload, a_length );
    if( ESP_OK == result )
    {
        a_slots->generation = header.generation;
        a_slots->slot = (uint8_t)slot;
        a_slots->loaded = true;
    }
    return result;
}

/* --- Source identities and datasets ----------------------------------------------------------- */

static uint32_t identity_checksum( const upload_identity_t *a_identity )
{
    return hash32( a_identity, offsetof( upload_identity_t, checksum ) );
}

/**
 * @brief Load the card-local identity of a source, creating a random one when it is missing,
 *        damaged, or a_renew asks for a fresh one.
 */
static esp_err_t identity_load( uint8_t a_tag, bool a_renew, upload_identity_t *a_identity )
{
    char name[ 24 ];
    char path[ UPLOAD_PATH_MAX ];
    (void)snprintf( name, sizeof( name ), "source-%u.id", (unsigned)a_tag );
    upload_path( name, path, sizeof( path ) );
    if( !a_renew )
    {
        const esp_err_t result = meta_read( path, a_identity, sizeof( *a_identity ) );
        if( ESP_OK == result && UPLOAD_IDENTITY_MAGIC == a_identity->magic &&
            identity_checksum( a_identity ) == a_identity->checksum )
        {
            return ESP_OK;
        }
        if( ESP_FAIL == result )
        {
            return result; /* An I/O error, not a missing file: never replace the identity. */
        }
    }
    memset( a_identity, 0, sizeof( *a_identity ) );
    a_identity->magic = UPLOAD_IDENTITY_MAGIC;
    esp_fill_random( a_identity->id, sizeof( a_identity->id ) );
    a_identity->checksum = identity_checksum( a_identity );
    return meta_write( path, a_identity, sizeof( *a_identity ), NULL, 0U );
}

/** Bits 51..62 of every seq of a source with this identity: 1..4095, never 0. */
static uint32_t identity_epoch( const upload_identity_t *a_identity )
{
    return hash32( a_identity->id, sizeof( a_identity->id ) ) % UPLOAD_RECORD_EPOCH_MAX + 1U;
}

/** A dataset: this endpoint, device and token, and the approval that admitted them. A new
    approval (a wiped server, for instance) starts every source and capture over. */
static uint64_t dataset_key( void )
{
    const char *parts[] = {
        task_args.endpoint, task_args.device_id, task_args.token_hex, task_args.enrollment_id };
    uint64_t hash = UPLOAD_FNV64_SEED;
    for( size_t part = 0U; part < sizeof( parts ) / sizeof( parts[ 0 ] ); ++part )
    {
        for( const unsigned char *cursor_char = (const unsigned char *)parts[ part ];
             '\0' != *cursor_char;
             ++cursor_char )
        {
            hash = ( hash ^ *cursor_char ) * UPLOAD_FNV64_PRIME;
        }
        hash *= UPLOAD_FNV64_PRIME; /* Separator. */
    }
    return hash;
}

/** @brief Parse the key of "ds-<16 hex digits>..."; false for any other name. */
static bool parse_dataset_name( const char *a_name, uint64_t *a_key, const char **a_rest )
{
    if( 0 != strncmp( a_name, "ds-", 3U ) )
    {
        return false;
    }
    uint64_t key = 0U;
    const char *text = a_name + 3;
    for( unsigned digit = 0U; digit < 16U; ++digit, ++text )
    {
        const int value = tolower( (unsigned char)*text );
        if( 0 == isxdigit( value ) )
        {
            return false;
        }
        key = ( key << 4U ) | (uint64_t)( 0 != isdigit( value ) ? value - '0' : value - 'a' + 10 );
    }
    *a_key = key;
    *a_rest = text;
    return true;
}

static uint32_t dataset_checksum( const upload_dataset_t *a_dataset )
{
    return hash32( a_dataset, offsetof( upload_dataset_t, checksum ) );
}

static bool dataset_valid( const upload_dataset_t *a_dataset, uint64_t a_key )
{
    return UPLOAD_DATASET_MAGIC == a_dataset->magic &&
           UPLOAD_DATASET_VERSION == a_dataset->version && a_key == a_dataset->key &&
           '\0' == a_dataset->endpoint[ sizeof( a_dataset->endpoint ) - 1U ] &&
           '\0' == a_dataset->enrollment_id[ sizeof( a_dataset->enrollment_id ) - 1U ] &&
           dataset_checksum( a_dataset ) == a_dataset->checksum;
}

static int dataset_entry_compare( const void *a_left, const void *a_right )
{
    const uint32_t left = ( (const upload_dataset_entry_t *)a_left )->last_used;
    const uint32_t right = ( (const upload_dataset_entry_t *)a_right )->last_used;
    return left == right ? 0 : ( left > right ? -1 : 1 ); /* Most recently used first. */
}

/**
 * @brief Record this run's dataset and drop the ones it supersedes.
 * @details A descriptor of this endpoint under another key belongs to an earlier approval or
 *          token there and is removed with its checkpoints and receipts. Other backends keep
 *          their own cursors, up to UPLOAD_DATASET_MAX in all, least recently used dropped
 *          first. Pruning is best effort; only failing to record this dataset is an error.
 */
static esp_err_t datasets_begin( void )
{
    esp_err_t result = ensure_upload_directory();
    if( ESP_OK != result )
    {
        return result;
    }
    const uint64_t key = task_args.dataset_key;
    char name[ UPLOAD_NAME_MAX + 1U ];
    char path[ UPLOAD_PATH_MAX ];

    size_t name_count = 0U;
    bool listed = false;
    DIR *directory = opendir( UPLOAD_DIRECTORY );
    if( NULL != directory )
    {
        listed = true;
        for( struct dirent *entry = readdir( directory ); NULL != entry;
             entry = readdir( directory ) )
        {
            if( 0 != strncmp( entry->d_name, "ds-", 3U ) ||
                strlen( entry->d_name ) > UPLOAD_NAME_MAX )
            {
                continue;
            }
            if( name_count >= UPLOAD_META_LIST_MAX )
            {
                listed = false; /* Too many to judge safely; prune on a later run. */
                break;
            }
            copy_text( work->meta_names[ name_count++ ], UPLOAD_NAME_MAX + 1U, entry->d_name );
        }
        (void)closedir( directory );
    }

    upload_dataset_t stored;
    uint32_t last_used = 0U;
    size_t other_count = 0U;
    for( size_t index = 0U; listed && index < name_count; ++index )
    {
        uint64_t other = 0U;
        const char *rest = NULL;
        if( !parse_dataset_name( work->meta_names[ index ], &other, &rest ) ||
            0 != strcmp( rest, ".set" ) )
        {
            continue;
        }
        upload_path( work->meta_names[ index ], path, sizeof( path ) );
        if( ESP_OK != meta_read( path, &stored, sizeof( stored ) ) ||
            !dataset_valid( &stored, other ) )
        {
            continue; /* Unreadable: its key is not live, so its files go below. */
        }
        if( stored.last_used > last_used )
        {
            last_used = stored.last_used;
        }
        if( other != key && 0 != strcmp( stored.endpoint, task_args.endpoint ) )
        {
            work->datasets[ other_count++ ] =
                ( upload_dataset_entry_t ){ .key = other, .last_used = stored.last_used };
        }
    }

    upload_dataset_t current;
    memset( &current, 0, sizeof( current ) );
    current.magic = UPLOAD_DATASET_MAGIC;
    current.version = UPLOAD_DATASET_VERSION;
    current.key = key;
    current.last_used = last_used + 1U;
    copy_text( current.endpoint, sizeof( current.endpoint ), task_args.endpoint );
    copy_text( current.enrollment_id, sizeof( current.enrollment_id ), task_args.enrollment_id );
    current.checksum = dataset_checksum( &current );
    (void)snprintf( name, sizeof( name ), "ds-%016" PRIx64 ".set", key );
    upload_path( name, path, sizeof( path ) );
    result = meta_write( path, &current, sizeof( current ), NULL, 0U );
    if( ESP_OK != result || !listed )
    {
        return result;
    }

    qsort( work->datasets, other_count, sizeof( work->datasets[ 0 ] ), dataset_entry_compare );
    if( other_count > UPLOAD_DATASET_MAX - 1U )
    {
        other_count = UPLOAD_DATASET_MAX - 1U;
    }
    for( size_t index = 0U; index < name_count; ++index )
    {
        uint64_t other = 0U;
        const char *rest = NULL;
        if( !parse_dataset_name( work->meta_names[ index ], &other, &rest ) || other == key )
        {
            continue;
        }
        bool live = false;
        for( size_t kept = 0U; !live && kept < other_count; ++kept )
        {
            live = work->datasets[ kept ].key == other;
        }
        if( !live )
        {
            upload_path( work->meta_names[ index ], path, sizeof( path ) );
            ESP_LOGI( TAG, "dropping upload bookkeeping %s", work->meta_names[ index ] );
            (void)unlink( path );
        }
    }
    return ESP_OK;
}

/* --- HTTP ------------------------------------------------------------------------------------- */

static esp_err_t http_event( esp_http_client_event_t *a_event )
{
    if( NULL == a_event )
    {
        return ESP_OK;
    }
    /* esp_http_client ignores the handler's result; a short timeout returns a trickling read. */
    if( NULL != a_event->client && worker_aborted() )
    {
        (void)esp_http_client_set_timeout_ms( a_event->client, UPLOAD_HTTP_INTERRUPT_TIMEOUT_MS );
    }
    if( HTTP_EVENT_ON_DATA != a_event->event_id || NULL == a_event->data ||
        a_event->data_len <= 0 || NULL == work )
    {
        return ESP_OK;
    }
    size_t incoming = (size_t)a_event->data_len;
    const size_t room = UPLOAD_RESPONSE_MAX - response_length;
    if( incoming > room )
    {
        incoming = room;
        response_truncated = true; /* An error page, for instance; only the status matters. */
    }
    memcpy( work->response + response_length, a_event->data, incoming );
    response_length += incoming;
    work->response[ response_length ] = '\0';
    return ESP_OK;
}

/** @brief Whether the worker may start another blocking slice. */
static esp_err_t http_continue( int64_t a_progress_us, int64_t a_idle_timeout_us )
{
    if( worker_aborted() )
    {
        return ESP_ERR_INVALID_STATE;
    }
    if( now_us() - a_progress_us >= a_idle_timeout_us )
    {
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

static esp_err_t http_write_all( esp_http_client_handle_t a_client,
                                 const char *a_data,
                                 size_t a_length,
                                 int64_t a_idle_timeout_us,
                                 int64_t *a_progress_us )
{
    size_t written = 0U;
    while( written < a_length )
    {
        const esp_err_t allowed = http_continue( *a_progress_us, a_idle_timeout_us );
        if( ESP_OK != allowed )
        {
            return allowed;
        }
        const int chunk =
            esp_http_client_write( a_client, a_data + written, (int)( a_length - written ) );
        if( 0 == chunk )
        {
            continue; /* The socket did not take data within one slice; wait to the idle bound. */
        }
        if( chunk < 0 )
        {
            return ESP_FAIL;
        }
        written += (size_t)chunk;
        *a_progress_us = now_us();
    }
    return ESP_OK;
}

/**
 * @brief Run one request on the calling (worker) task in bounded I/O slices.
 * @details Cancellation never touches the transport from another task: stop() only shortens
 *          the client's timeout, and every slice re-checks the abort flags.
 */
static esp_err_t http_run( esp_http_client_handle_t a_client, const upload_request_t *a_request )
{
    const int idle_timeout_ms =
        a_request->idle_timeout_ms > 0 ? a_request->idle_timeout_ms : UPLOAD_HTTP_TIMEOUT_MS;
    const int64_t idle_timeout_us = (int64_t)idle_timeout_ms * 1000LL;
    int64_t progress_us = now_us();
    esp_err_t result = http_continue( progress_us, idle_timeout_us );
    if( ESP_OK != result )
    {
        return result;
    }
    const bool streamed = NULL != a_request->body_read;
    const bool has_body = ( streamed || NULL != a_request->body ) && a_request->body_length > 0U;
    if( a_request->body_length > (size_t)INT_MAX )
    {
        return ESP_ERR_INVALID_ARG;
    }

    (void)esp_http_client_set_timeout_ms( a_client, UPLOAD_HTTP_CONNECT_TIMEOUT_MS );
    result = esp_http_client_open( a_client, has_body ? (int)a_request->body_length : 0 );
    if( ESP_OK != result )
    {
        return result;
    }
    /* Publish the short slice before testing abort: stop() sets its flag before it shortens
       the timeout, so one of the two always takes effect. */
    (void)esp_http_client_set_timeout_ms( a_client, UPLOAD_HTTP_IO_SLICE_MS );
    progress_us = now_us();

    if( has_body && streamed )
    {
        size_t sent = 0U;
        while( ESP_OK == result && sent < a_request->body_length )
        {
            result = http_continue( progress_us, idle_timeout_us );
            if( ESP_OK != result )
            {
                break;
            }
            const size_t remaining = a_request->body_length - sent;
            const size_t wanted =
                remaining < UPLOAD_STREAM_PART_BYTES ? remaining : UPLOAD_STREAM_PART_BYTES;
            const int produced = a_request->body_read( a_request->body_context, work->io, wanted );
            if( produced <= 0 || (size_t)produced > wanted )
            {
                result = ESP_FAIL; /* Never send a short body. */
                break;
            }
            result = http_write_all(
                a_client, work->io, (size_t)produced, idle_timeout_us, &progress_us );
            sent += (size_t)produced;
        }
    }
    else if( has_body )
    {
        result = http_write_all(
            a_client, a_request->body, a_request->body_length, idle_timeout_us, &progress_us );
    }
    if( ESP_OK != result )
    {
        return result;
    }

    while( true )
    {
        result = http_continue( progress_us, idle_timeout_us );
        if( ESP_OK != result )
        {
            return result;
        }
        const int64_t headers = esp_http_client_fetch_headers( a_client );
        if( headers >= 0 )
        {
            break;
        }
        if( -(int64_t)ESP_ERR_HTTP_EAGAIN != headers )
        {
            return ESP_ERR_HTTP_FETCH_HEADER;
        }
    }

    progress_us = now_us();
    while( !esp_http_client_is_complete_data_received( a_client ) )
    {
        result = http_continue( progress_us, idle_timeout_us );
        if( ESP_OK != result )
        {
            return result;
        }
        /* The body reaches the response buffer through HTTP_EVENT_ON_DATA. */
        const int received = esp_http_client_read( a_client, work->io, (int)sizeof( work->io ) );
        if( received > 0 )
        {
            progress_us = now_us();
        }
        else if( -ESP_ERR_HTTP_EAGAIN != received )
        {
            if( !esp_http_client_is_complete_data_received( a_client ) )
            {
                return 0 == received ? ESP_ERR_HTTP_INCOMPLETE_DATA : ESP_FAIL;
            }
            break;
        }
    }
    return ESP_OK;
}

static void close_session( void )
{
    if( NULL != session_client )
    {
        esp_http_client_cleanup( session_client );
        session_client = NULL;
    }
}

/**
 * @brief Run one request, reusing the attempt's open connection when there is one.
 * @param a_reused Receives whether it went out on an already open connection.
 */
static esp_err_t request_once( const char *a_url,
                               const char *a_bearer,
                               const upload_request_t *a_request,
                               int *a_http_status,
                               bool *a_reused )
{
    response_length = 0U;
    response_truncated = false;
    work->response[ 0 ] = '\0';
    *a_http_status = 0;

    esp_http_client_handle_t client = session_client;
    session_client = NULL;
    *a_reused = NULL != client;
    if( NULL == client )
    {
        char user_agent[ 48 ];
        (void)snprintf(
            user_agent, sizeof( user_agent ), "Hotspotter/%s", firmware_identity()->version );
        const esp_http_client_config_t config = {
            .url = a_url,
            .method = HTTP_METHOD_POST,
            .event_handler = http_event,
            .crt_bundle_attach = esp_crt_bundle_attach,
            .timeout_ms = UPLOAD_HTTP_CONNECT_TIMEOUT_MS,
            .disable_auto_redirect = true,
            .user_agent = user_agent,
        };
        client = esp_http_client_init( &config );
        if( NULL == client )
        {
            return ESP_ERR_NO_MEM;
        }
    }
    else
    {
        /* Same host, so the client keeps its connection across the path change. */
        (void)esp_http_client_set_url( client, a_url );
        (void)esp_http_client_set_method( client, HTTP_METHOD_POST );
    }

    portENTER_CRITICAL( &state_lock );
    active_client = client;
    const bool aborted_before = cancel_requested || network_abort;
    portEXIT_CRITICAL( &state_lock );

    esp_err_t result = ESP_ERR_INVALID_STATE;
    if( !aborted_before )
    {
        (void)esp_http_client_set_header( client,
                                          "Content-Type",
                                          NULL != a_request->content_type ? a_request->content_type
                                                                          : "application/json" );
        if( NULL != a_request->filename )
        {
            (void)esp_http_client_set_header( client, "X-Filename", a_request->filename );
        }
        else
        {
            (void)esp_http_client_delete_header( client, "X-Filename" );
        }
        if( NULL != a_bearer )
        {
            char header[ UPLOAD_TOKEN_HEX_LENGTH + 8U ];
            (void)snprintf( header, sizeof( header ), "Bearer %s", a_bearer );
            (void)esp_http_client_set_header( client, "Authorization", header );
        }
        else
        {
            (void)esp_http_client_delete_header( client, "Authorization" );
        }
        result = http_run( client, a_request );
        *a_http_status = esp_http_client_get_status_code( client );
        if( ESP_OK != result && !worker_aborted() )
        {
            int tls_code = 0;
            int tls_flags = 0;
            const int socket_errno = esp_http_client_get_errno( client );
            const esp_err_t tls_error =
                esp_http_client_get_and_clear_last_tls_error( client, &tls_code, &tls_flags );
            ESP_LOGW( TAG,
                      "transport error %s errno=%d tls=%s code=%d flags=0x%x reused=%d",
                      esp_err_to_name( result ),
                      socket_errno,
                      esp_err_to_name( tls_error ),
                      tls_code,
                      (unsigned)tls_flags,
                      *a_reused ? 1 : 0 );
        }
    }

    portENTER_CRITICAL( &state_lock );
    active_client = NULL;
    portEXIT_CRITICAL( &state_lock );

    /* Keep the connection only after a complete exchange the server agreed to continue. */
    const bool keep = ESP_OK == result && !worker_aborted() &&
                      esp_http_client_is_complete_data_received( client ) &&
                      esp_http_client_is_persistent_connection( client );
    if( keep )
    {
        session_client = client;
    }
    else
    {
        esp_http_client_cleanup( client );
    }
    return result;
}

/**
 * @brief Run a request; a buffered one is retried once on a fresh connection when a kept one
 *        turns out to have been closed while idle.
 * @details Enrollment and seq-keyed record batches are idempotent, so the resend is safe. A
 *          streamed body cannot be replayed, so it always starts on a fresh connection.
 */
static esp_err_t perform_request( const char *a_url,
                                  const char *a_bearer,
                                  const upload_request_t *a_request,
                                  int *a_http_status )
{
    if( NULL != a_request->body_read )
    {
        close_session();
    }
    bool reused = false;
    esp_err_t result = request_once( a_url, a_bearer, a_request, a_http_status, &reused );
    if( ESP_OK != result && reused && 0 == *a_http_status && NULL == a_request->body_read &&
        !worker_aborted() )
    {
        ESP_LOGI( TAG, "kept connection failed; retrying on a new one" );
        result = request_once( a_url, a_bearer, a_request, a_http_status, &reused );
    }
    return result;
}

/* --- Enrollment ------------------------------------------------------------------------------- */

static upload_enrollment_t parse_enrollment( void )
{
    if( 0U == response_length || response_truncated )
    {
        return UPLOAD_ENROLLMENT_UNKNOWN;
    }
    cJSON *root = cJSON_ParseWithLength( work->response, response_length );
    const char *state = cJSON_GetStringValue( cJSON_GetObjectItemCaseSensitive( root, "status" ) );
    upload_enrollment_t result = UPLOAD_ENROLLMENT_UNKNOWN;
    if( NULL != state && 0 == strcmp( state, "approved" ) )
    {
        /* Without its enrollment ID the device cannot tell this approval's dataset from an
           earlier one, so an approval without a well-formed one is not accepted. */
        const char *id =
            cJSON_GetStringValue( cJSON_GetObjectItemCaseSensitive( root, "enrollment_id" ) );
        if( NULL != id && UPLOAD_ENROLLMENT_ID_LENGTH == strlen( id ) &&
            all_hex( id, UPLOAD_ENROLLMENT_ID_LENGTH ) )
        {
            for( size_t index = 0U; index < UPLOAD_ENROLLMENT_ID_LENGTH; ++index )
            {
                task_args.enrollment_id[ index ] = (char)tolower( (unsigned char)id[ index ] );
            }
            task_args.enrollment_id[ UPLOAD_ENROLLMENT_ID_LENGTH ] = '\0';
            result = UPLOAD_ENROLLMENT_APPROVED;
        }
    }
    else if( NULL != state && 0 == strcmp( state, "pending" ) )
    {
        result = UPLOAD_ENROLLMENT_PENDING;
    }
    else if( NULL != state && 0 == strcmp( state, "revoked" ) )
    {
        result = UPLOAD_ENROLLMENT_REVOKED;
    }
    cJSON_Delete( root );
    return result;
}

/**
 * @brief Knock on POST {endpoint}enroll.
 * @return true when approved and the attempt may send; otherwise outcome is set.
 */
static bool enroll( void )
{
    char url[ UPLOAD_URL_MAX ];
    char body[ UPLOAD_ENROLL_BODY_MAX ];
    build_url( task_args.endpoint, "enroll", url, sizeof( url ) );
    /* Device ID and token are lowercase hex; nothing in the body needs escaping. */
    const int length = snprintf( body,
                                 sizeof( body ),
                                 "{\"device_id\":\"%s\",\"token\":\"%s\",\"nickname\":\"%s\"}",
                                 task_args.device_id,
                                 task_args.token_hex,
                                 UPLOAD_NICKNAME );
    const upload_request_t request = { .body = body, .body_length = (size_t)length };
    int http_status = 0;
    const esp_err_t result = perform_request( url, NULL, &request, &http_status );
    if( worker_aborted() )
    {
        return false;
    }
    if( 409 == http_status )
    {
        worker_enrollment( UPLOAD_ENROLLMENT_CONFLICT, http_status );
        outcome.outcome = UPLOAD_OUTCOME_CONFLICT;
        outcome.http_status = http_status;
        return false;
    }
    if( 503 == http_status )
    {
        worker_enrollment( UPLOAD_ENROLLMENT_BUSY, http_status );
        worker_fail( ESP_FAIL, http_status, "Server busy: too many pending" );
        return false;
    }
    if( ESP_OK != result || 200 != http_status )
    {
        worker_enrollment( UPLOAD_ENROLLMENT_UNKNOWN, http_status );
        worker_fail_request( result, http_status );
        return false;
    }
    const upload_enrollment_t enrollment = parse_enrollment();
    worker_enrollment( enrollment, http_status );
    switch( enrollment )
    {
        case UPLOAD_ENROLLMENT_APPROVED:
            return true;
        case UPLOAD_ENROLLMENT_PENDING:
            outcome.outcome = UPLOAD_OUTCOME_PENDING;
            return false;
        case UPLOAD_ENROLLMENT_REVOKED:
            outcome.outcome = UPLOAD_OUTCOME_REVOKED;
            return false;
        default:
            worker_fail( ESP_ERR_INVALID_RESPONSE, 0, "Unexpected enroll reply" );
            return false;
    }
}

/* --- Record batches --------------------------------------------------------------------------- */

static bool batch_append( const char *a_text )
{
    const size_t length = strlen( a_text );
    if( length >= UPLOAD_BODY_MAX - batch_length )
    {
        return false;
    }
    memcpy( batch_body + batch_length, a_text, length + 1U );
    batch_length += length;
    return true;
}

static bool batch_open( void )
{
    char prefix[ 40 ];
    batch_length = 0U;
    (void)snprintf(
        prefix, sizeof( prefix ), "{\"schema\":%d,\"records\":[", UPLOAD_RECORD_SCHEMA );
    return batch_append( prefix );
}

/** @brief Print one record straight into the PSRAM body; the batch never exists as a tree. */
static bool batch_add( cJSON *a_record, bool a_first )
{
    const size_t restore = batch_length;
    bool added = a_first || batch_append( "," );
    if( added )
    {
        /* cJSON_PrintPreallocated wants spare bytes; "]}" stays free as well. */
        const size_t room = UPLOAD_BODY_MAX - batch_length;
        added = room > 16U && room <= (size_t)INT_MAX &&
                cJSON_PrintPreallocated(
                    a_record, batch_body + batch_length, (int)( room - 8U ), false );
    }
    cJSON_Delete( a_record );
    if( added )
    {
        batch_length += strlen( batch_body + batch_length );
    }
    else
    {
        batch_length = restore;
        batch_body[ batch_length ] = '\0';
    }
    return added;
}

static bool parse_accepted( uint32_t *a_accepted )
{
    if( 0U == response_length || response_truncated )
    {
        return false;
    }
    cJSON *root = cJSON_ParseWithLength( work->response, response_length );
    const cJSON *item = cJSON_GetObjectItemCaseSensitive( root, "accepted" );
    const bool valid = cJSON_IsNumber( item ) && item->valuedouble >= 0.0 &&
                       item->valuedouble <= (double)UINT32_MAX;
    if( valid )
    {
        *a_accepted = (uint32_t)item->valuedouble;
    }
    cJSON_Delete( root );
    return valid;
}

/**
 * @brief POST the batch body to v1/records.
 * @return ESP_OK with *a_accepted set, otherwise a failure already recorded in outcome.
 */
static esp_err_t post_batch( const char *a_label, uint32_t *a_accepted )
{
    char url[ UPLOAD_URL_MAX ];
    build_url( task_args.endpoint, "v1/records", url, sizeof( url ) );
    const upload_request_t request = { .body = batch_body, .body_length = batch_length };
    int http_status = 0;
    esp_err_t result = perform_request( url, task_args.token_hex, &request, &http_status );
    if( worker_aborted() )
    {
        return ESP_ERR_INVALID_STATE;
    }
    if( ESP_OK != result || 200 != http_status )
    {
        ESP_LOGW( TAG,
                  "%s batch failed: %s (HTTP %d) %.*s",
                  a_label,
                  esp_err_to_name( result ),
                  http_status,
                  (int)( response_length < 160U ? response_length : 160U ),
                  work->response );
        worker_fail_request( result, http_status );
        return ESP_OK != result ? result : ESP_FAIL;
    }
    if( !parse_accepted( a_accepted ) )
    {
        /* A proxy answering 200 must not pass for the server storing the batch. */
        worker_fail_request( ESP_ERR_INVALID_RESPONSE, http_status );
        return ESP_ERR_INVALID_RESPONSE;
    }
    return ESP_OK;
}

/* --- Record sources --------------------------------------------------------------------------- */

static bool history_file_key( const char *a_directory, const char *a_name, uint32_t *a_key )
{
    (void)a_directory;
    return upload_record_history_key( a_name, a_key );
}

static bool sightings_file_key( const char *a_directory, const char *a_name, uint32_t *a_key )
{
    (void)a_directory;
    return upload_record_sightings_key( a_name, a_key );
}

static bool track_file_key( const char *a_directory, const char *a_name, uint32_t *a_key )
{
    (void)a_directory;
    return upload_record_breadcrumbs_key( a_name, a_key );
}

static bool lora_file_key( const char *a_directory, const char *a_name, uint32_t *a_key )
{
    (void)a_directory;
    return upload_record_lora_key( a_name, a_key );
}

/* Log ring slots are ordered by the sequence their first line carries. */
static bool log_file_key( const char *a_directory, const char *a_name, uint32_t *a_key )
{
    if( !upload_record_log_name( a_name ) )
    {
        return false;
    }
    char path[ UPLOAD_PATH_MAX ];
    char line[ 64 ];
    (void)snprintf( path, sizeof( path ), "%s/%s", a_directory, a_name );
    FILE *file = fopen( path, "r" );
    if( NULL == file )
    {
        return false;
    }
    const bool read = NULL != fgets( line, sizeof( line ), file );
    (void)fclose( file );
    return read && upload_record_log_sequence( line, a_key );
}

static const upload_stream_t history_stream = {
    .source = UPLOAD_SOURCE_HISTORY,
    .tag = UPLOAD_RECORD_TAG_HISTORY,
    .kind = UPLOAD_RECORD_KIND_HISTORY,
    .directory = UPLOAD_HISTORY_DIRECTORY,
    .file_key = history_file_key,
};
static const upload_stream_t sightings_stream = {
    .source = UPLOAD_SOURCE_SIGHTINGS,
    .tag = UPLOAD_RECORD_TAG_SIGHTINGS,
    .kind = UPLOAD_RECORD_KIND_SIGHTING,
    .directory = UPLOAD_SIGHTINGS_DIRECTORY,
    .file_key = sightings_file_key,
};
static const upload_stream_t track_stream = {
    .source = UPLOAD_SOURCE_TRACK,
    .tag = UPLOAD_RECORD_TAG_TRACK,
    .kind = UPLOAD_RECORD_KIND_BREADCRUMB,
    .directory = UPLOAD_TRACK_DIRECTORY,
    .file_key = track_file_key,
};
static const upload_stream_t lora_stream = {
    .source = UPLOAD_SOURCE_LORA,
    .tag = UPLOAD_RECORD_TAG_LORA,
    .kind = UPLOAD_RECORD_KIND_LORA,
    .directory = LORA_DIRECTORY,
    .file_key = lora_file_key,
};
static const upload_stream_t logs_stream = {
    .source = UPLOAD_SOURCE_LOGS,
    .tag = UPLOAD_RECORD_TAG_LOGS,
    .kind = UPLOAD_RECORD_KIND_LOG,
    .directory = STORAGE_LOG_DIRECTORY,
    .file_key = log_file_key,
};

static int file_entry_compare( const void *a_left, const void *a_right )
{
    const uint32_t left = ( (const upload_file_entry_t *)a_left )->key;
    const uint32_t right = ( (const upload_file_entry_t *)a_right )->key;
    return left == right ? 0 : ( left < right ? -1 : 1 );
}

/**
 * @brief Add a file to work->files, keeping the lowest keys when the list is full.
 * @return The entry the file now occupies, or NULL when it was left out.
 */
static upload_file_entry_t *file_list_insert( size_t *a_count, uint32_t a_key, const char *a_name )
{
    size_t index = *a_count;
    if( index >= UPLOAD_FILE_LIST_MAX )
    {
        size_t highest = 0U;
        for( size_t candidate = 1U; candidate < UPLOAD_FILE_LIST_MAX; ++candidate )
        {
            if( work->files[ candidate ].key > work->files[ highest ].key )
            {
                highest = candidate;
            }
        }
        if( a_key >= work->files[ highest ].key )
        {
            return NULL; /* Later files wait for the next run. */
        }
        index = highest;
    }
    else
    {
        ++*a_count;
    }
    upload_file_entry_t *entry = &work->files[ index ];
    memset( entry, 0, sizeof( *entry ) );
    entry->key = a_key;
    copy_text( entry->name, sizeof( entry->name ), a_name );
    return entry;
}

/**
 * @brief List the stream's files with a key of at least a_min_key, oldest first.
 * @param a_any Receives whether any file of the stream exists at all.
 * @param a_newest Receives the highest key of all of them.
 */
static esp_err_t stream_list( uint32_t a_min_key, bool *a_any, uint32_t *a_newest )
{
    const upload_stream_t *stream = reader.stream;
    *a_any = false;
    *a_newest = 0U;
    reader.count = 0U;
    DIR *directory = opendir( stream->directory );
    if( NULL == directory )
    {
        return ENOENT == errno ? ESP_OK : ESP_FAIL; /* Never written on this card. */
    }
    for( struct dirent *entry = readdir( directory ); NULL != entry; entry = readdir( directory ) )
    {
        uint32_t key = 0U;
        if( strlen( entry->d_name ) > UPLOAD_NAME_MAX ||
            !stream->file_key( stream->directory, entry->d_name, &key ) )
        {
            continue;
        }
        if( !*a_any || key > *a_newest )
        {
            *a_newest = key;
        }
        *a_any = true;
        if( key >= a_min_key )
        {
            (void)file_list_insert( &reader.count, key, entry->d_name );
        }
    }
    (void)closedir( directory );
    qsort( work->files, reader.count, sizeof( work->files[ 0 ] ), file_entry_compare );
    return ESP_OK;
}

static void stream_file_path( size_t a_index, char *a_out, size_t a_capacity )
{
    (void)snprintf(
        a_out, a_capacity, "%s/%s", reader.stream->directory, work->files[ a_index ].name );
}

/**
 * @brief Hash the first a_length bytes of an open file and seek back to a_offset.
 * @return ESP_ERR_INVALID_SIZE when the file is shorter than a_length.
 */
static esp_err_t file_anchor( FILE *a_file, uint32_t a_length, uint32_t a_offset, uint32_t *a_hash )
{
    if( a_length > UPLOAD_ANCHOR_BYTES || 0 != fseek( a_file, 0L, SEEK_SET ) )
    {
        return ESP_FAIL;
    }
    char bytes[ UPLOAD_ANCHOR_BYTES ];
    const size_t read = fread( bytes, 1U, a_length, a_file );
    if( 0 != ferror( a_file ) )
    {
        return ESP_FAIL;
    }
    if( read != a_length )
    {
        return ESP_ERR_INVALID_SIZE;
    }
    *a_hash = hash32( bytes, a_length );
    return 0 == fseek( a_file, (long)a_offset, SEEK_SET ) ? ESP_OK : ESP_FAIL;
}

static esp_err_t cursor_save( const upload_cursor_t *a_next )
{
    const esp_err_t result = slots_save( cursor_stem, a_next, sizeof( *a_next ), &cursor_slots );
    if( ESP_OK == result )
    {
        cursor = *a_next;
    }
    return result;
}

/** @brief Load the source identity and this dataset's cursor for the reader's stream. */
static esp_err_t cursor_begin( void )
{
    const upload_stream_t *stream = reader.stream;
    esp_err_t result = identity_load( stream->tag, false, &stream_identity );
    if( ESP_OK != result )
    {
        return result;
    }
    stream_epoch = identity_epoch( &stream_identity );
    (void)snprintf( cursor_stem,
                    sizeof( cursor_stem ),
                    "ds-%016" PRIx64 "-s%u",
                    task_args.dataset_key,
                    (unsigned)stream->tag );
    slots_load( cursor_stem, &cursor, sizeof( cursor ), &cursor_slots );
    const bool valid =
        cursor_slots.loaded && UPLOAD_CURSOR_MAGIC == cursor.magic && stream->tag == cursor.tag &&
        task_args.dataset_key == cursor.dataset_key &&
        0 == memcmp( cursor.source_id, stream_identity.id, sizeof( cursor.source_id ) );
    if( !valid )
    {
        memset( &cursor, 0, sizeof( cursor ) );
        cursor.magic = UPLOAD_CURSOR_MAGIC;
        cursor.tag = stream->tag;
        cursor.dataset_key = task_args.dataset_key;
        memcpy( cursor.source_id, stream_identity.id, sizeof( cursor.source_id ) );
    }
    return ESP_OK;
}

/**
 * @brief The data under the cursor was replaced: give the source a new identity, so its seq
 *        epoch changes and nothing re-sent is mistaken for a duplicate, and start over.
 */
static esp_err_t stream_reset( const char *a_why )
{
    ESP_LOGW( TAG,
              "%s: %s; sending it again from the start",
              source_names[ reader.stream->source ],
              a_why );
    const esp_err_t result = identity_load( reader.stream->tag, true, &stream_identity );
    if( ESP_OK != result )
    {
        return result;
    }
    stream_epoch = identity_epoch( &stream_identity );
    cursor.segment = 0U;
    cursor.line = 0U;
    cursor.offset = 0U;
    cursor.anchor_length = 0U;
    cursor.anchor_hash = 0U;
    memcpy( cursor.source_id, stream_identity.id, sizeof( cursor.source_id ) );
    return ESP_OK;
}

/** @brief List the stream and position the reader at its cursor, detecting replaced data. */
static esp_err_t reader_begin( const upload_stream_t *a_stream )
{
    memset( &reader, 0, sizeof( reader ) );
    reader.stream = a_stream;
    esp_err_t result = cursor_begin();
    if( ESP_OK != result )
    {
        return result;
    }
    bool any = false;
    uint32_t newest = 0U;
    result = stream_list( cursor.segment, &any, &newest );
    if( ESP_OK != result )
    {
        return result;
    }
    const bool started = 0U != cursor.segment || 0U != cursor.line || 0U != cursor.offset;
    const char *replaced = NULL;
    if( started && !any )
    {
        replaced = "every file was removed";
    }
    else if( started && newest < cursor.segment )
    {
        replaced = "the files were restarted";
    }
    else if( started && reader.count > 0U && work->files[ 0 ].key == cursor.segment &&
             0U < cursor.anchor_length )
    {
        char path[ UPLOAD_PATH_MAX ];
        stream_file_path( 0U, path, sizeof( path ) );
        FILE *file = fopen( path, "rb" );
        if( NULL == file )
        {
            return ESP_FAIL;
        }
        uint32_t hash = 0U;
        result = file_anchor( file, cursor.anchor_length, 0U, &hash );
        (void)fclose( file );
        if( ESP_ERR_INVALID_SIZE == result || ( ESP_OK == result && hash != cursor.anchor_hash ) )
        {
            replaced = "the file under the cursor was replaced";
        }
        else if( ESP_OK != result )
        {
            return result;
        }
    }
    if( NULL != replaced )
    {
        result = stream_reset( replaced );
        if( ESP_OK == result )
        {
            result = stream_list( 0U, &any, &newest );
        }
        if( ESP_OK != result )
        {
            return result;
        }
    }
    if( reader.count > 0U && work->files[ 0 ].key == cursor.segment )
    {
        reader.offset = cursor.offset;
        reader.line = cursor.line;
    }
    reader.newest_limit = UINT64_MAX;
    if( reader.count > 0U )
    {
        char path[ UPLOAD_PATH_MAX ];
        struct stat info;
        stream_file_path( reader.count - 1U, path, sizeof( path ) );
        if( 0 == stat( path, &info ) && info.st_size >= 0 )
        {
            reader.newest_limit = (uint64_t)info.st_size;
        }
    }
    if( reader.count < UPLOAD_FILE_LIST_MAX )
    {
        return ESP_OK;
    }
    ESP_LOGW( TAG,
              "%s: more than %u files; later ones wait",
              source_names[ a_stream->source ],
              UPLOAD_FILE_LIST_MAX );
    return ESP_OK;
}

/** State of the file open during one batch. */
typedef struct
{
    FILE *file;
    uint64_t limit;  /**< Size when opened; bytes appended later wait for the next batch. */
    uint64_t base;   /**< File offset of file_buffer[ 0 ]. */
    size_t buffered; /**< Valid bytes in file_buffer. */
    size_t consumed; /**< Bytes of file_buffer already returned as lines. */
    bool discarding; /**< Inside an overlong line, dropping bytes up to its newline. */
} upload_open_file_t;

static void reader_close( upload_open_file_t *a_open )
{
    if( NULL != a_open->file )
    {
        (void)fclose( a_open->file );
    }
    memset( a_open, 0, sizeof( *a_open ) );
}

static void reader_next_file( void )
{
    ++reader.index;
    reader.offset = 0U;
    reader.line = 0U;
    reader.skip_below = 0U;
    reader.anchor_known = false;
}

/** @brief Open the current file at the reader's offset; ESP_ERR_NOT_FOUND once pruned. */
static esp_err_t reader_open( upload_open_file_t *a_open )
{
    char path[ UPLOAD_PATH_MAX ];
    stream_file_path( reader.index, path, sizeof( path ) );
    memset( a_open, 0, sizeof( *a_open ) );
    a_open->file = fopen( path, "rb" );
    if( NULL == a_open->file )
    {
        return ENOENT == errno ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    struct stat info;
    if( 0 != fstat( fileno( a_open->file ), &info ) || info.st_size < 0 )
    {
        return ESP_FAIL;
    }
    a_open->limit = (uint64_t)info.st_size;
    if( reader.index + 1U >= reader.count && a_open->limit > reader.newest_limit )
    {
        a_open->limit = reader.newest_limit;
    }
    if( reader.offset > a_open->limit )
    {
        /* Shorter than what was sent (a power loss cut its tail): read it again from the
           start, skipping the lines already sent. */
        reader.skip_below = reader.line;
        reader.offset = 0U;
        reader.line = 0U;
        reader.anchor_known = false;
    }
    if( !reader.anchor_known )
    {
        reader.anchor_length =
            a_open->limit < UPLOAD_ANCHOR_BYTES ? (uint32_t)a_open->limit : UPLOAD_ANCHOR_BYTES;
        const esp_err_t result =
            file_anchor( a_open->file, reader.anchor_length, reader.offset, &reader.anchor_hash );
        if( ESP_OK != result )
        {
            return ESP_FAIL;
        }
        reader.anchor_known = true;
    }
    else if( 0 != fseek( a_open->file, (long)reader.offset, SEEK_SET ) )
    {
        return ESP_FAIL;
    }
    a_open->base = reader.offset;
    return ESP_OK;
}

static esp_err_t reader_fill( upload_open_file_t *a_open )
{
    if( a_open->consumed > 0U )
    {
        memmove( work->file_buffer,
                 work->file_buffer + a_open->consumed,
                 a_open->buffered - a_open->consumed );
        a_open->base += a_open->consumed;
        a_open->buffered -= a_open->consumed;
        a_open->consumed = 0U;
    }
    const uint64_t unread = a_open->limit - ( a_open->base + a_open->buffered );
    size_t wanted = sizeof( work->file_buffer ) - a_open->buffered;
    if( (uint64_t)wanted > unread )
    {
        wanted = (size_t)unread;
    }
    const size_t length = fread( work->file_buffer + a_open->buffered, 1U, wanted, a_open->file );
    if( 0 != ferror( a_open->file ) )
    {
        return ESP_FAIL;
    }
    if( length < wanted )
    {
        a_open->limit = a_open->base + a_open->buffered + length; /* Shorter than when opened. */
    }
    a_open->buffered += length;
    return ESP_OK;
}

/**
 * @brief Next line of the stream.
 * @param a_line Receives the line start inside file_buffer (no terminator), or NULL for an
 *               overlong line that was dropped but still counts.
 * @return ESP_OK with a line, ESP_ERR_NOT_FOUND at the end of the stream, or an SD error.
 */
static esp_err_t reader_line( upload_open_file_t *a_open, const char **a_line, size_t *a_length )
{
    while( true )
    {
        if( NULL == a_open->file )
        {
            if( reader.index >= reader.count )
            {
                reader.finished = true;
                return ESP_ERR_NOT_FOUND;
            }
            const esp_err_t opened = reader_open( a_open );
            if( ESP_ERR_NOT_FOUND == opened )
            {
                reader_close( a_open );
                reader_next_file(); /* Retention removed it since the listing. */
                continue;
            }
            if( ESP_OK != opened )
            {
                reader_close( a_open );
                return opened;
            }
        }
        const char *start = work->file_buffer + a_open->consumed;
        const uint32_t start_offset = (uint32_t)( a_open->base + a_open->consumed );
        const size_t available = a_open->buffered - a_open->consumed;
        const char *newline = memchr( start, '\n', available );
        const bool exhausted = a_open->base + a_open->buffered >= a_open->limit;
        const bool newest = reader.index + 1U >= reader.count;
        size_t length = 0U;
        if( NULL != newline )
        {
            length = (size_t)( newline - start );
            a_open->consumed += length + 1U;
        }
        else if( !exhausted )
        {
            if( a_open->buffered == sizeof( work->file_buffer ) && 0U == a_open->consumed )
            {
                a_open->discarding = true; /* A full buffer without a newline. */
                a_open->consumed = a_open->buffered;
            }
            const esp_err_t filled = reader_fill( a_open );
            if( ESP_OK != filled )
            {
                reader_close( a_open );
                return filled;
            }
            continue;
        }
        else if( 0U == available || newest )
        {
            /* The newest file may still be appended: its unfinished last line waits. */
            reader_close( a_open );
            if( newest )
            {
                reader.finished = true;
                return ESP_ERR_NOT_FOUND;
            }
            reader_next_file();
            continue;
        }
        else
        {
            /* An older file ends without a newline (power was lost mid-write): that tail is
               final. It is returned and skipped unless it parses. */
            length = available;
            a_open->consumed += length;
        }
        reader.line_offset = start_offset;
        reader.offset = (uint32_t)( a_open->base + a_open->consumed );
        ++reader.line;
        if( a_open->discarding )
        {
            a_open->discarding = false;
            *a_line = NULL;
        }
        else
        {
            *a_line = start;
        }
        *a_length = length;
        return ESP_OK;
    }
}

/**
 * @brief Read up to one batch of lines into the body, leaving the reader just past them.
 * @param a_posted Receives the records added to the body.
 * @param a_lines Receives the lines consumed, records or skipped.
 * @param a_next Receives the cursor to save once the batch is acknowledged.
 */
static esp_err_t collect_batch( uint32_t *a_posted, uint32_t *a_lines, upload_cursor_t *a_next )
{
    *a_posted = 0U;
    *a_lines = 0U;
    *a_next = cursor;
    if( !batch_open() )
    {
        return ESP_ERR_NO_MEM;
    }
    upload_open_file_t open = { 0 };
    esp_err_t result = ESP_OK;
    while( !reader.finished && *a_lines < UPLOAD_BATCH_MAX &&
           UPLOAD_BODY_MAX - batch_length > UPLOAD_RECORD_ROOM )
    {
        if( worker_aborted() )
        {
            result = ESP_ERR_INVALID_STATE;
            break;
        }
        const char *line = NULL;
        size_t length = 0U;
        result = reader_line( &open, &line, &length );
        if( ESP_ERR_NOT_FOUND == result )
        {
            result = ESP_OK;
            break;
        }
        if( ESP_OK != result )
        {
            worker_fail( result, 0, "SD read failed" );
            break;
        }
        const uint32_t line_index = reader.line - 1U;
        const uint32_t key = work->files[ reader.index ].key;
        if( NULL != line && line_index >= reader.skip_below )
        {
            cJSON *record = NULL;
            const uint64_t seq =
                upload_record_seq( stream_epoch, reader.stream->tag, key, line_index );
            upload_record_result_t built =
                upload_record_build( reader.stream->kind, line, length, seq, &record );
            if( UPLOAD_RECORD_UNPARSED == built &&
                heap_caps_get_largest_free_block( MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT ) <
                    UPLOAD_LOW_MEMORY_BYTES )
            {
                built = UPLOAD_RECORD_NO_MEMORY;
            }
            if( UPLOAD_RECORD_NO_MEMORY == built )
            {
                worker_fail( ESP_ERR_NO_MEM, 0, "Out of memory" );
                result = ESP_ERR_NO_MEM;
                break;
            }
            if( UPLOAD_RECORD_BUILT == built && !batch_add( record, 0U == *a_posted ) )
            {
                if( 0U < *a_posted )
                {
                    /* The body is full after all: this line opens the next batch. */
                    reader.offset = reader.line_offset;
                    reader.line = line_index;
                    break;
                }
                ESP_LOGW( TAG,
                          "%s: line %" PRIu32 " of %s is too large; skipped",
                          source_names[ reader.stream->source ],
                          line_index,
                          work->files[ reader.index ].name );
            }
            else if( UPLOAD_RECORD_BUILT == built )
            {
                ++*a_posted;
            }
        }
        ++*a_lines;
        a_next->segment = key;
        a_next->line = reader.line;
        a_next->offset = reader.offset;
        a_next->anchor_length = reader.anchor_length;
        a_next->anchor_hash = reader.anchor_hash;
    }
    reader_close( &open );
    if( ESP_OK == result && !batch_append( "]}" ) )
    {
        result = ESP_ERR_NO_MEM;
    }
    return result;
}

/** @brief Send every unsent line of one stream, saving its cursor after each acknowledgment. */
static esp_err_t stream_run( const upload_stream_t *a_stream )
{
    const char *label = source_names[ a_stream->source ];
    stream_sent = 0U;
    worker_state( UPLOAD_STATE_SENDING, label );
    worker_message( "Sending %s", label );

    esp_err_t result = reader_begin( a_stream );
    if( ESP_OK != result )
    {
        worker_fail( result, 0, "SD read failed" );
        return result;
    }
    while( !worker_aborted() )
    {
        uint32_t posted = 0U;
        uint32_t lines = 0U;
        upload_cursor_t next;
        result = collect_batch( &posted, &lines, &next );
        if( ESP_OK != result )
        {
            if( ESP_ERR_NO_MEM == result )
            {
                worker_fail( result, 0, "Out of memory" );
            }
            break;
        }
        if( 0U == lines )
        {
            break; /* The end of the stream. */
        }
        uint32_t accepted = 0U;
        if( 0U < posted )
        {
            result = post_batch( label, &accepted );
            if( ESP_OK != result )
            {
                break;
            }
        }
        /* The cursor may pass malformed lines, but never a line that failed for memory. */
        result = cursor_save( &next );
        if( ESP_OK != result )
        {
            worker_fail( result, 0, "SD write failed" );
            break;
        }
        stream_sent += posted;
        outcome.sent += posted;
        outcome.accepted += accepted;
        worker_counts();
        worker_message( "Sending %s %" PRIu32, label, stream_sent );
        vTaskDelay( 1U ); /* Let lower-priority work run between batches. */
    }
    if( worker_aborted() )
    {
        return ESP_ERR_INVALID_STATE;
    }
    if( ESP_OK == result )
    {
        ESP_LOGI( TAG, "%s: %" PRIu32 " records sent", label, stream_sent );
    }
    return result;
}

/* --- Captures --------------------------------------------------------------------------------- */

static int capture_body_read( void *a_context, char *a_buffer, size_t a_capacity )
{
    upload_capture_stream_t *stream = a_context;
    const size_t length = fread( a_buffer, 1U, a_capacity, stream->file );
    if( 0U == length )
    {
        /* A file shorter than its listed size is never sent short. */
        stream->error = 0 != ferror( stream->file ) ? ESP_FAIL : ESP_ERR_INVALID_SIZE;
        return -1;
    }
    if( PSA_SUCCESS != psa_hash_update( &stream->hash, (const uint8_t *)a_buffer, length ) )
    {
        stream->error = ESP_FAIL;
        return -1;
    }
    stream->sent += length;
    const uint8_t percent =
        stream->size > 0U ? (uint8_t)( ( stream->sent * 100U ) / stream->size ) : 100U;
    if( percent != stream->percent )
    {
        stream->percent = percent;
        portENTER_CRITICAL( &state_lock );
        const uint32_t index = status.files_sent + 1U;
        const uint32_t total = status.files_sent + status.files_pending;
        if( !cancel_requested )
        {
            status.file_percent = percent;
        }
        portEXIT_CRITICAL( &state_lock );
        worker_message( "Capture %" PRIu32 "/%" PRIu32 " %u%%", index, total, (unsigned)percent );
    }
    return (int)length;
}

/** @brief The server answers with the SHA-256 of what it archived; only a match is delivery. */
static bool capture_archived( const uint8_t a_digest[ UPLOAD_SHA256_BYTES ] )
{
    if( 0U == response_length || response_truncated )
    {
        return false;
    }
    char expected[ UPLOAD_SHA256_BYTES * 2U + 1U ];
    hex_encode( a_digest, UPLOAD_SHA256_BYTES, expected );
    cJSON *root = cJSON_ParseWithLength( work->response, response_length );
    const char *archived =
        cJSON_GetStringValue( cJSON_GetObjectItemCaseSensitive( root, "archived_as" ) );
    const bool matches = NULL != archived && 0 == strcasecmp( archived, expected );
    cJSON_Delete( root );
    return matches;
}

/**
 * @brief Stream one closed capture to v1/import-pcap and check the archive digest.
 * @return ESP_OK when delivered, ESP_ERR_INVALID_SIZE when the file changed since it was
 *         listed (left for the next run), otherwise a failure recorded in outcome.
 */
static esp_err_t capture_send( const upload_file_entry_t *a_capture )
{
    char path[ UPLOAD_PATH_MAX ];
    (void)snprintf( path, sizeof( path ), CAPTURE_DIRECTORY "/%s", a_capture->name );
    upload_capture_stream_t stream = { .size = a_capture->size, .error = ESP_OK };
    stream.hash = psa_hash_operation_init();
    stream.file = fopen( path, "rb" );
    if( NULL == stream.file )
    {
        if( ENOENT == errno )
        {
            return ESP_ERR_INVALID_SIZE; /* Removed since it was listed. */
        }
        worker_fail( ESP_FAIL, 0, "SD read failed" );
        return ESP_FAIL;
    }
    struct stat info;
    if( 0 != fstat( fileno( stream.file ), &info ) || (uint64_t)info.st_size != a_capture->size )
    {
        (void)fclose( stream.file );
        return ESP_ERR_INVALID_SIZE;
    }
    if( PSA_SUCCESS != psa_hash_setup( &stream.hash, PSA_ALG_SHA_256 ) )
    {
        (void)fclose( stream.file );
        worker_fail( ESP_FAIL, 0, "Hash unavailable" );
        return ESP_FAIL;
    }

    char url[ UPLOAD_URL_MAX ];
    build_url( task_args.endpoint, "v1/import-pcap", url, sizeof( url ) );
    const upload_request_t request = {
        .content_type = "application/octet-stream",
        .filename = a_capture->name,
        .body_length = (size_t)a_capture->size,
        .body_read = capture_body_read,
        .body_context = &stream,
        .idle_timeout_ms = UPLOAD_CAPTURE_IDLE_TIMEOUT_MS,
    };
    const int64_t started_us = now_us();
    int http_status = 0;
    const esp_err_t result = perform_request( url, task_args.token_hex, &request, &http_status );
    (void)fclose( stream.file );
    const int64_t elapsed_ms = ( now_us() - started_us ) / 1000LL;
    ESP_LOGI( TAG,
              "capture %s: %" PRIu64 " of %" PRIu64 " bytes in %lld ms, HTTP %d",
              a_capture->name,
              stream.sent,
              a_capture->size,
              (long long)elapsed_ms,
              http_status );

    uint8_t digest[ UPLOAD_SHA256_BYTES ];
    size_t digest_length = 0U;
    const psa_status_t finished =
        psa_hash_finish( &stream.hash, digest, sizeof( digest ), &digest_length );
    if( PSA_SUCCESS != finished )
    {
        (void)psa_hash_abort( &stream.hash );
    }
    if( worker_aborted() )
    {
        return ESP_ERR_INVALID_STATE;
    }
    if( ESP_ERR_INVALID_SIZE == stream.error )
    {
        return ESP_ERR_INVALID_SIZE; /* Shrank while it was read. */
    }
    if( ESP_OK != stream.error )
    {
        worker_fail( stream.error, 0, "SD read failed" );
        return stream.error;
    }
    /* 422: archived, but the server's extractor could not parse it; the archive is the
       durable copy, so it is delivered once the digest matches. */
    if( ESP_OK != result || ( 200 != http_status && 422 != http_status ) )
    {
        worker_fail_request( result, http_status );
        return ESP_OK != result ? result : ESP_FAIL;
    }
    if( PSA_SUCCESS != finished || sizeof( digest ) != digest_length ||
        stream.sent != a_capture->size || !capture_archived( digest ) )
    {
        worker_fail( ESP_ERR_INVALID_RESPONSE, 0, "Capture digest mismatch" );
        return ESP_ERR_INVALID_RESPONSE;
    }
    return ESP_OK;
}

/** @brief Ask the main task to close the open segment, so it is sent in this run. */
static void request_capture_rotation( void )
{
    portENTER_CRITICAL( &state_lock );
    rotate_requested = true;
    rotate_done = false;
    portEXIT_CRITICAL( &state_lock );
    for( uint32_t waited = 0U; waited < UPLOAD_ROTATE_WAIT_MS && !worker_aborted(); waited += 20U )
    {
        portENTER_CRITICAL( &state_lock );
        const bool done = rotate_done;
        portEXIT_CRITICAL( &state_lock );
        if( done )
        {
            return;
        }
        vTaskDelay( pdMS_TO_TICKS( 20U ) );
    }
}

/** @brief List closed segments, oldest first; the open one and impossible sizes are left out. */
static esp_err_t captures_list( size_t *a_count, bool *a_complete )
{
    *a_count = 0U;
    *a_complete = true;
    DIR *directory = opendir( CAPTURE_DIRECTORY );
    if( NULL == directory )
    {
        return ENOENT == errno ? ESP_OK : ESP_FAIL;
    }
    char path[ UPLOAD_PATH_MAX ];
    for( struct dirent *entry = readdir( directory ); NULL != entry; entry = readdir( directory ) )
    {
        uint32_t number = 0U;
        if( !upload_record_capture_number( entry->d_name, &number ) ||
            capture_service_is_open_segment( entry->d_name ) )
        {
            continue;
        }
        struct stat info;
        (void)snprintf( path, sizeof( path ), CAPTURE_DIRECTORY "/%.64s", entry->d_name );
        if( 0 != stat( path, &info ) || info.st_size <= 0 ||
            (uint64_t)info.st_size > UPLOAD_CAPTURE_SIZE_MAX )
        {
            continue;
        }
        if( *a_count >= UPLOAD_FILE_LIST_MAX )
        {
            *a_complete = false; /* This one or a listed one is left for a later run. */
        }
        upload_file_entry_t *listed = file_list_insert( a_count, number, entry->d_name );
        if( NULL != listed )
        {
            listed->size = (uint64_t)info.st_size;
            listed->mtime = (uint32_t)info.st_mtime;
        }
    }
    (void)closedir( directory );
    qsort( work->files, *a_count, sizeof( work->files[ 0 ] ), file_entry_compare );
    return ESP_OK;
}

static bool receipt_matches( const upload_receipt_t *a_receipt,
                             const upload_file_entry_t *a_capture )
{
    return a_receipt->number == a_capture->key && a_receipt->size == a_capture->size &&
           a_receipt->mtime == a_capture->mtime;
}

/**
 * @brief Keep only receipts whose capture is still on the card (when the listing is complete),
 *        add a_delivered when given, and save the receipts.
 */
static esp_err_t receipts_save( const char *a_stem,
                                upload_slots_t *a_slots,
                                size_t a_count,
                                bool a_complete,
                                const upload_file_entry_t *a_delivered )
{
    upload_receipts_t *receipts = &work->receipts;
    uint32_t kept = 0U;
    for( uint32_t index = 0U; index < receipts->count; ++index )
    {
        bool live = !a_complete;
        for( size_t file = 0U; !live && file < a_count; ++file )
        {
            live = work->files[ file ].key == receipts->entries[ index ].number;
        }
        if( NULL != a_delivered && receipts->entries[ index ].number == a_delivered->key )
        {
            live = false; /* Replaced below. */
        }
        if( live )
        {
            receipts->entries[ kept++ ] = receipts->entries[ index ];
        }
    }
    receipts->count = kept;
    if( NULL != a_delivered )
    {
        if( receipts->count >= UPLOAD_RECEIPT_MAX )
        {
            /* Drop the oldest receipt; at worst that capture is sent again. */
            memmove( &receipts->entries[ 0 ],
                     &receipts->entries[ 1 ],
                     ( UPLOAD_RECEIPT_MAX - 1U ) * sizeof( receipts->entries[ 0 ] ) );
            receipts->count = UPLOAD_RECEIPT_MAX - 1U;
        }
        receipts->entries[ receipts->count++ ] = ( upload_receipt_t ){
            .number = a_delivered->key, .mtime = a_delivered->mtime, .size = a_delivered->size };
    }
    return slots_save( a_stem, receipts, sizeof( *receipts ), a_slots );
}

/**
 * @brief Send every closed capture without a matching receipt, oldest first, each on a fresh
 *        connection; the first failure ends the attempt so a retry resumes with it.
 */
static esp_err_t captures_run( void )
{
    const char *label = source_names[ UPLOAD_SOURCE_CAPTURES ];
    worker_state( UPLOAD_STATE_SENDING, label );
    worker_message( "Checking captures" );
    request_capture_rotation();
    if( worker_aborted() )
    {
        return ESP_ERR_INVALID_STATE;
    }

    size_t count = 0U;
    bool complete = true;
    esp_err_t result = captures_list( &count, &complete );
    if( ESP_OK != result )
    {
        worker_fail( result, 0, "SD read failed" );
        return result;
    }

    char stem[ 32 ];
    (void)snprintf( stem, sizeof( stem ), "ds-%016" PRIx64 "-cap", task_args.dataset_key );
    upload_slots_t slots;
    upload_receipts_t *receipts = &work->receipts;
    slots_load( stem, receipts, sizeof( *receipts ), &slots );
    if( !slots.loaded || UPLOAD_RECEIPTS_MAGIC != receipts->magic ||
        task_args.dataset_key != receipts->dataset_key || receipts->count > UPLOAD_RECEIPT_MAX )
    {
        memset( receipts, 0, sizeof( *receipts ) );
        receipts->magic = UPLOAD_RECEIPTS_MAGIC;
        receipts->dataset_key = task_args.dataset_key;
    }

    uint32_t pending = 0U;
    for( size_t index = 0U; index < count; ++index )
    {
        bool delivered = false;
        for( uint32_t receipt = 0U; !delivered && receipt < receipts->count; ++receipt )
        {
            delivered = receipt_matches( &receipts->entries[ receipt ], &work->files[ index ] );
        }
        if( delivered )
        {
            work->files[ index ].name[ 0 ] = '\0';
        }
        else
        {
            ++pending;
        }
    }
    const uint32_t matched = (uint32_t)count - pending;
    if( complete && slots.loaded && receipts->count > matched )
    {
        /* Forget receipts of captures retention removed. Best effort. */
        (void)receipts_save( stem, &slots, count, complete, NULL );
    }

    uint32_t sent = 0U;
    worker_files( 0U, pending, 0U );
    for( size_t index = 0U; index < count && !worker_aborted(); ++index )
    {
        const upload_file_entry_t *capture = &work->files[ index ];
        if( '\0' == capture->name[ 0 ] )
        {
            continue;
        }
        worker_message( "Capture %" PRIu32 "/%" PRIu32 " 0%%", sent + 1U, sent + pending );
        result = capture_send( capture );
        if( ESP_ERR_INVALID_SIZE == result )
        {
            ESP_LOGI( TAG, "capture %s changed since it was listed; next run", capture->name );
            result = ESP_OK;
            --pending;
            worker_files( sent, pending, 0U );
            continue;
        }
        if( ESP_OK != result )
        {
            break;
        }
        result = receipts_save( stem, &slots, count, complete, capture );
        if( ESP_OK != result )
        {
            worker_fail( result, 0, "SD write failed" );
            break;
        }
        ++sent;
        --pending;
        outcome.files_sent = sent;
        worker_files( sent, pending, 0U );
        vTaskDelay( 1U );
    }
    if( worker_aborted() )
    {
        return ESP_ERR_INVALID_STATE;
    }
    return result;
}

/* --- Gateway probe reports ---------------------------------------------------------------------

   Each report is one small file, sent whole as a hotspot_gateway_probe record. Reports never
   change once written, so a receipt file per dataset lists the name hashes the server has
   acknowledged; with a complete listing it keeps only reports still on the card. */

static int probe_entry_compare( const void *a_left, const void *a_right )
{
    return strcmp( ( (const upload_probe_entry_t *)a_left )->name,
                   ( (const upload_probe_entry_t *)a_right )->name );
}

/** @brief List reports, oldest name first; a_complete is false when some were left out. */
static esp_err_t probes_list( upload_probe_work_t *a_probe, size_t *a_count, bool *a_complete )
{
    *a_count = 0U;
    *a_complete = true;
    DIR *directory = opendir( GATEWAY_PROBE_DIRECTORY );
    if( NULL == directory )
    {
        return ENOENT == errno ? ESP_OK : ESP_FAIL; /* No probe ran on this card. */
    }
    char path[ UPLOAD_PATH_MAX ];
    for( struct dirent *entry = readdir( directory ); NULL != entry; entry = readdir( directory ) )
    {
        if( !upload_record_probe_name( entry->d_name ) )
        {
            continue;
        }
        struct stat info;
        (void)snprintf( path, sizeof( path ), GATEWAY_PROBE_DIRECTORY "/%.63s", entry->d_name );
        if( 0 != stat( path, &info ) || info.st_size <= 0 ||
            (uint64_t)info.st_size > UPLOAD_PROBE_TEXT_MAX )
        {
            continue;
        }
        if( *a_count >= UPLOAD_PROBE_MAX )
        {
            *a_complete = false; /* Later reports wait for a run after these are pruned. */
            break;
        }
        upload_probe_entry_t *listed = &a_probe->entries[ ( *a_count )++ ];
        copy_text( listed->name, sizeof( listed->name ), entry->d_name );
        listed->hash = upload_record_name_hash( listed->name );
        listed->sent = false;
    }
    (void)closedir( directory );
    qsort( a_probe->entries, *a_count, sizeof( a_probe->entries[ 0 ] ), probe_entry_compare );
    return ESP_OK;
}

static bool probe_receipted( const upload_probe_receipts_t *a_receipts, uint64_t a_hash )
{
    for( uint32_t index = 0U; index < a_receipts->count; ++index )
    {
        if( a_receipts->hashes[ index ] == a_hash )
        {
            return true;
        }
    }
    return false;
}

/**
 * @brief Save the receipts of every sent report. A complete listing keeps only reports still on
 *        the card; otherwise new receipts join the old ones, the oldest dropped when full.
 */
static esp_err_t probe_receipts_save( const char *a_stem,
                                      upload_slots_t *a_slots,
                                      upload_probe_work_t *a_probe,
                                      size_t a_count,
                                      bool a_complete )
{
    upload_probe_receipts_t *receipts = &a_probe->receipts;
    if( a_complete )
    {
        receipts->count = 0U;
    }
    for( size_t index = 0U; index < a_count; ++index )
    {
        const upload_probe_entry_t *entry = &a_probe->entries[ index ];
        if( !entry->sent || ( !a_complete && probe_receipted( receipts, entry->hash ) ) )
        {
            continue;
        }
        if( receipts->count >= UPLOAD_PROBE_MAX )
        {
            memmove( &receipts->hashes[ 0 ],
                     &receipts->hashes[ 1 ],
                     ( UPLOAD_PROBE_MAX - 1U ) * sizeof( receipts->hashes[ 0 ] ) );
            receipts->count = UPLOAD_PROBE_MAX - 1U;
        }
        receipts->hashes[ receipts->count++ ] = entry->hash;
    }
    return slots_save( a_stem, receipts, sizeof( *receipts ), a_slots );
}

/** @brief Read one report, NUL-terminated; a NUL inside it only ends the text early. */
static esp_err_t probe_read( const char *a_name, char *a_text )
{
    char path[ UPLOAD_PATH_MAX ];
    (void)snprintf( path, sizeof( path ), GATEWAY_PROBE_DIRECTORY "/%s", a_name );
    FILE *file = fopen( path, "rb" );
    if( NULL == file )
    {
        return ENOENT == errno ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    const size_t length = fread( a_text, 1U, UPLOAD_PROBE_TEXT_MAX, file );
    const bool failed = 0 != ferror( file );
    (void)fclose( file );
    a_text[ failed ? 0U : length ] = '\0';
    return failed ? ESP_FAIL : ESP_OK;
}

/** @brief Send every report without a receipt, saving the receipts after each acknowledgment. */
static esp_err_t probes_run( void )
{
    const char *label = source_names[ UPLOAD_SOURCE_PROBES ];
    stream_sent = 0U;
    worker_state( UPLOAD_STATE_SENDING, label );
    worker_message( "Sending %s", label );
    upload_probe_work_t *probe =
        heap_caps_calloc( 1U, sizeof( *probe ), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
    if( NULL == probe )
    {
        worker_fail( ESP_ERR_NO_MEM, 0, "Out of memory" );
        return ESP_ERR_NO_MEM;
    }

    /* Report names stamped with uptime ("gw-u...") can recur on a new card: a card-local
       identity gives every card its own seq epoch. */
    size_t count = 0U;
    bool complete = true;
    esp_err_t result = identity_load( UPLOAD_RECORD_TAG_PROBES, false, &stream_identity );
    if( ESP_OK == result )
    {
        result = probes_list( probe, &count, &complete );
    }
    if( ESP_OK != result )
    {
        worker_fail( result, 0, "SD read failed" );
        heap_caps_free( probe );
        return result;
    }
    stream_epoch = identity_epoch( &stream_identity );

    char stem[ 40 ];
    (void)snprintf( stem, sizeof( stem ), "ds-%016" PRIx64 "-probes", task_args.dataset_key );
    upload_slots_t slots;
    upload_probe_receipts_t *receipts = &probe->receipts;
    slots_load( stem, receipts, sizeof( *receipts ), &slots );
    if( !slots.loaded || UPLOAD_PROBE_RECEIPTS_MAGIC != receipts->magic ||
        task_args.dataset_key != receipts->dataset_key || receipts->count > UPLOAD_PROBE_MAX )
    {
        memset( receipts, 0, sizeof( *receipts ) );
        receipts->magic = UPLOAD_PROBE_RECEIPTS_MAGIC;
        receipts->dataset_key = task_args.dataset_key;
    }
    size_t pending = 0U;
    for( size_t index = 0U; index < count; ++index )
    {
        probe->entries[ index ].sent = probe_receipted( receipts, probe->entries[ index ].hash );
        if( !probe->entries[ index ].sent )
        {
            ++pending;
        }
    }
    if( complete && slots.loaded && receipts->count > count - pending )
    {
        /* Forget receipts of reports no longer on the card. Best effort. */
        (void)probe_receipts_save( stem, &slots, probe, count, complete );
    }

    size_t next = 0U;
    while( ESP_OK == result && 0U < pending && !worker_aborted() )
    {
        if( !batch_open() )
        {
            result = ESP_ERR_NO_MEM;
            worker_fail( result, 0, "Out of memory" );
            break;
        }
        size_t batch[ UPLOAD_PROBE_BATCH ];
        size_t batch_count = 0U;
        for( ; next < count && batch_count < UPLOAD_PROBE_BATCH &&
               UPLOAD_BODY_MAX - batch_length > UPLOAD_RECORD_ROOM;
             ++next )
        {
            const upload_probe_entry_t *entry = &probe->entries[ next ];
            if( entry->sent )
            {
                continue;
            }
            if( ESP_OK != probe_read( entry->name, probe->text ) )
            {
                --pending; /* Removed since the listing; it never gets a receipt. */
                continue;
            }
            cJSON *record = NULL;
            const uint64_t seq = upload_record_probe_seq( stream_epoch, entry->hash );
            if( UPLOAD_RECORD_BUILT !=
                upload_record_build_probe( entry->name, probe->text, seq, &record ) )
            {
                result = ESP_ERR_NO_MEM;
                worker_fail( result, 0, "Out of memory" );
                break;
            }
            if( !batch_add( record, 0U == batch_count ) )
            {
                --pending; /* Waits for the next run. */
                ESP_LOGW( TAG, "%s: %s does not fit a batch; skipped", label, entry->name );
                continue;
            }
            batch[ batch_count++ ] = next;
        }
        if( ESP_OK != result || 0U == batch_count )
        {
            break;
        }
        if( !batch_append( "]}" ) )
        {
            result = ESP_ERR_NO_MEM;
            worker_fail( result, 0, "Out of memory" );
            break;
        }
        uint32_t accepted = 0U;
        result = post_batch( label, &accepted );
        if( ESP_OK != result )
        {
            break;
        }
        for( size_t index = 0U; index < batch_count; ++index )
        {
            probe->entries[ batch[ index ] ].sent = true;
        }
        pending -= batch_count;
        result = probe_receipts_save( stem, &slots, probe, count, complete );
        if( ESP_OK != result )
        {
            worker_fail( result, 0, "SD write failed" );
            break;
        }
        stream_sent += (uint32_t)batch_count;
        outcome.sent += (uint32_t)batch_count;
        outcome.accepted += accepted;
        worker_counts();
        worker_message( "Sending %s %" PRIu32, label, stream_sent );
        vTaskDelay( 1U );
    }
    heap_caps_free( probe );
    if( worker_aborted() )
    {
        return ESP_ERR_INVALID_STATE;
    }
    if( ESP_OK == result )
    {
        ESP_LOGI( TAG, "%s: %" PRIu32 " reports sent", label, stream_sent );
    }
    return result;
}

/* --- Worker ----------------------------------------------------------------------------------- */

static esp_err_t worker_buffers_acquire( void )
{
    work = heap_caps_calloc( 1U, sizeof( *work ), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
    batch_body = heap_caps_malloc( UPLOAD_BODY_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
    batch_length = 0U;
    return NULL != work && NULL != batch_body ? ESP_OK : ESP_ERR_NO_MEM;
}

static void worker_buffers_release( void )
{
    /* The kept client dispatches a disconnect event that may look at work; close it first. */
    close_session();
    heap_caps_free( batch_body );
    heap_caps_free( work );
    batch_body = NULL;
    work = NULL;
    batch_length = 0U;
    response_length = 0U;
}

static bool run_includes( upload_source_t a_source )
{
    return 0U != ( task_args.sources & ( 1U << a_source ) );
}

static void worker_run( void )
{
    ESP_LOGI( TAG,
              "attempt start: internal=%u largest=%u psram=%u",
              (unsigned)heap_caps_get_free_size( MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT ),
              (unsigned)heap_caps_get_largest_free_block( MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT ),
              (unsigned)heap_caps_get_free_size( MALLOC_CAP_SPIRAM ) );
    if( ESP_OK != worker_buffers_acquire() )
    {
        worker_fail( ESP_ERR_NO_MEM, 0, "Out of memory" );
        return;
    }

    worker_state( UPLOAD_STATE_ENROLLING, "" );
    worker_message( "Enrolling" );
    if( !enroll() )
    {
        return;
    }
    worker_state( UPLOAD_STATE_SENDING, "" );
    worker_message( "Approved; preparing" );
    task_args.dataset_key = dataset_key();
    esp_err_t result = datasets_begin();
    if( ESP_OK != result )
    {
        worker_fail( result, 0, "SD write failed" );
        return;
    }

    /* Small, valuable sources first; the logs, the bulk, go last so a problem with them never
       holds back anything else. */
    static const upload_stream_t *const early_streams[] = {
        &history_stream, &sightings_stream, &track_stream, &lora_stream };
    for( size_t index = 0U;
         ESP_OK == result && index < sizeof( early_streams ) / sizeof( early_streams[ 0 ] );
         ++index )
    {
        if( run_includes( early_streams[ index ]->source ) )
        {
            result = stream_run( early_streams[ index ] );
        }
    }
    if( ESP_OK == result && run_includes( UPLOAD_SOURCE_PROBES ) )
    {
        result = probes_run();
    }
    if( ESP_OK == result && run_includes( UPLOAD_SOURCE_CAPTURES ) )
    {
        result = captures_run();
    }
    if( ESP_OK == result && run_includes( UPLOAD_SOURCE_LOGS ) )
    {
        result = stream_run( &logs_stream );
    }
    if( ESP_OK == result && !worker_aborted() )
    {
        outcome.outcome = UPLOAD_OUTCOME_DONE;
    }
    else if( ESP_OK != result )
    {
        worker_fail( result, 0, "Upload failed" ); /* Only when nothing more specific was set. */
    }
}

static void upload_worker( void *a_context )
{
    (void)a_context;
    memset( &outcome, 0, sizeof( outcome ) );
    worker_run();
    worker_buffers_release();
    if( UPLOAD_OUTCOME_NONE == outcome.outcome )
    {
        outcome.outcome = UPLOAD_OUTCOME_CANCELLED; /* Stopped, or the network was lost. */
    }
    portENTER_CRITICAL( &state_lock );
    if( cancel_requested )
    {
        outcome.outcome = UPLOAD_OUTCOME_CANCELLED;
    }
    finished_result = outcome;
    worker_finished = true;
    worker_running = false;
    portEXIT_CRITICAL( &state_lock );
    vTaskDelete( NULL );
}

/* --- Run state machine (main task) ------------------------------------------------------------ */

static void set_run_phase( upload_run_phase_t a_phase )
{
    run.phase = a_phase;
    run.phase_started_us = now_us();
    portENTER_CRITICAL( &state_lock );
    run_active = UPLOAD_RUN_IDLE != a_phase;
    portEXIT_CRITICAL( &state_lock );
}

static void release_network( void )
{
    connectivity_service_release( CONNECTIVITY_CLIENT_UPLOAD );
    if( run.clock_sync_started )
    {
        /* Only a sync this run started; a valid clock no longer needs it either. */
        time_service_network_sync_cancel();
        run.clock_sync_started = false;
    }
}

static uint32_t retry_delay_s( uint8_t a_failed_attempt )
{
    switch( a_failed_attempt )
    {
        case 1U:
            return 15U;
        case 2U:
            return 30U;
        case 3U:
            return 60U;
        default:
            return 120U;
    }
}

static void show_retry( int32_t a_seconds )
{
    run.retry_shown_s = a_seconds;
    portENTER_CRITICAL( &state_lock );
    status.retry_in_s = a_seconds;
    portEXIT_CRITICAL( &state_lock );
    main_message( "%s; retry %u/%u in %lds",
                  run.reason,
                  (unsigned)( run.attempt + 1U ),
                  UPLOAD_ATTEMPTS_MAX,
                  (long)a_seconds );
}

/**
 * @brief End the current attempt: retry later, or end the run.
 * @param a_final True for failures no retry can fix.
 */
static void
attempt_failed( const char *a_reason, esp_err_t a_error, int a_http_status, bool a_final )
{
    release_network();
    copy_text( run.reason, sizeof( run.reason ), a_reason );
    ESP_LOGW(
        TAG, "attempt %u/%u failed: %s", (unsigned)run.attempt, UPLOAD_ATTEMPTS_MAX, a_reason );
    portENTER_CRITICAL( &state_lock );
    status.error = ESP_OK != a_error ? a_error : ESP_FAIL;
    status.http_status = a_http_status;
    status.phase = "";
    status.file_percent = 0U;
    portEXIT_CRITICAL( &state_lock );
    if( a_final || run.attempt >= UPLOAD_ATTEMPTS_MAX )
    {
        main_state( UPLOAD_STATE_FAILED );
        if( a_final )
        {
            main_message( "%s", a_reason );
        }
        else
        {
            main_message( "Gave up: %s", a_reason );
        }
        set_run_phase( UPLOAD_RUN_IDLE );
        return;
    }
    const uint32_t delay_s = retry_delay_s( run.attempt );
    run.retry_at_us = now_us() + (int64_t)delay_s * 1000000LL;
    main_state( UPLOAD_STATE_RETRY_WAIT );
    set_run_phase( UPLOAD_RUN_RETRY_WAIT );
    show_retry( (int32_t)delay_s );
}

static void begin_attempt( void )
{
    ++run.attempt;
    run.unavailable_since_us = 0;
    run.network_lost_since_us = 0;
    run.ssid_shown[ 0 ] = '\0';
    portENTER_CRITICAL( &state_lock );
    status.state = UPLOAD_STATE_CONNECTING;
    status.attempt = run.attempt;
    status.retry_in_s = 0;
    status.phase = "";
    status.file_percent = 0U;
    portEXIT_CRITICAL( &state_lock );
    set_run_phase( UPLOAD_RUN_CONNECTING );
    main_message( run.automatic ? "Joining Home" : "Joining a network" );
    const esp_err_t result =
        run.targeted ? connectivity_service_request_target( CONNECTIVITY_CLIENT_UPLOAD, run.target )
                     : connectivity_service_request( CONNECTIVITY_CLIENT_UPLOAD );
    if( ESP_OK != result )
    {
        attempt_failed( "Network request refused", result, 0, false );
    }
}

static void
finish_run( upload_state_t a_state, upload_enrollment_t a_enrollment, const char *a_message )
{
    release_network();
    persist_last( a_enrollment );
    portENTER_CRITICAL( &state_lock );
    status.state = a_state;
    status.retry_in_s = 0;
    status.phase = "";
    status.file_percent = 0U;
    status.last_success_utc = last_record.last_success_utc;
    status.last_sent = last_record.last_sent;
    status.last_accepted = last_record.last_accepted;
    set_message_locked( a_message );
    portEXIT_CRITICAL( &state_lock );
    set_run_phase( UPLOAD_RUN_IDLE );
}

static void launch_worker( void )
{
    if( !storage_is_available() )
    {
        attempt_failed( "No SD card", ESP_ERR_INVALID_STATE, 0, false );
        return;
    }
    memset( &task_args, 0, sizeof( task_args ) );
    portENTER_CRITICAL( &state_lock );
    copy_text( task_args.endpoint, sizeof( task_args.endpoint ), endpoint );
    portEXIT_CRITICAL( &state_lock );
    copy_text( task_args.token_hex, sizeof( task_args.token_hex ), token_hex );
    copy_text( task_args.device_id, sizeof( task_args.device_id ), device_id );
    task_args.sources = run.sources;

    portENTER_CRITICAL( &state_lock );
    const bool busy = worker_running;
    if( !busy )
    {
        worker_running = true;
        worker_finished = false;
        cancel_requested = false;
        network_abort = false;
        rotate_requested = false;
        rotate_done = false;
        status.state = UPLOAD_STATE_ENROLLING;
        set_message_locked( "Enrolling" );
    }
    portEXIT_CRITICAL( &state_lock );
    if( busy )
    {
        attempt_failed( "Previous attempt still stopping", ESP_ERR_INVALID_STATE, 0, false );
        return;
    }
    if( pdPASS !=
        xTaskCreate(
            upload_worker, "upload", UPLOAD_TASK_STACK, NULL, UPLOAD_TASK_PRIORITY, NULL ) )
    {
        portENTER_CRITICAL( &state_lock );
        worker_running = false;
        portEXIT_CRITICAL( &state_lock );
        attempt_failed( "Out of memory", ESP_ERR_NO_MEM, 0, false );
        return;
    }
    set_run_phase( UPLOAD_RUN_WORKING );
}

static void enter_clock( void )
{
    if( time_service_valid() )
    {
        launch_worker();
        return;
    }
    if( !time_service_network_syncing() )
    {
        const esp_err_t result = time_service_network_sync_start();
        if( ESP_OK != result )
        {
            attempt_failed( "No network time", result, 0, false );
            return;
        }
        run.clock_sync_started = true;
    }
    set_run_phase( UPLOAD_RUN_CLOCK );
    main_message( "Setting the clock" );
}

static void show_joining( void )
{
    hotspotter_wifi_status_t wifi;
    wifi_service_status( &wifi );
    if( '\0' != wifi.ssid[ 0 ] &&
        0 != strncmp( wifi.ssid, run.ssid_shown, sizeof( run.ssid_shown ) ) )
    {
        copy_text( run.ssid_shown, sizeof( run.ssid_shown ), wifi.ssid );
        main_message( "Joining %s", wifi.ssid );
    }
}

static void poll_connecting( int64_t a_now_us )
{
    if( connectivity_service_ready_for( CONNECTIVITY_CLIENT_UPLOAD ) )
    {
        show_joining();
        if( run.automatic )
        {
            home_status_t home;
            home_service_status( &home );
            /* No Home present at all also means this is not the Home the run was started for. */
            const bool present = home.present && home.index >= 0;
            if( !present || !home_service_verify_joined( home.index ) )
            {
                attempt_failed( "Not this Home", ESP_ERR_INVALID_STATE, 0, true );
                return;
            }
        }
        ESP_LOGI( TAG, "connected to %s", run.ssid_shown );
        enter_clock();
        return;
    }

    connectivity_status_t connectivity;
    connectivity_service_status( &connectivity );
    const bool ours = CONNECTIVITY_CLIENT_UPLOAD == connectivity.client;
    if( ours && CONNECTIVITY_FAILED == connectivity.state )
    {
        char reason[ UPLOAD_REASON_MAX ];
        if( '\0' != run.ssid_shown[ 0 ] )
        {
            (void)snprintf( reason, sizeof( reason ), "Could not join %.24s", run.ssid_shown );
        }
        else
        {
            copy_text( reason, sizeof( reason ), "Could not join the network" );
        }
        attempt_failed( reason, connectivity.error, 0, false );
        return;
    }
    if( ours && CONNECTIVITY_UNAVAILABLE == connectivity.state )
    {
        if( 0 == run.unavailable_since_us )
        {
            run.unavailable_since_us = a_now_us;
        }
        else if( a_now_us - run.unavailable_since_us >= UPLOAD_UNAVAILABLE_GRACE_US )
        {
            attempt_failed( run.automatic ? "Home not in range" : "No usable network in range",
                            ESP_ERR_NOT_FOUND,
                            0,
                            false );
            return;
        }
    }
    else
    {
        run.unavailable_since_us = 0;
    }
    if( a_now_us - run.phase_started_us >= UPLOAD_JOIN_TIMEOUT_US )
    {
        attempt_failed( "Join timed out", ESP_ERR_TIMEOUT, 0, false );
        return;
    }
    show_joining();
}

static void poll_clock( int64_t a_now_us )
{
    if( !connectivity_service_ready_for( CONNECTIVITY_CLIENT_UPLOAD ) )
    {
        attempt_failed( "Network lost", ESP_FAIL, 0, false );
        return;
    }
    if( time_service_valid() )
    {
        launch_worker();
        return;
    }
    if( a_now_us - run.phase_started_us >= UPLOAD_CLOCK_TIMEOUT_US )
    {
        attempt_failed( "No network time", ESP_ERR_TIMEOUT, 0, false );
    }
}

static void finish_worker_result( const upload_result_t *a_result, bool a_network_lost )
{
    char text[ sizeof( status.message ) ];
    switch( a_result->outcome )
    {
        case UPLOAD_OUTCOME_DONE:
        {
            time_t utc = 0;
            last_record.last_success_utc = time_service_get( &utc ) ? (int64_t)utc : 0;
            last_record.last_sent = a_result->sent;
            last_record.last_accepted = a_result->accepted;
            if( 0U == a_result->sent && 0U == a_result->files_sent )
            {
                copy_text( text, sizeof( text ), "Up to date" );
            }
            else if( 0U == a_result->files_sent )
            {
                (void)snprintf( text, sizeof( text ), "Done: %" PRIu32 " records", a_result->sent );
            }
            else
            {
                (void)snprintf( text,
                                sizeof( text ),
                                "Done: %" PRIu32 " records, %" PRIu32 " capture%s",
                                a_result->sent,
                                a_result->files_sent,
                                1U == a_result->files_sent ? "" : "s" );
            }
            ESP_LOGI( TAG, "%s (%" PRIu32 " new)", text, a_result->accepted );
            finish_run( UPLOAD_STATE_DONE, UPLOAD_ENROLLMENT_APPROVED, text );
            break;
        }
        case UPLOAD_OUTCOME_PENDING:
            (void)snprintf(
                text, sizeof( text ), "Waiting for approval - fingerprint %s", fingerprint );
            finish_run( UPLOAD_STATE_DONE, UPLOAD_ENROLLMENT_PENDING, text );
            break;
        case UPLOAD_OUTCOME_REVOKED:
            persist_last( UPLOAD_ENROLLMENT_REVOKED );
            attempt_failed( "Revoked by the server", ESP_ERR_INVALID_STATE, 200, true );
            break;
        case UPLOAD_OUTCOME_CONFLICT:
            persist_last( UPLOAD_ENROLLMENT_CONFLICT );
            attempt_failed( "Conflict: an admin must Remove it", ESP_ERR_INVALID_STATE, 409, true );
            break;
        case UPLOAD_OUTCOME_CANCELLED:
            if( a_network_lost )
            {
                attempt_failed( "Network lost", ESP_FAIL, 0, false );
            }
            else
            {
                release_network();
                set_run_phase( UPLOAD_RUN_IDLE );
            }
            break;
        case UPLOAD_OUTCOME_FAILED:
        default:
        {
            /* Keep what the server last said about the enrollment, e.g. Approved or Busy. */
            portENTER_CRITICAL( &state_lock );
            const upload_enrollment_t enrollment = status.enrollment;
            portEXIT_CRITICAL( &state_lock );
            if( (uint32_t)enrollment != last_record.enrollment )
            {
                persist_last( enrollment );
            }
            attempt_failed( a_network_lost ? "Network lost"
                                           : ( '\0' != a_result->reason[ 0 ] ? a_result->reason
                                                                             : "Upload failed" ),
                            a_result->error,
                            a_result->http_status,
                            false );
            break;
        }
    }
}

static void poll_working( int64_t a_now_us )
{
    upload_result_t result;
    portENTER_CRITICAL( &state_lock );
    const bool finished = worker_finished;
    const bool lost = network_abort;
    if( finished )
    {
        result = finished_result;
        worker_finished = false;
    }
    portEXIT_CRITICAL( &state_lock );
    if( finished )
    {
        finish_worker_result( &result, lost );
        return;
    }

    if( connectivity_service_ready_for( CONNECTIVITY_CLIENT_UPLOAD ) )
    {
        run.network_lost_since_us = 0;
        return;
    }
    if( 0 == run.network_lost_since_us )
    {
        run.network_lost_since_us = a_now_us;
    }
    else if( !lost && a_now_us - run.network_lost_since_us >= UPLOAD_NETWORK_LOST_US )
    {
        ESP_LOGW( TAG, "network lost; abandoning the attempt" );
        portENTER_CRITICAL( &state_lock );
        network_abort = true;
        if( NULL != active_client )
        {
            (void)esp_http_client_set_timeout_ms( active_client, UPLOAD_HTTP_INTERRUPT_TIMEOUT_MS );
        }
        portEXIT_CRITICAL( &state_lock );
    }
}

static void poll_retry( int64_t a_now_us )
{
    const int64_t remaining_us = run.retry_at_us - a_now_us;
    if( remaining_us <= 0 )
    {
        begin_attempt();
        return;
    }
    const int32_t seconds = (int32_t)( ( remaining_us + 999999LL ) / 1000000LL );
    if( seconds != run.retry_shown_s )
    {
        show_retry( seconds );
    }
}

/** Capture rotation must run on the main task, which owns the capture service. */
static void service_rotation( void )
{
    portENTER_CRITICAL( &state_lock );
    const bool requested = rotate_requested && !rotate_done;
    portEXIT_CRITICAL( &state_lock );
    if( !requested )
    {
        return;
    }
    const esp_err_t result = capture_service_rotate();
    if( ESP_OK != result && ESP_ERR_INVALID_STATE != result )
    {
        ESP_LOGW( TAG, "capture rotation failed: %s", esp_err_to_name( result ) );
    }
    portENTER_CRITICAL( &state_lock );
    rotate_requested = false;
    rotate_done = true;
    portEXIT_CRITICAL( &state_lock );
}

/* --- Serial control --------------------------------------------------------------------------- */

#if CONFIG_HOTSPOTTER_SERIAL_CONTROL
static const char *state_text( upload_state_t a_state )
{
    switch( a_state )
    {
        case UPLOAD_STATE_IDLE:
            return "idle";
        case UPLOAD_STATE_CONNECTING:
            return "connecting";
        case UPLOAD_STATE_ENROLLING:
            return "enrolling";
        case UPLOAD_STATE_SENDING:
            return "sending";
        case UPLOAD_STATE_DONE:
            return "done";
        case UPLOAD_STATE_FAILED:
            return "failed";
        case UPLOAD_STATE_RETRY_WAIT:
            return "retry_wait";
        default:
            return "?";
    }
}

static bool find_source( const char *a_name, upload_source_t *a_source )
{
    if( 0 == strcasecmp( a_name, "history" ) )
    {
        *a_source = UPLOAD_SOURCE_HISTORY;
        return true;
    }
    for( int source = 0; source < (int)UPLOAD_SOURCE_COUNT; ++source )
    {
        if( 0 == strcasecmp( a_name, source_names[ source ] ) )
        {
            *a_source = (upload_source_t)source;
            return true;
        }
    }
    return false;
}

static void reply_sources( void )
{
    char text[ 96 ];
    size_t used = 0U;
    text[ 0 ] = '\0';
    for( int source = 0; source < (int)UPLOAD_SOURCE_COUNT && used < sizeof( text ); ++source )
    {
        const int written =
            snprintf( text + used,
                      sizeof( text ) - used,
                      "%s%s=%s",
                      0 == source ? "" : " ",
                      source_names[ source ],
                      upload_service_source_enabled( (upload_source_t)source ) ? "on" : "off" );
        if( written < 0 )
        {
            break;
        }
        used += (size_t)written;
    }
    serial_control_reply( "upload sources %s", text );
}

#define UPLOAD_PREVIEW_DEFAULT 3U
#define UPLOAD_PREVIEW_MAX 10U
#define UPLOAD_PREVIEW_CHUNK 150U
#define UPLOAD_PREVIEW_PRINT_BYTES ( 16U * 1024U )

/** @brief Reply with a_text in UPLOAD_PREVIEW_CHUNK pieces; continuations start with '+'. */
static void reply_chunked( const char *a_text )
{
    const size_t length = strlen( a_text );
    size_t start = 0U;
    do
    {
        const size_t remaining = length - start;
        const int part =
            (int)( remaining < UPLOAD_PREVIEW_CHUNK ? remaining : UPLOAD_PREVIEW_CHUNK );
        serial_control_reply( "%s%.*s", 0U == start ? "" : "+", part, a_text + start );
        start += (size_t)part;
    } while( start < length );
}

/** @brief Seq epoch of a source's identity without creating one; 0 when it has none yet. */
static uint32_t preview_epoch( uint8_t a_tag )
{
    upload_identity_t identity;
    char path[ UPLOAD_PATH_MAX ];
    (void)snprintf( path, sizeof( path ), UPLOAD_DIRECTORY "/source-%u.id", (unsigned)a_tag );
    if( ESP_OK == meta_read( path, &identity, sizeof( identity ) ) &&
        UPLOAD_IDENTITY_MAGIC == identity.magic &&
        identity_checksum( &identity ) == identity.checksum )
    {
        return identity_epoch( &identity );
    }
    return 0U;
}

/** @brief Print the records the first gateway probe reports would become. */
static void preview_probes( uint32_t a_count )
{
    const char *label = source_names[ UPLOAD_SOURCE_PROBES ];
    DIR *directory = opendir( GATEWAY_PROBE_DIRECTORY );
    if( NULL == directory )
    {
        serial_control_reply( "upload preview %s: no files", label );
        return;
    }
    char *text =
        heap_caps_malloc( UPLOAD_PROBE_TEXT_MAX + 1U, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
    char *printed =
        heap_caps_malloc( UPLOAD_PREVIEW_PRINT_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
    if( NULL == text || NULL == printed )
    {
        serial_control_reply( "upload preview %s: out of memory", label );
        (void)closedir( directory );
        heap_caps_free( text );
        heap_caps_free( printed );
        return;
    }
    const uint32_t epoch = preview_epoch( UPLOAD_RECORD_TAG_PROBES );
    serial_control_reply(
        "upload preview %s dir=%s epoch=%" PRIu32, label, GATEWAY_PROBE_DIRECTORY, epoch );
    uint32_t shown = 0U;
    for( struct dirent *entry = readdir( directory ); NULL != entry && shown < a_count;
         entry = readdir( directory ) )
    {
        if( !upload_record_probe_name( entry->d_name ) )
        {
            continue;
        }
        char name[ UPLOAD_RECORD_PROBE_NAME_MAX + 1U ];
        copy_text( name, sizeof( name ), entry->d_name );
        ++shown;
        if( ESP_OK != probe_read( name, text ) )
        {
            serial_control_reply( "upload preview %s: cannot read %s", label, name );
            continue;
        }
        cJSON *record = NULL;
        const uint64_t seq = upload_record_probe_seq( epoch, upload_record_name_hash( name ) );
        if( UPLOAD_RECORD_BUILT != upload_record_build_probe( name, text, seq, &record ) )
        {
            serial_control_reply( "upload preview %s: out of memory", label );
            continue;
        }
        const bool ok =
            cJSON_PrintPreallocated( record, printed, (int)UPLOAD_PREVIEW_PRINT_BYTES - 8, false );
        cJSON_Delete( record );
        if( ok )
        {
            reply_chunked( printed );
        }
        else
        {
            serial_control_reply( "upload preview %s: %s too large", label, name );
        }
    }
    (void)closedir( directory );
    heap_caps_free( text );
    heap_caps_free( printed );
    serial_control_reply( "upload preview %s done: %" PRIu32 " report(s)", label, shown );
}

/**
 * @brief Print the records the first lines of a source would become, without the network.
 * @details Reads the oldest file from its start, ignores every cursor and changes nothing; a
 *          missing source identity is not created, so the seq epoch then shows as 0.
 */
static void preview_source( const upload_stream_t *a_stream, uint32_t a_count )
{
    const char *label = source_names[ a_stream->source ];
    DIR *directory = opendir( a_stream->directory );
    if( NULL == directory )
    {
        serial_control_reply( "upload preview %s: no files", label );
        return;
    }
    bool found = false;
    uint32_t oldest = 0U;
    char name[ UPLOAD_NAME_MAX + 1U ] = { 0 };
    for( struct dirent *entry = readdir( directory ); NULL != entry; entry = readdir( directory ) )
    {
        uint32_t key = 0U;
        if( strlen( entry->d_name ) <= UPLOAD_NAME_MAX &&
            a_stream->file_key( a_stream->directory, entry->d_name, &key ) &&
            ( !found || key < oldest ) )
        {
            found = true;
            oldest = key;
            copy_text( name, sizeof( name ), entry->d_name );
        }
    }
    (void)closedir( directory );
    if( !found )
    {
        serial_control_reply( "upload preview %s: no files", label );
        return;
    }

    const uint32_t epoch = preview_epoch( a_stream->tag );
    char path[ UPLOAD_PATH_MAX ];

    char *line =
        heap_caps_malloc( UPLOAD_FILE_BUFFER_BYTES + 1U, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
    char *printed =
        heap_caps_malloc( UPLOAD_PREVIEW_PRINT_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
    (void)snprintf( path, sizeof( path ), "%s/%s", a_stream->directory, name );
    FILE *file = NULL != line && NULL != printed ? fopen( path, "rb" ) : NULL;
    if( NULL == file )
    {
        serial_control_reply( "upload preview %s: cannot read %s", label, name );
        heap_caps_free( line );
        heap_caps_free( printed );
        return;
    }
    serial_control_reply( "upload preview %s file=%s epoch=%" PRIu32, label, name, epoch );
    uint32_t index = 0U;
    for( ; index < a_count && NULL != fgets( line, UPLOAD_FILE_BUFFER_BYTES + 1U, file ); ++index )
    {
        size_t length = strlen( line );
        const bool complete = length > 0U && '\n' == line[ length - 1U ];
        if( !complete && !feof( file ) )
        {
            /* Overlong: drop the rest of it, as an upload would. */
            int character = 0;
            while( EOF != ( character = fgetc( file ) ) && '\n' != character )
            {
            }
            serial_control_reply( "upload preview line %" PRIu32 ": too long, skipped", index );
            continue;
        }
        if( complete )
        {
            line[ --length ] = '\0';
        }
        cJSON *record = NULL;
        const uint64_t seq = upload_record_seq( epoch, a_stream->tag, oldest, index );
        const upload_record_result_t built =
            upload_record_build( a_stream->kind, line, length, seq, &record );
        if( UPLOAD_RECORD_BUILT != built )
        {
            serial_control_reply( "upload preview line %" PRIu32 ": %s",
                                  index,
                                  UPLOAD_RECORD_NO_MEMORY == built ? "out of memory" : "skipped" );
            continue;
        }
        const bool ok =
            cJSON_PrintPreallocated( record, printed, (int)UPLOAD_PREVIEW_PRINT_BYTES - 8, false );
        cJSON_Delete( record );
        if( ok )
        {
            reply_chunked( printed );
        }
        else
        {
            serial_control_reply( "upload preview line %" PRIu32 ": record too large", index );
        }
    }
    (void)fclose( file );
    heap_caps_free( line );
    heap_caps_free( printed );
    serial_control_reply( "upload preview %s done: %" PRIu32 " line(s)", label, index );
}

static void preview_command( int a_argc, char *const a_argv[] )
{
    static const upload_stream_t *const streams[] = {
        &history_stream, &sightings_stream, &track_stream, &lora_stream, &logs_stream };
    upload_source_t source = UPLOAD_SOURCE_COUNT;
    if( a_argc < 3 || !find_source( a_argv[ 2 ], &source ) )
    {
        serial_control_reply(
            "upload preview: usage upload preview <hotspots|sightings|track|lora|probes|logs> "
            "[count]" );
        return;
    }
    uint32_t count = UPLOAD_PREVIEW_DEFAULT;
    if( a_argc >= 4 )
    {
        char *end = NULL;
        const unsigned long requested = strtoul( a_argv[ 3 ], &end, 10 );
        if( NULL == end || '\0' != *end || 0UL == requested )
        {
            serial_control_reply( "upload preview: count must be 1..%u", UPLOAD_PREVIEW_MAX );
            return;
        }
        count = requested > UPLOAD_PREVIEW_MAX ? UPLOAD_PREVIEW_MAX : (uint32_t)requested;
    }
    if( !storage_is_available() )
    {
        serial_control_reply( "upload preview: no SD card" );
        return;
    }
    if( UPLOAD_SOURCE_PROBES == source )
    {
        preview_probes( count );
        return;
    }
    for( size_t index = 0U; index < sizeof( streams ) / sizeof( streams[ 0 ] ); ++index )
    {
        if( streams[ index ]->source == source )
        {
            preview_source( streams[ index ], count );
            return;
        }
    }
    serial_control_reply( "upload preview: %s has no lines to preview", source_names[ source ] );
}

static void upload_command( int a_argc, char *const a_argv[] )
{
    const char *command = a_argc > 1 ? a_argv[ 1 ] : "status";
    if( 0 == strcmp( command, "status" ) )
    {
        upload_status_t snapshot;
        upload_service_status( &snapshot );
        serial_control_reply( "upload state=%s enrollment=%s http=%d phase=%s sent=%" PRIu32
                              " accepted=%" PRIu32 " files=%" PRIu32 "/%" PRIu32
                              " attempt=%u/%u message=\"%s\"",
                              state_text( snapshot.state ),
                              upload_service_enrollment_text( snapshot.enrollment ),
                              snapshot.http_status,
                              '\0' != snapshot.phase[ 0 ] ? snapshot.phase : "-",
                              snapshot.sent,
                              snapshot.accepted,
                              snapshot.files_sent,
                              snapshot.files_sent + snapshot.files_pending,
                              (unsigned)snapshot.attempt,
                              (unsigned)snapshot.attempts_max,
                              snapshot.message );
    }
    else if( 0 == strcmp( command, "start" ) )
    {
        const esp_err_t result = upload_service_start( false, NULL );
        serial_control_reply( "upload start %s",
                              ESP_OK == result ? "ok" : esp_err_to_name( result ) );
    }
    else if( 0 == strcmp( command, "stop" ) )
    {
        upload_service_stop();
        serial_control_reply( "upload stop ok" );
    }
    else if( 0 == strcmp( command, "sources" ) )
    {
        if( a_argc >= 4 )
        {
            upload_source_t source = UPLOAD_SOURCE_HISTORY;
            const bool on = 0 == strcasecmp( a_argv[ 3 ], "on" );
            if( !find_source( a_argv[ 2 ], &source ) ||
                ( !on && 0 != strcasecmp( a_argv[ 3 ], "off" ) ) )
            {
                serial_control_reply( "upload sources: usage upload sources [name on|off]" );
                return;
            }
            const esp_err_t result = upload_service_set_source_enabled( source, on );
            if( ESP_OK != result )
            {
                serial_control_reply( "upload sources %s", esp_err_to_name( result ) );
                return;
            }
        }
        reply_sources();
    }
    else if( 0 == strcmp( command, "endpoint" ) )
    {
        if( a_argc >= 3 )
        {
            const esp_err_t result = upload_service_set_endpoint( a_argv[ 2 ] );
            if( ESP_OK != result )
            {
                serial_control_reply( "upload endpoint %s", esp_err_to_name( result ) );
                return;
            }
        }
        char text[ UPLOAD_ENDPOINT_MAX + 1U ];
        upload_service_endpoint( text, sizeof( text ) );
        serial_control_reply( "upload endpoint %s", text );
    }
    else if( 0 == strcmp( command, "preview" ) )
    {
        preview_command( a_argc, a_argv );
    }
    else if( 0 == strcmp( command, "id" ) )
    {
        char text[ UPLOAD_FINGERPRINT_LENGTH + 1U ];
        upload_service_fingerprint( text, sizeof( text ) );
        serial_control_reply( "upload device=%s fingerprint=%s", upload_service_device_id(), text );
    }
    else
    {
        serial_control_reply(
            "upload: usage upload [status|start|stop|sources [name on|off]|endpoint [url]|id|"
            "preview <source> [count]]" );
    }
}
#endif

/* --- Public ----------------------------------------------------------------------------------- */

esp_err_t upload_service_init( void )
{
    if( initialized )
    {
        return ESP_OK;
    }
    const psa_status_t crypto = psa_crypto_init();
    if( PSA_SUCCESS != crypto )
    {
        ESP_LOGW( TAG, "PSA crypto unavailable (%d)", (int)crypto );
    }
    compute_device_id();
    token_persisted = load_token();
    if( !token_persisted )
    {
        uint8_t bytes[ UPLOAD_TOKEN_BYTES ];
        esp_fill_random( bytes, sizeof( bytes ) );
        hex_encode( bytes, sizeof( bytes ), token_hex );
        persist_token();
    }
    compute_fingerprint();
    load_endpoint();
    const uint32_t mask = load_sources();
    load_last();

    portENTER_CRITICAL( &state_lock );
    memset( &status, 0, sizeof( status ) );
    status.state = UPLOAD_STATE_IDLE;
    status.enrollment = (upload_enrollment_t)last_record.enrollment;
    status.phase = "";
    status.attempts_max = UPLOAD_ATTEMPTS_MAX;
    status.last_success_utc = last_record.last_success_utc;
    status.last_sent = last_record.last_sent;
    status.last_accepted = last_record.last_accepted;
    set_message_locked( idle_message( status.enrollment ) );
    sources_mask = mask;
    run_active = false;
    portEXIT_CRITICAL( &state_lock );
    memset( &run, 0, sizeof( run ) );

#if CONFIG_HOTSPOTTER_SERIAL_CONTROL
    (void)serial_control_register( "upload",
                                   "upload [status|start|stop|sources [name on|off]|endpoint "
                                   "[url]|id|preview <source> [count]]",
                                   upload_command );
#endif

    initialized = true;
    ESP_LOGI( TAG,
              "%s %s fingerprint %s endpoint %s",
              device_id,
              firmware_identity()->version,
              fingerprint,
              endpoint );
    return ESP_OK;
}

void upload_service_poll( void )
{
    if( !initialized )
    {
        return;
    }
    service_rotation();
    const int64_t now = now_us();
    switch( run.phase )
    {
        case UPLOAD_RUN_CONNECTING:
            poll_connecting( now );
            break;
        case UPLOAD_RUN_CLOCK:
            poll_clock( now );
            break;
        case UPLOAD_RUN_WORKING:
            poll_working( now );
            break;
        case UPLOAD_RUN_RETRY_WAIT:
            poll_retry( now );
            break;
        case UPLOAD_RUN_IDLE:
        default:
            break;
    }
}

esp_err_t upload_service_start( bool a_automatic, const uint8_t a_target[ 6 ] )
{
    if( !initialized )
    {
        return ESP_ERR_INVALID_STATE;
    }
    portENTER_CRITICAL( &state_lock );
    const bool busy = worker_running;
    const uint32_t mask = sources_mask;
    portEXIT_CRITICAL( &state_lock );
    if( UPLOAD_RUN_IDLE != run.phase || busy )
    {
        return ESP_ERR_INVALID_STATE;
    }
    persist_token();

    memset( &run, 0, sizeof( run ) );
    run.automatic = a_automatic;
    run.targeted = NULL != a_target;
    if( run.targeted )
    {
        memcpy( run.target, a_target, sizeof( run.target ) );
    }
    run.sources = mask;

    portENTER_CRITICAL( &state_lock );
    status.automatic = a_automatic;
    status.error = ESP_OK;
    status.http_status = 0;
    status.phase = "";
    status.sent = 0U;
    status.accepted = 0U;
    status.files_sent = 0U;
    status.files_pending = 0U;
    status.file_percent = 0U;
    status.attempt = 0U;
    status.attempts_max = UPLOAD_ATTEMPTS_MAX;
    status.retry_in_s = 0;
    portEXIT_CRITICAL( &state_lock );

    if( !storage_is_available() )
    {
        main_state( UPLOAD_STATE_FAILED );
        main_message( "No SD card" );
        return ESP_ERR_INVALID_STATE;
    }
    ESP_LOGI( TAG, "%s run started", a_automatic ? "automatic" : "manual" );
    begin_attempt();
    return ESP_OK;
}

void upload_service_stop( void )
{
    if( !initialized )
    {
        return;
    }
    portENTER_CRITICAL( &state_lock );
    const bool running = worker_running;
    cancel_requested = true;
    /* The worker alone owns the handle; active_client is cleared under this lock before the
       worker cleans it up, so it is alive here. Only the timeout is shortened. */
    if( NULL != active_client )
    {
        (void)esp_http_client_set_timeout_ms( active_client, UPLOAD_HTTP_INTERRUPT_TIMEOUT_MS );
    }
    portEXIT_CRITICAL( &state_lock );

    for( uint32_t waited = 0U; running && waited < UPLOAD_STOP_WAIT_MS; waited += 10U )
    {
        portENTER_CRITICAL( &state_lock );
        const bool still_running = worker_running;
        portEXIT_CRITICAL( &state_lock );
        if( !still_running )
        {
            break;
        }
        vTaskDelay( pdMS_TO_TICKS( 10U ) );
    }

    if( UPLOAD_RUN_IDLE == run.phase )
    {
        return; /* A finished run keeps its result for the screens. */
    }
    release_network();
    set_run_phase( UPLOAD_RUN_IDLE );
    portENTER_CRITICAL( &state_lock );
    status.state = UPLOAD_STATE_IDLE;
    status.retry_in_s = 0;
    status.phase = "";
    status.file_percent = 0U;
    set_message_locked( "Stopped" );
    portEXIT_CRITICAL( &state_lock );
    ESP_LOGI( TAG, "run stopped" );
}

bool upload_service_active( void )
{
    portENTER_CRITICAL( &state_lock );
    const bool active = run_active;
    portEXIT_CRITICAL( &state_lock );
    return active;
}

void upload_service_status( upload_status_t *a_status )
{
    if( NULL == a_status )
    {
        return;
    }
    portENTER_CRITICAL( &state_lock );
    *a_status = status;
    portEXIT_CRITICAL( &state_lock );
    if( NULL == a_status->phase )
    {
        a_status->phase = "";
    }
}

void upload_service_endpoint( char *a_out, size_t a_capacity )
{
    if( NULL == a_out || 0U == a_capacity )
    {
        return;
    }
    portENTER_CRITICAL( &state_lock );
    copy_text( a_out, a_capacity, '\0' != endpoint[ 0 ] ? endpoint : UPLOAD_DEFAULT_ENDPOINT );
    portEXIT_CRITICAL( &state_lock );
}

esp_err_t upload_service_set_endpoint( const char *a_endpoint )
{
    if( !initialized )
    {
        return ESP_ERR_INVALID_STATE;
    }
    char normalized[ UPLOAD_ENDPOINT_MAX + 1U ];
    esp_err_t result = normalize_endpoint( a_endpoint, normalized );
    if( ESP_OK != result )
    {
        return result;
    }
    portENTER_CRITICAL( &state_lock );
    const bool busy = run_active || worker_running;
    const bool same = 0 == strcmp( endpoint, normalized );
    portEXIT_CRITICAL( &state_lock );
    if( busy )
    {
        return ESP_ERR_INVALID_STATE; /* A run keeps the endpoint it started with. */
    }
    if( same )
    {
        return ESP_OK;
    }
    result = system_store_write( UPLOAD_ENDPOINT_KEY, normalized, strlen( normalized ) );
    if( ESP_OK != result )
    {
        return result;
    }
    portENTER_CRITICAL( &state_lock );
    copy_text( endpoint, sizeof( endpoint ), normalized );
    status.enrollment = UPLOAD_ENROLLMENT_UNKNOWN;
    status.http_status = 0;
    if( UPLOAD_STATE_IDLE == status.state || UPLOAD_STATE_DONE == status.state ||
        UPLOAD_STATE_FAILED == status.state )
    {
        status.state = UPLOAD_STATE_IDLE;
        set_message_locked( idle_message( UPLOAD_ENROLLMENT_UNKNOWN ) );
    }
    portEXIT_CRITICAL( &state_lock );
    persist_last( UPLOAD_ENROLLMENT_UNKNOWN );
    ESP_LOGI( TAG, "endpoint set to %s", normalized );
    return ESP_OK;
}

void upload_service_fingerprint( char *a_out, size_t a_capacity )
{
    if( NULL == a_out || 0U == a_capacity )
    {
        return;
    }
    portENTER_CRITICAL( &state_lock );
    copy_text( a_out, a_capacity, fingerprint );
    portEXIT_CRITICAL( &state_lock );
}

const char *upload_service_device_id( void )
{
    if( '\0' == device_id[ 0 ] )
    {
        compute_device_id();
    }
    return device_id;
}

bool upload_service_source_enabled( upload_source_t a_source )
{
    if( a_source >= UPLOAD_SOURCE_COUNT )
    {
        return false;
    }
    portENTER_CRITICAL( &state_lock );
    const bool enabled = 0U != ( sources_mask & ( 1U << a_source ) );
    portEXIT_CRITICAL( &state_lock );
    return enabled;
}

esp_err_t upload_service_set_source_enabled( upload_source_t a_source, bool a_enabled )
{
    if( a_source >= UPLOAD_SOURCE_COUNT )
    {
        return ESP_ERR_INVALID_ARG;
    }
    if( !initialized )
    {
        return ESP_ERR_INVALID_STATE;
    }
    portENTER_CRITICAL( &state_lock );
    upload_sources_record_t next = {
        .magic = UPLOAD_SOURCES_MAGIC, .mask = sources_mask, .known = UPLOAD_SOURCES_ALL };
    portEXIT_CRITICAL( &state_lock );
    if( a_enabled )
    {
        next.mask |= 1U << a_source;
    }
    else
    {
        next.mask &= ~( 1U << a_source );
    }
    /* A run in progress keeps the set it started with; the next run uses this one. */
    const esp_err_t result = system_store_write( UPLOAD_SOURCES_KEY, &next, sizeof( next ) );
    if( ESP_OK == result )
    {
        portENTER_CRITICAL( &state_lock );
        sources_mask = next.mask;
        portEXIT_CRITICAL( &state_lock );
    }
    return result;
}

const char *upload_service_source_name( upload_source_t a_source )
{
    return a_source < UPLOAD_SOURCE_COUNT ? source_names[ a_source ] : "?";
}

const char *upload_service_enrollment_text( upload_enrollment_t a_enrollment )
{
    switch( a_enrollment )
    {
        case UPLOAD_ENROLLMENT_PENDING:
            return "Pending";
        case UPLOAD_ENROLLMENT_APPROVED:
            return "Approved";
        case UPLOAD_ENROLLMENT_REVOKED:
            return "Revoked";
        case UPLOAD_ENROLLMENT_CONFLICT:
            return "Conflict";
        case UPLOAD_ENROLLMENT_BUSY:
            return "Busy";
        case UPLOAD_ENROLLMENT_UNKNOWN:
        default:
            return "Not enrolled";
    }
}
