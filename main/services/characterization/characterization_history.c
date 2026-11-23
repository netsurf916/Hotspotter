/**
    characterization_history.c : Hotspotter characterization history persistence
    Description: RFScout-compatible Hotspots history: a segmented JSONL journal
                 (/sdcard/hotspots/history/hotspots-NNNNNNNN.jsonl) of characterization,
                 location and summary records, replayed in the background into a PSRAM index
                 of (network identity, BSSID) records, compacted to one summary per identity,
                 and migrated once from the format 1 journal /sdcard/history/hotspotter.jsonl.
                 Everything runs on the main task from characterization_history_poll().
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "characterization_history.h"

#include "sdkconfig.h"
#include "services/memory/memory.h"
#include "services/storage/storage.h"
#include "services/time/time_service.h"
#if CONFIG_HOTSPOTTER_SERIAL_CONTROL
#include "services/control/serial_control.h"
#endif

#include "cJSON.h"
#include "esp_log.h"
#include "esp_timer.h"

#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* --- Layout and policy ------------------------------------------------------------------------ */

#define HISTORY_PARENT_DIRECTORY STORAGE_MOUNT_POINT "/hotspots"
#define HISTORY_DIRECTORY HISTORY_PARENT_DIRECTORY "/history"
#define HISTORY_SEGMENT_PREFIX "hotspots-"
#define HISTORY_LEGACY_PATH STORAGE_MOUNT_POINT "/history/hotspotter.jsonl"
#define HISTORY_LEGACY_DONE_PATH HISTORY_LEGACY_PATH ".migrated"
#define HISTORY_LEGACY_FORMAT 1
#define HISTORY_PATH_MAX 96U

#define HISTORY_SEGMENT_BYTES ( 256U * 1024U )
#define HISTORY_MAX_SEGMENTS 32U
/** A replay that read more than this compacts the journal afterwards. */
#define HISTORY_COMPACT_BYTES ( 1024U * 1024U )
/** Longest accepted journal line, excluding its newline. */
#define HISTORY_LINE_MAX 1536U
#define HISTORY_REPLAY_LINES_PER_POLL 64U
/** Replay and compaction yield once a poll has spent this long. */
#define HISTORY_POLL_BUDGET_US 60000LL
#define HISTORY_COMPACT_ENTRIES_PER_POLL 32U
#define HISTORY_DELETES_PER_POLL 8U
/** Records held in PSRAM while they wait for (or retry) the journal. */
#define HISTORY_PENDING_MAX 128U
#define HISTORY_FLUSH_INTERVAL_US 1000000LL
#define HISTORY_OPEN_RETRY_INTERVAL_US 5000000LL
#define HISTORY_COMPACT_RETRY_INTERVAL_US 60000000LL
/** Storage may restore a legacy journal after replay (re-encrypting a card); look for it. */
#define HISTORY_LEGACY_CHECK_INTERVAL_US 10000000LL
#define HISTORY_JSON_MAX_DEPTH 16U
/** Movement from an identity's last logged point that earns another location record. */
#define HISTORY_LOCATION_MOVE_M 50.0
/** Earlier times mean the clock was not set; such records carry no "utc". */
#define HISTORY_UTC_MIN 1700000000LL
#define HISTORY_UTC_MAX 253402300799.0
#define HISTORY_STATUS_YELLOW 1U
#define HISTORY_STATUS_GREEN 2U

/* --- Types ------------------------------------------------------------------------------------ */

typedef enum
{
    HISTORY_RECORD_CHARACTERIZATION = 0,
    HISTORY_RECORD_LOCATION,
} history_record_kind_t;

/** One journal record waiting to be written; applied to the index unless still replaying. */
typedef struct
{
    history_record_kind_t kind;
    bool applied;
    uint32_t identity_id; /**< Resolved when applied; 0 in legacy records. */
    uint8_t bssid[ 6 ];
    char ssid[ 33 ];
    int32_t auth_mode;
    int64_t utc; /**< 0 when the time was unknown. */
    bool rssi_valid;
    int8_t rssi;
    uint8_t status;
    characterization_network_config_t network;
    bool location_valid;
    double latitude_deg;
    double longitude_deg;
} history_record_t;

/** One (network identity, BSSID) record of the index. */
typedef struct
{
    characterization_history_entry_t entry;
    characterization_network_config_t network;
    bool gate_valid; /**< Last logged location point of this identity. */
    double gate_latitude_deg;
    double gate_longitude_deg;
    uint32_t validated_order; /**< Order of the latest characterization; higher is newer. */
} history_row_t;

typedef struct
{
    uint32_t number;
    uint32_t bytes;
} history_segment_t;

typedef enum
{
    HISTORY_STATE_CLOSED = 0, /**< No card, or the journal could not be opened yet. */
    HISTORY_STATE_REPLAYING,
    HISTORY_STATE_READY,
    HISTORY_STATE_COMPACTING,
} history_state_t;

typedef enum
{
    HISTORY_COMPACT_WRITING = 0,
    HISTORY_COMPACT_DELETING,
} history_compact_phase_t;

/* --- State (main task only) ------------------------------------------------------------------- */

static const char *TAG = "characterization_history";

static bool initialized;
static history_state_t state;
static int64_t open_retry_at_us;
static char *line_buffer; /* HISTORY_LINE_MAX + 2 bytes. */

/* Index. */
static history_row_t *rows;
static size_t row_count;
static size_t row_capacity;
static uint32_t next_identity_id;
static uint32_t validated_counter;
static bool index_degraded; /* An identity could not be stored; never compact over it. */

/* Records not yet in the journal. */
static history_record_t *pending;
static size_t pending_count;
static size_t pending_capacity;
static bool write_failed;
static bool roll_segment; /* The next append opens a new segment (torn tail, failed write). */
static int64_t next_flush_us;
static bool retention_warned;

/* Journal segments on the card, ascending. */
static history_segment_t *segments;
static size_t segment_count;
static size_t segment_capacity;
static uint32_t next_segment_number;

/* Replay. */
static FILE *replay_file;
static bool replay_in_legacy;
static bool replay_legacy_done;
static size_t replay_next_segment;
static bool replay_newest; /* The open file is the newest segment. */
static uint64_t replay_total_bytes;
static uint64_t replay_read_bytes;
static uint32_t bad_lines;        /* Malformed segment lines; they forbid compaction. */
static uint32_t legacy_bad_lines; /* Malformed legacy lines; they stay in the .migrated file. */
static uint32_t torn_lines;       /* Unterminated segment tails: interrupted writes. */
static bool legacy_present;       /* The legacy journal was replayed and awaits migration. */
static int64_t legacy_check_at_us;
/* Located points of the legacy journal, written as location records by the migration. */
static history_record_t *migration_points;
static size_t migration_point_count;
static size_t migration_point_capacity;

/* Compaction. */
static bool compaction_requested;
static int64_t compaction_retry_at_us;
static history_compact_phase_t compact_phase;
static history_row_t *compact_rows;
static size_t compact_count;
static size_t compact_cursor;
static size_t compact_point_cursor; /* Migration points written so far. */
static uint32_t compact_old_last;   /* Segments numbered up to this predate the compaction. */
static uint32_t compact_output;     /* Output segment being written, 0 before the first. */
static size_t compact_delete_index;

/* --- Small helpers ---------------------------------------------------------------------------- */

static bool grow( void **a_items, size_t *a_capacity, size_t a_needed, size_t a_size )
{
    if( a_needed <= *a_capacity )
        return true;

    size_t capacity = 0U == *a_capacity ? 16U : *a_capacity;
    while( capacity < a_needed )
    {
        if( capacity > SIZE_MAX / 2U )
            return false;
        capacity *= 2U;
    }
    uint8_t *items = memory_resize( MEMORY_OWNER_CHARACTERIZATION, *a_items, capacity, a_size );
    if( NULL == items )
        return false;
    memset( &items[ *a_capacity * a_size ], 0, ( capacity - *a_capacity ) * a_size );
    *a_items = items;
    *a_capacity = capacity;
    return true;
}

static void segment_path( uint32_t a_number, char *a_path, size_t a_capacity )
{
    snprintf( a_path,
              a_capacity,
              HISTORY_DIRECTORY "/" HISTORY_SEGMENT_PREFIX "%08" PRIu32 ".jsonl",
              a_number );
}

/** @brief "hotspots-NNNNNNNN.jsonl" (exactly 8 digits) to its number; 0 is never valid. */
static bool parse_segment_name( const char *a_name, uint32_t *a_number )
{
    unsigned long number = 0UL;
    char trailing = '\0';
    char canonical[ 32 ];
    if( 1 != sscanf( a_name, HISTORY_SEGMENT_PREFIX "%8lu.jsonl%c", &number, &trailing ) ||
        0UL == number )
        return false;
    snprintf( canonical, sizeof( canonical ), HISTORY_SEGMENT_PREFIX "%08lu.jsonl", number );
    if( 0 != strcmp( canonical, a_name ) )
        return false;
    *a_number = (uint32_t)number;
    return true;
}

static int compare_segments( const void *a_left, const void *a_right )
{
    const uint32_t left = ( (const history_segment_t *)a_left )->number;
    const uint32_t right = ( (const history_segment_t *)a_right )->number;
    return left == right ? 0 : ( left < right ? -1 : 1 );
}

static history_segment_t *find_segment( uint32_t a_number )
{
    for( size_t index = 0U; index < segment_count; ++index )
        if( segments[ index ].number == a_number )
            return &segments[ index ];
    return NULL;
}

/** @brief Record a segment's size, adding it (in order) when it is new. */
static void note_segment( uint32_t a_number, uint32_t a_bytes )
{
    history_segment_t *segment = find_segment( a_number );
    if( NULL == segment )
    {
        if( !grow(
                (void **)&segments, &segment_capacity, segment_count + 1U, sizeof( *segments ) ) )
            return;
        segment = &segments[ segment_count++ ];
        segment->number = a_number;
        qsort( segments, segment_count, sizeof( *segments ), compare_segments );
        segment = find_segment( a_number );
    }
    segment->bytes = a_bytes;
    if( a_number >= next_segment_number )
        next_segment_number = a_number + 1U;
}

static void forget_segment( uint32_t a_number )
{
    for( size_t index = 0U; index < segment_count; ++index )
    {
        if( segments[ index ].number != a_number )
            continue;
        memmove( &segments[ index ],
                 &segments[ index + 1U ],
                 ( segment_count - index - 1U ) * sizeof( *segments ) );
        --segment_count;
        return;
    }
}

static bool make_directory( const char *a_path )
{
    if( 0 == mkdir( a_path, 0755 ) || EEXIST == errno )
        return true;
    struct stat info;
    return 0 == stat( a_path, &info ) && S_ISDIR( info.st_mode );
}

static double distance_m( double a_latitude_deg,
                          double a_longitude_deg,
                          double a_other_latitude_deg,
                          double a_other_longitude_deg )
{
    const double latitude_m = ( a_other_latitude_deg - a_latitude_deg ) * 111320.0;
    const double longitude_m = ( a_other_longitude_deg - a_longitude_deg ) * 111320.0 *
                               cos( a_latitude_deg * 0.017453292519943295 );
    return sqrt( latitude_m * latitude_m + longitude_m * longitude_m );
}

static bool position_valid( double a_latitude_deg, double a_longitude_deg )
{
    return isfinite( a_latitude_deg ) && isfinite( a_longitude_deg ) && a_latitude_deg >= -90.0 &&
           a_latitude_deg <= 90.0 && a_longitude_deg >= -180.0 && a_longitude_deg <= 180.0;
}

static int64_t trusted_utc( int64_t a_utc )
{
    return a_utc >= HISTORY_UTC_MIN && (double)a_utc <= HISTORY_UTC_MAX ? a_utc : 0LL;
}

/* --- Index ------------------------------------------------------------------------------------ */

void characterization_history_network_evidence( const characterization_network_config_t *a_network,
                                                characterization_network_evidence_t *a_evidence )
{
    if( NULL == a_evidence )
        return;

    memset( a_evidence, 0, sizeof( *a_evidence ) );
    if( NULL == a_network )
        return;

    a_evidence->subnet_valid = 0U != a_network->gateway && 0U != a_network->netmask;
    a_evidence->gateway = a_network->gateway;
    a_evidence->netmask = a_network->netmask;
    a_evidence->gateway_mac_valid = a_network->gateway_mac_valid;
    memcpy( a_evidence->gateway_mac, a_network->gateway_mac, sizeof( a_evidence->gateway_mac ) );
}

/**
 * Only confirmed association evidence distinguishes historical identities. Missing evidence
 * does not conflict with a known value, but two different known values do. Public IP and colo
 * never decide identity.
 */
static bool network_compatible( const characterization_network_config_t *a_left,
                                const characterization_network_config_t *a_right )
{
    if( ( 0U != a_left->gateway && 0U != a_right->gateway &&
          a_left->gateway != a_right->gateway ) ||
        ( 0U != a_left->netmask && 0U != a_right->netmask &&
          a_left->netmask != a_right->netmask ) ||
        ( 0U != a_left->dns_main && 0U != a_right->dns_main &&
          a_left->dns_main != a_right->dns_main ) ||
        ( 0U != a_left->dns_backup && 0U != a_right->dns_backup &&
          a_left->dns_backup != a_right->dns_backup ) )
        return false;
    return !a_left->gateway_mac_valid || !a_right->gateway_mac_valid ||
           0 == memcmp( a_left->gateway_mac, a_right->gateway_mac, sizeof( a_left->gateway_mac ) );
}

static unsigned network_similarity( const characterization_network_config_t *a_left,
                                    const characterization_network_config_t *a_right )
{
    unsigned score = 0U;
    if( a_left->gateway_mac_valid && a_right->gateway_mac_valid )
        score += 16U;
    if( 0U != a_left->gateway && a_left->gateway == a_right->gateway )
        score += 8U;
    if( 0U != a_left->netmask && a_left->netmask == a_right->netmask )
        score += 4U;
    if( 0U != a_left->dns_main && a_left->dns_main == a_right->dns_main )
        score += 2U;
    if( 0U != a_left->dns_backup && a_left->dns_backup == a_right->dns_backup )
        ++score;
    return score;
}

static bool row_matches( const history_row_t *a_row,
                         const uint8_t a_bssid[ 6 ],
                         const char *a_ssid,
                         int32_t a_auth_mode )
{
    return 0 == memcmp( a_row->entry.bssid, a_bssid, sizeof( a_row->entry.bssid ) ) &&
           0 == strcmp( a_row->entry.ssid, a_ssid ) &&
           (int32_t)a_row->entry.auth_mode == a_auth_mode;
}

/** @brief The most recently validated identity of a BSSID with this SSID/security. */
static history_row_t *
resolve_row( const uint8_t a_bssid[ 6 ], const char *a_ssid, int32_t a_auth_mode )
{
    history_row_t *best = NULL;
    for( size_t index = 0U; index < row_count; ++index )
    {
        history_row_t *row = &rows[ index ];
        if( 0U == row->entry.success_count || !row_matches( row, a_bssid, a_ssid, a_auth_mode ) )
            continue;
        if( NULL == best || row->validated_order > best->validated_order )
            best = row;
    }
    return best;
}

static history_row_t *find_identity_id( const uint8_t a_bssid[ 6 ], uint32_t a_identity_id )
{
    for( size_t index = 0U; index < row_count; ++index )
        if( rows[ index ].entry.identity_id == a_identity_id &&
            0 == memcmp( rows[ index ].entry.bssid, a_bssid, sizeof( rows[ index ].entry.bssid ) ) )
            return &rows[ index ];
    return NULL;
}

/** An ambiguous sparse record must not arbitrarily enrich an older identity. */
static history_row_t *find_identity( const history_record_t *a_record )
{
    if( 0U != a_record->identity_id )
        return find_identity_id( a_record->bssid, a_record->identity_id );

    history_row_t *best = NULL;
    unsigned best_score = 0U;
    bool ambiguous = false;
    for( size_t index = 0U; index < row_count; ++index )
    {
        history_row_t *row = &rows[ index ];
        if( !row_matches( row, a_record->bssid, a_record->ssid, a_record->auth_mode ) ||
            !network_compatible( &row->network, &a_record->network ) )
            continue;
        const unsigned score = network_similarity( &row->network, &a_record->network );
        if( NULL == best || score > best_score )
        {
            best = row;
            best_score = score;
            ambiguous = false;
        }
        else if( score == best_score )
            ambiguous = true;
    }
    return ambiguous ? NULL : best;
}

static history_row_t *find_or_create( const history_record_t *a_record )
{
    history_row_t *row = find_identity( a_record );
    if( NULL != row )
        return row;
    if( UINT32_MAX == next_identity_id ||
        !grow( (void **)&rows, &row_capacity, row_count + 1U, sizeof( *rows ) ) )
    {
        if( !index_degraded )
            ESP_LOGE( TAG, "history index full: identity not kept in memory" );
        index_degraded = true;
        return NULL;
    }
    row = &rows[ row_count++ ];
    memset( row, 0, sizeof( *row ) );
    row->entry.identity_id =
        0U != a_record->identity_id ? a_record->identity_id : ++next_identity_id;
    if( row->entry.identity_id > next_identity_id )
        next_identity_id = row->entry.identity_id;
    memcpy( row->entry.bssid, a_record->bssid, sizeof( row->entry.bssid ) );
    snprintf( row->entry.ssid, sizeof( row->entry.ssid ), "%s", a_record->ssid );
    row->entry.auth_mode = (wifi_auth_mode_t)a_record->auth_mode;
    return row;
}

static void extend_bounds( history_row_t *a_row, double a_latitude_deg, double a_longitude_deg )
{
    characterization_history_entry_t *entry = &a_row->entry;
    if( !entry->location_valid || 0U == entry->location_samples )
    {
        entry->min_latitude_deg = a_latitude_deg;
        entry->max_latitude_deg = a_latitude_deg;
        entry->min_longitude_deg = a_longitude_deg;
        entry->max_longitude_deg = a_longitude_deg;
        entry->location_samples = 1U;
    }
    else
    {
        entry->min_latitude_deg = fmin( entry->min_latitude_deg, a_latitude_deg );
        entry->max_latitude_deg = fmax( entry->max_latitude_deg, a_latitude_deg );
        entry->min_longitude_deg = fmin( entry->min_longitude_deg, a_longitude_deg );
        entry->max_longitude_deg = fmax( entry->max_longitude_deg, a_longitude_deg );
        if( UINT32_MAX != entry->location_samples )
            ++entry->location_samples;
    }
    entry->location_valid = true;
    entry->centroid_latitude_deg = ( entry->min_latitude_deg + entry->max_latitude_deg ) / 2.0;
    entry->centroid_longitude_deg = ( entry->min_longitude_deg + entry->max_longitude_deg ) / 2.0;
}

static void set_gate( history_row_t *a_row, double a_latitude_deg, double a_longitude_deg )
{
    a_row->gate_valid = true;
    a_row->gate_latitude_deg = a_latitude_deg;
    a_row->gate_longitude_deg = a_longitude_deg;
}

static void note_seen( history_row_t *a_row, int64_t a_utc )
{
    if( a_utc > a_row->entry.last_seen )
        a_row->entry.last_seen = a_utc;
}

/** @brief Fields every characterization and summary sets from its latest check. */
static void apply_check( history_row_t *a_row, const history_record_t *a_record )
{
    characterization_history_entry_t *entry = &a_row->entry;
    entry->status = a_record->status;
    entry->validated_at = a_record->utc;
    note_seen( a_row, a_record->utc );
    entry->rssi_last = a_record->rssi;
    entry->camera_evidence = a_record->network.camera_evidence;
    a_row->network.channel = a_record->network.channel;
    a_row->network.camera_evidence = a_record->network.camera_evidence;
    a_row->network.ntp_valid = a_record->network.ntp_valid;
    a_row->network.ntp_epoch = a_record->network.ntp_epoch;
    a_row->network.ntp_delta_valid = a_record->network.ntp_delta_valid;
    a_row->network.ntp_delta_s = a_record->network.ntp_delta_s;
    snprintf( entry->public_ip, sizeof( entry->public_ip ), "%s", a_row->network.public_ip );
    snprintf( entry->cloudflare_colo,
              sizeof( entry->cloudflare_colo ),
              "%s",
              a_row->network.cloudflare_colo );
    characterization_history_network_evidence( &a_row->network, &entry->evidence );
    a_row->validated_order = ++validated_counter;
}

static void apply_characterization( history_record_t *a_record )
{
    history_row_t *row = find_or_create( a_record );
    if( NULL == row )
        return;
    a_record->identity_id = row->entry.identity_id;

    /* An incomplete later response must not erase known network identity. */
    const characterization_network_config_t *network = &a_record->network;
    if( 0U != network->gateway )
        row->network.gateway = network->gateway;
    if( 0U != network->netmask )
        row->network.netmask = network->netmask;
    if( 0U != network->dns_main )
        row->network.dns_main = network->dns_main;
    if( 0U != network->dns_backup )
        row->network.dns_backup = network->dns_backup;
    if( network->gateway_mac_valid )
    {
        row->network.gateway_mac_valid = true;
        memcpy(
            row->network.gateway_mac, network->gateway_mac, sizeof( row->network.gateway_mac ) );
    }
    if( '\0' != network->public_ip[ 0 ] )
    {
        memcpy( row->network.public_ip, network->public_ip, sizeof( row->network.public_ip ) );
        memcpy( row->network.cloudflare_colo,
                network->cloudflare_colo,
                sizeof( row->network.cloudflare_colo ) );
    }
    apply_check( row, a_record );
    if( UINT32_MAX != row->entry.success_count )
        ++row->entry.success_count;
    /*
     * RFScoutWeb places hotspots only from location records (and summary bounds), never from a
     * characterization's own lat/lon, so every located characterization is followed by a
     * location record at the same point: that record extends the bounds, the characterization
     * only moves the movement gate.
     */
    if( a_record->location_valid )
        set_gate( row, a_record->latitude_deg, a_record->longitude_deg );
}

static void apply_location( history_record_t *a_record )
{
    history_row_t *row = 0U != a_record->identity_id
                             ? find_identity_id( a_record->bssid, a_record->identity_id )
                             : resolve_row( a_record->bssid, a_record->ssid, a_record->auth_mode );
    if( NULL == row || 0U == row->entry.success_count || !a_record->location_valid )
        return;
    a_record->identity_id = row->entry.identity_id;
    extend_bounds( row, a_record->latitude_deg, a_record->longitude_deg );
    set_gate( row, a_record->latitude_deg, a_record->longitude_deg );
    note_seen( row, a_record->utc );
}

static void apply_record( history_record_t *a_record )
{
    if( HISTORY_RECORD_CHARACTERIZATION == a_record->kind )
        apply_characterization( a_record );
    else
        apply_location( a_record );
    a_record->applied = true;
}

/* --- Journal line formatting ------------------------------------------------------------------ */

static int line_printf( char *a_line, size_t a_capacity, int a_length, const char *a_format, ... )
    __attribute__( ( format( printf, 4, 5 ) ) );

static int line_printf( char *a_line, size_t a_capacity, int a_length, const char *a_format, ... )
{
    if( a_length < 0 || (size_t)a_length >= a_capacity )
        return -1;
    va_list arguments;
    va_start( arguments, a_format );
    const int written =
        vsnprintf( &a_line[ a_length ], a_capacity - (size_t)a_length, a_format, arguments );
    va_end( arguments );
    if( written < 0 || (size_t)written >= a_capacity - (size_t)a_length )
        return -1;
    return a_length + written;
}

/** @brief Append a JSON string literal of a_text. */
static int line_string( char *a_line, size_t a_capacity, int a_length, const char *a_text )
{
    int length = line_printf( a_line, a_capacity, a_length, "\"" );
    for( const unsigned char *cursor = (const unsigned char *)a_text;
         length >= 0 && '\0' != *cursor;
         ++cursor )
    {
        if( '"' == *cursor || '\\' == *cursor )
            length = line_printf( a_line, a_capacity, length, "\\%c", *cursor );
        else if( *cursor < 0x20U )
            length = line_printf( a_line, a_capacity, length, "\\u%04x", (unsigned)*cursor );
        else
            length = line_printf( a_line, a_capacity, length, "%c", *cursor );
    }
    return line_printf( a_line, a_capacity, length, "\"" );
}

static int format_identity( char *a_line,
                            size_t a_capacity,
                            const char *a_type,
                            int64_t a_utc,
                            const uint8_t a_bssid[ 6 ],
                            const char *a_ssid,
                            int32_t a_auth_mode,
                            uint32_t a_identity_id )
{
    int length = line_printf( a_line, a_capacity, 0, "{\"type\":\"%s\"", a_type );
    if( 0LL != trusted_utc( a_utc ) )
        length = line_printf( a_line, a_capacity, length, ",\"utc\":%lld", (long long)a_utc );
    length = line_printf( a_line,
                          a_capacity,
                          length,
                          ",\"bssid\":\"%02X%02X%02X%02X%02X%02X\",\"ssid\":",
                          a_bssid[ 0 ],
                          a_bssid[ 1 ],
                          a_bssid[ 2 ],
                          a_bssid[ 3 ],
                          a_bssid[ 4 ],
                          a_bssid[ 5 ] );
    length = line_string( a_line, a_capacity, length, a_ssid );
    length = line_printf( a_line, a_capacity, length, ",\"auth_mode\":%ld", (long)a_auth_mode );
    if( 0U != a_identity_id )
        length = line_printf(
            a_line, a_capacity, length, ",\"identity_id\":%lu", (unsigned long)a_identity_id );
    return length;
}

static const char *status_name( uint8_t a_status )
{
    return HISTORY_STATUS_GREEN == a_status ? "green" : "yellow";
}

static int format_channel( char *a_line,
                           size_t a_capacity,
                           int a_length,
                           const characterization_network_config_t *a_network )
{
    return line_printf(
        a_line, a_capacity, a_length, ",\"channel\":%u", (unsigned)a_network->channel );
}

/** @brief Network identity, egress, camera and NTP evidence of one check. */
static int format_check( char *a_line,
                         size_t a_capacity,
                         int a_length,
                         const characterization_network_config_t *a_network )
{
    int length = line_printf( a_line,
                              a_capacity,
                              a_length,
                              ",\"gateway\":%lu,\"netmask\":%lu,\"dns\":[%lu,%lu]",
                              (unsigned long)a_network->gateway,
                              (unsigned long)a_network->netmask,
                              (unsigned long)a_network->dns_main,
                              (unsigned long)a_network->dns_backup );
    if( a_network->gateway_mac_valid )
    {
        const uint8_t *mac = a_network->gateway_mac;
        length = line_printf( a_line,
                              a_capacity,
                              length,
                              ",\"gateway_mac\":\"%02X%02X%02X%02X%02X%02X\"",
                              mac[ 0 ],
                              mac[ 1 ],
                              mac[ 2 ],
                              mac[ 3 ],
                              mac[ 4 ],
                              mac[ 5 ] );
    }
    if( '\0' != a_network->public_ip[ 0 ] )
    {
        length = line_printf( a_line, a_capacity, length, ",\"public_ip\":" );
        length = line_string( a_line, a_capacity, length, a_network->public_ip );
        length = line_printf( a_line, a_capacity, length, ",\"colo\":" );
        length = line_string( a_line, a_capacity, length, a_network->cloudflare_colo );
    }
    length = line_printf( a_line,
                          a_capacity,
                          length,
                          ",\"camera_evidence\":%lu",
                          (unsigned long)a_network->camera_evidence );
    if( a_network->ntp_valid )
    {
        length = line_printf(
            a_line, a_capacity, length, ",\"ntp_epoch\":%lld", (long long)a_network->ntp_epoch );
        if( a_network->ntp_delta_valid )
            length = line_printf(
                a_line, a_capacity, length, ",\"ntp_delta_s\":%ld", (long)a_network->ntp_delta_s );
    }
    return length;
}

/** @brief One "characterization" or "location" line, without its newline. */
static int format_record( const history_record_t *a_record, char *a_line, size_t a_capacity )
{
    const bool location = HISTORY_RECORD_LOCATION == a_record->kind;
    int length = format_identity( a_line,
                                  a_capacity,
                                  location ? "location" : "characterization",
                                  a_record->utc,
                                  a_record->bssid,
                                  a_record->ssid,
                                  a_record->auth_mode,
                                  a_record->identity_id );
    if( a_record->rssi_valid )
        length = line_printf( a_line, a_capacity, length, ",\"rssi\":%d", (int)a_record->rssi );
    if( !location )
    {
        length = format_channel( a_line, a_capacity, length, &a_record->network );
        length = line_printf(
            a_line, a_capacity, length, ",\"status\":\"%s\"", status_name( a_record->status ) );
        length = format_check( a_line, a_capacity, length, &a_record->network );
    }
    if( a_record->location_valid )
        length = line_printf( a_line,
                              a_capacity,
                              length,
                              ",\"lat\":%.7f,\"lon\":%.7f",
                              a_record->latitude_deg,
                              a_record->longitude_deg );
    return line_printf( a_line, a_capacity, length, "}" );
}

/** @brief One "summary" line: the compacted state of one (network identity, BSSID). */
static int format_summary( const history_row_t *a_row, char *a_line, size_t a_capacity )
{
    const characterization_history_entry_t *entry = &a_row->entry;
    int length = format_identity( a_line,
                                  a_capacity,
                                  "summary",
                                  entry->validated_at,
                                  entry->bssid,
                                  entry->ssid,
                                  (int32_t)entry->auth_mode,
                                  entry->identity_id );
    length = line_printf( a_line,
                          a_capacity,
                          length,
                          ",\"rssi\":%d,\"status\":\"%s\",\"successes\":%lu",
                          (int)entry->rssi_last,
                          status_name( entry->status ),
                          (unsigned long)entry->success_count );
    length = format_channel( a_line, a_capacity, length, &a_row->network );
    length = format_check( a_line, a_capacity, length, &a_row->network );
    if( entry->location_valid )
        length = line_printf( a_line,
                              a_capacity,
                              length,
                              ",\"min_lat\":%.7f,\"max_lat\":%.7f,\"min_lon\":%.7f,"
                              "\"max_lon\":%.7f,\"samples\":%lu",
                              entry->min_latitude_deg,
                              entry->max_latitude_deg,
                              entry->min_longitude_deg,
                              entry->max_longitude_deg,
                              (unsigned long)entry->location_samples );
    return line_printf( a_line, a_capacity, length, "}" );
}

/* --- Journal line parsing --------------------------------------------------------------------- */

static bool parse_mac( const char *a_text, bool a_colons, uint8_t a_mac[ 6 ] )
{
    unsigned value[ 6 ];
    if( NULL == a_text || ( a_colons ? 17U : 12U ) != strlen( a_text ) ||
        6 != sscanf( a_text,
                     a_colons ? "%2x:%2x:%2x:%2x:%2x:%2x" : "%2x%2x%2x%2x%2x%2x",
                     &value[ 0 ],
                     &value[ 1 ],
                     &value[ 2 ],
                     &value[ 3 ],
                     &value[ 4 ],
                     &value[ 5 ] ) )
        return false;
    for( size_t index = 0U; index < 6U; ++index )
        a_mac[ index ] = (uint8_t)value[ index ];
    return true;
}

static const char *json_text( const cJSON *a_root, const char *a_key )
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive( a_root, a_key );
    return cJSON_IsString( item ) && NULL != item->valuestring ? item->valuestring : NULL;
}

static bool json_number( const cJSON *a_root, const char *a_key, double *a_value )
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive( a_root, a_key );
    if( !cJSON_IsNumber( item ) || !isfinite( item->valuedouble ) )
        return false;
    *a_value = item->valuedouble;
    return true;
}

static bool
json_optional_range( const cJSON *a_root, const char *a_key, double a_minimum, double a_maximum )
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive( a_root, a_key );
    if( NULL == item )
        return true;
    return cJSON_IsNumber( item ) && isfinite( item->valuedouble ) &&
           item->valuedouble >= a_minimum && item->valuedouble <= a_maximum;
}

/** Reject numeric values that cannot be represented safely by history fields. */
static bool numeric_fields_valid( const cJSON *a_root )
{
    static const struct
    {
        const char *name;
        double minimum;
        double maximum;
    } limits[] = {
        { "gateway", 0.0, (double)UINT32_MAX },
        { "netmask", 0.0, (double)UINT32_MAX },
        { "camera_evidence", 0.0, (double)UINT32_MAX },
        { "successes", 0.0, (double)UINT32_MAX },
        { "samples", 0.0, (double)UINT32_MAX },
        { "identity_id", 0.0, (double)UINT32_MAX },
        { "auth_mode", (double)INT32_MIN, (double)INT32_MAX },
        { "utc", -2208988800.0, HISTORY_UTC_MAX },
        { "rssi", -128.0, 127.0 },
        { "lat", -90.0, 90.0 },
        { "lon", -180.0, 180.0 },
        { "min_lat", -90.0, 90.0 },
        { "max_lat", -90.0, 90.0 },
        { "min_lon", -180.0, 180.0 },
        { "max_lon", -180.0, 180.0 },
    };
    for( size_t index = 0U; index < sizeof( limits ) / sizeof( limits[ 0 ] ); ++index )
        if( !json_optional_range(
                a_root, limits[ index ].name, limits[ index ].minimum, limits[ index ].maximum ) )
            return false;

    const cJSON *dns = cJSON_GetObjectItemCaseSensitive( a_root, "dns" );
    if( NULL == dns )
        return true;
    if( !cJSON_IsArray( dns ) )
        return false;
    for( int index = 0; index < cJSON_GetArraySize( dns ); ++index )
    {
        const cJSON *item = cJSON_GetArrayItem( dns, index );
        if( !cJSON_IsNumber( item ) || !isfinite( item->valuedouble ) || item->valuedouble < 0.0 ||
            item->valuedouble > (double)UINT32_MAX )
            return false;
    }
    return true;
}

/** Reject deeply nested untrusted SD JSON before cJSON's recursive parser sees it. */
static bool json_depth_safe( const char *a_text, size_t a_length )
{
    unsigned depth = 0U;
    bool quoted = false;
    bool escaped = false;
    for( size_t index = 0U; index < a_length; ++index )
    {
        const char character = a_text[ index ];
        if( quoted )
        {
            if( escaped )
                escaped = false;
            else if( '\\' == character )
                escaped = true;
            else if( '"' == character )
                quoted = false;
        }
        else if( '"' == character )
            quoted = true;
        else if( '{' == character || '[' == character )
        {
            if( ++depth > HISTORY_JSON_MAX_DEPTH )
                return false;
        }
        else if( '}' == character || ']' == character )
        {
            if( 0U == depth )
                return false;
            --depth;
        }
    }
    return 0U == depth && !quoted;
}

/* NTP evidence is optional; records written before it existed simply lack it. */
static void parse_ntp( const cJSON *a_root, characterization_network_config_t *a_network )
{
    double epoch = 0.0;
    double delta = 0.0;
    if( !json_number( a_root, "ntp_epoch", &epoch ) || epoch < -2208988800.0 ||
        epoch > HISTORY_UTC_MAX )
        return;
    a_network->ntp_valid = true;
    a_network->ntp_epoch = (int64_t)epoch;
    if( json_number( a_root, "ntp_delta_s", &delta ) && delta >= (double)INT32_MIN &&
        delta <= (double)INT32_MAX )
    {
        a_network->ntp_delta_valid = true;
        a_network->ntp_delta_s = (int32_t)delta;
    }
}

static void parse_network( const cJSON *a_root, characterization_network_config_t *a_network )
{
    double value = 0.0;
    a_network->gateway = json_number( a_root, "gateway", &value ) ? (uint32_t)value : 0U;
    a_network->netmask = json_number( a_root, "netmask", &value ) ? (uint32_t)value : 0U;
    const cJSON *dns = cJSON_GetObjectItemCaseSensitive( a_root, "dns" );
    const cJSON *primary = cJSON_GetArrayItem( dns, 0 );
    const cJSON *backup = cJSON_GetArrayItem( dns, 1 );
    a_network->dns_main = cJSON_IsNumber( primary ) ? (uint32_t)primary->valuedouble : 0U;
    a_network->dns_backup = cJSON_IsNumber( backup ) ? (uint32_t)backup->valuedouble : 0U;
    a_network->gateway_mac_valid =
        parse_mac( json_text( a_root, "gateway_mac" ), false, a_network->gateway_mac );
    const char *public_ip = json_text( a_root, "public_ip" );
    const char *colo = json_text( a_root, "colo" );
    snprintf( a_network->public_ip,
              sizeof( a_network->public_ip ),
              "%s",
              NULL != public_ip ? public_ip : "" );
    snprintf( a_network->cloudflare_colo,
              sizeof( a_network->cloudflare_colo ),
              "%s",
              NULL != colo ? colo : "" );
    a_network->camera_evidence =
        json_number( a_root, "camera_evidence", &value ) ? (uint32_t)value : 0U;
    a_network->channel = json_number( a_root, "channel", &value ) && value >= 0.0 && value <= 14.0
                             ? (uint8_t)value
                             : 0U;
    parse_ntp( a_root, a_network );
}

/** @brief Replace an identity's state with a compacted summary. */
static void apply_summary( const cJSON *a_root, const history_record_t *a_record )
{
    history_row_t *row = find_or_create( a_record );
    if( NULL == row )
        return;
    row->network = a_record->network;
    apply_check( row, a_record );

    double value = 0.0;
    row->entry.success_count =
        json_number( a_root, "successes", &value ) && value >= 1.0 ? (uint32_t)value : 1U;
    double min_lat = 0.0;
    double max_lat = 0.0;
    double min_lon = 0.0;
    double max_lon = 0.0;
    row->entry.location_valid = false;
    row->entry.location_samples = 0U;
    if( json_number( a_root, "min_lat", &min_lat ) && json_number( a_root, "max_lat", &max_lat ) &&
        json_number( a_root, "min_lon", &min_lon ) && json_number( a_root, "max_lon", &max_lon ) )
    {
        characterization_history_entry_t *entry = &row->entry;
        entry->location_valid = true;
        entry->min_latitude_deg = min_lat;
        entry->max_latitude_deg = max_lat;
        entry->min_longitude_deg = min_lon;
        entry->max_longitude_deg = max_lon;
        entry->location_samples =
            json_number( a_root, "samples", &value ) && value >= 1.0 ? (uint32_t)value : 1U;
        entry->centroid_latitude_deg = ( min_lat + max_lat ) / 2.0;
        entry->centroid_longitude_deg = ( min_lon + max_lon ) / 2.0;
    }
}

/** @brief Apply one journal line; false when it is malformed. */
static bool replay_line( const char *a_line, size_t a_length )
{
    if( !json_depth_safe( a_line, a_length ) )
        return false;
    cJSON *root = cJSON_ParseWithLength( a_line, a_length );
    const char *type = json_text( root, "type" );
    const char *ssid = json_text( root, "ssid" );
    const char *status = json_text( root, "status" );
    history_record_t record = { 0 };
    double value = 0.0;
    bool valid = cJSON_IsObject( root ) && numeric_fields_valid( root ) && NULL != type &&
                 NULL != ssid && strlen( ssid ) < sizeof( record.ssid ) &&
                 parse_mac( json_text( root, "bssid" ), false, record.bssid ) &&
                 json_number( root, "auth_mode", &value );
    if( valid )
    {
        snprintf( record.ssid, sizeof( record.ssid ), "%s", ssid );
        record.auth_mode = (int32_t)value;
        record.identity_id =
            json_number( root, "identity_id", &value ) && value >= 1.0 ? (uint32_t)value : 0U;
        record.utc = json_number( root, "utc", &value ) ? trusted_utc( (int64_t)value ) : 0LL;
        record.rssi_valid = json_number( root, "rssi", &value );
        record.rssi = record.rssi_valid ? (int8_t)value : 0;
        record.status = NULL != status && 0 == strcmp( status, "green" ) ? HISTORY_STATUS_GREEN
                                                                         : HISTORY_STATUS_YELLOW;
        double latitude = 0.0;
        double longitude = 0.0;
        record.location_valid = json_number( root, "lat", &latitude ) &&
                                json_number( root, "lon", &longitude ) &&
                                position_valid( latitude, longitude );
        record.latitude_deg = latitude;
        record.longitude_deg = longitude;
        parse_network( root, &record.network );
        if( 0 == strcmp( type, "characterization" ) )
        {
            record.kind = HISTORY_RECORD_CHARACTERIZATION;
            apply_record( &record );
        }
        else if( 0 == strcmp( type, "location" ) )
        {
            record.kind = HISTORY_RECORD_LOCATION;
            apply_record( &record );
        }
        else if( 0 == strcmp( type, "summary" ) )
            apply_summary( root, &record );
        else
            valid = false;
    }
    cJSON_Delete( root );
    return valid;
}

/** @brief The location record that accompanies a located characterization. */
static void location_for( const history_record_t *a_characterization, history_record_t *a_location )
{
    memset( a_location, 0, sizeof( *a_location ) );
    a_location->kind = HISTORY_RECORD_LOCATION;
    a_location->identity_id = a_characterization->identity_id;
    memcpy( a_location->bssid, a_characterization->bssid, sizeof( a_location->bssid ) );
    memcpy( a_location->ssid, a_characterization->ssid, sizeof( a_location->ssid ) );
    a_location->auth_mode = a_characterization->auth_mode;
    a_location->utc = a_characterization->utc;
    a_location->rssi_valid = a_characterization->rssi_valid;
    a_location->rssi = a_characterization->rssi;
    a_location->location_valid = true;
    a_location->latitude_deg = a_characterization->latitude_deg;
    a_location->longitude_deg = a_characterization->longitude_deg;
}

/**
 * @brief Apply a legacy location point and keep it for the migration, which writes it as a
 *        location record ahead of the summaries.
 */
static void legacy_location( history_record_t *a_record )
{
    apply_record( a_record );
    if( 0U == a_record->identity_id )
        return; /* No identity to place: the old journal had none either. */
    if( !grow( (void **)&migration_points,
               &migration_point_capacity,
               migration_point_count + 1U,
               sizeof( *migration_points ) ) )
    {
        /* Never migrate (and rename the legacy journal) without every point. */
        if( !index_degraded )
            ESP_LOGE( TAG, "no memory for legacy history locations" );
        index_degraded = true;
        return;
    }
    migration_points[ migration_point_count++ ] = *a_record;
}

/** @brief Apply one line of the format 1 journal this firmware wrote before; false if malformed. */
static bool replay_legacy_line( const char *a_line, size_t a_length )
{
    if( !json_depth_safe( a_line, a_length ) )
        return false;
    cJSON *root = cJSON_ParseWithLength( a_line, a_length );
    const char *type = json_text( root, "type" );
    const char *ssid = json_text( root, "ssid" );
    const cJSON *location = cJSON_GetObjectItemCaseSensitive( root, "location" );
    history_record_t record = { 0 };
    double format = 0.0;
    double auth_mode = 0.0;
    bool valid = cJSON_IsObject( root ) && json_number( root, "format", &format ) &&
                 HISTORY_LEGACY_FORMAT == (int)format && NULL != type && NULL != ssid &&
                 strlen( ssid ) < sizeof( record.ssid ) &&
                 parse_mac( json_text( root, "bssid" ), true, record.bssid ) &&
                 json_number( root, "auth_mode", &auth_mode ) && auth_mode >= (double)INT32_MIN &&
                 auth_mode <= (double)INT32_MAX;
    if( valid )
    {
        snprintf( record.ssid, sizeof( record.ssid ), "%s", ssid );
        record.auth_mode = (int32_t)auth_mode;
        double latitude = 0.0;
        double longitude = 0.0;
        record.location_valid = cJSON_IsObject( location ) &&
                                json_number( location, "latitude_deg", &latitude ) &&
                                json_number( location, "longitude_deg", &longitude ) &&
                                position_valid( latitude, longitude );
        record.latitude_deg = latitude;
        record.longitude_deg = longitude;
    }

    if( valid && 0 == strcmp( type, "location" ) )
    {
        /* A backfill for the configuration epoch current when it was written. */
        record.kind = HISTORY_RECORD_LOCATION;
        valid = record.location_valid;
        if( valid )
            legacy_location( &record );
        cJSON_Delete( root );
        return valid;
    }

    const cJSON *network = cJSON_GetObjectItemCaseSensitive( root, "network" );
    double status = 0.0;
    double rssi = 0.0;
    double validated_at = 0.0;
    double gateway = 0.0;
    double netmask = 0.0;
    double dns_main = 0.0;
    double dns_backup = 0.0;
    valid =
        valid && 0 == strcmp( type, "characterization" ) && cJSON_IsObject( network ) &&
        json_number( root, "status", &status ) &&
        ( HISTORY_STATUS_YELLOW == (unsigned)status || HISTORY_STATUS_GREEN == (unsigned)status ) &&
        json_number( root, "rssi_dbm", &rssi ) && rssi >= -128.0 && rssi <= 127.0 &&
        json_number( root, "validated_at", &validated_at ) &&
        json_number( network, "netmask", &netmask ) &&
        json_number( network, "gateway", &gateway ) &&
        json_number( network, "dns_main", &dns_main ) &&
        json_number( network, "dns_backup", &dns_backup ) && gateway >= 0.0 &&
        gateway <= (double)UINT32_MAX && netmask >= 0.0 && netmask <= (double)UINT32_MAX &&
        dns_main >= 0.0 && dns_main <= (double)UINT32_MAX && dns_backup >= 0.0 &&
        dns_backup <= (double)UINT32_MAX;
    if( valid )
    {
        record.kind = HISTORY_RECORD_CHARACTERIZATION;
        record.status = (uint8_t)status;
        record.rssi_valid = true;
        record.rssi = (int8_t)rssi;
        record.utc = validated_at <= HISTORY_UTC_MAX ? trusted_utc( (int64_t)validated_at ) : 0LL;
        record.network.gateway = (uint32_t)gateway;
        record.network.netmask = (uint32_t)netmask;
        record.network.dns_main = (uint32_t)dns_main;
        record.network.dns_backup = (uint32_t)dns_backup;
        const char *public_ip = json_text( network, "public_ip" );
        const char *colo = json_text( network, "cloudflare_colo" );
        snprintf( record.network.public_ip,
                  sizeof( record.network.public_ip ),
                  "%s",
                  NULL != public_ip ? public_ip : "" );
        snprintf( record.network.cloudflare_colo,
                  sizeof( record.network.cloudflare_colo ),
                  "%s",
                  NULL != colo ? colo : "" );
        /* Optional; absent in records written before gateway MAC capture. */
        record.network.gateway_mac_valid =
            parse_mac( json_text( network, "gateway_mac" ), true, record.network.gateway_mac );
        apply_record( &record );
        if( record.location_valid && 0U != record.identity_id )
        {
            /* The point this check was made at becomes a location record of its identity. */
            history_record_t point;
            location_for( &record, &point );
            legacy_location( &point );
        }
    }
    cJSON_Delete( root );
    return valid;
}

/* --- Opening and replay ----------------------------------------------------------------------- */

static void reset_index( void )
{
    row_count = 0U;
    next_identity_id = 0U;
    validated_counter = 0U;
    index_degraded = false;
}

/** @brief Drop the journal (card removed or unreadable); pending records are applied again
 *         after the next replay. */
static void close_journal( const char *a_why )
{
    if( HISTORY_STATE_CLOSED != state )
        ESP_LOGW( TAG, "history journal closed: %s", a_why );
    if( NULL != replay_file )
        fclose( replay_file );
    replay_file = NULL;
    if( NULL != compact_rows )
        (void)memory_free( MEMORY_OWNER_CHARACTERIZATION, compact_rows );
    compact_rows = NULL;
    compact_count = 0U;
    for( size_t index = 0U; index < pending_count; ++index )
        pending[ index ].applied = false;
    reset_index();
    segment_count = 0U;
    compaction_requested = false;
    legacy_present = false;
    migration_point_count = 0U;
    state = HISTORY_STATE_CLOSED;
    open_retry_at_us = esp_timer_get_time() + HISTORY_OPEN_RETRY_INTERVAL_US;
}

static esp_err_t journal_open( void )
{
    open_retry_at_us = esp_timer_get_time() + HISTORY_OPEN_RETRY_INTERVAL_US;
    if( NULL == line_buffer )
        line_buffer = memory_calloc( MEMORY_OWNER_CHARACTERIZATION, HISTORY_LINE_MAX + 2U, 1U );
    if( NULL == line_buffer )
        return ESP_ERR_NO_MEM;
    if( !make_directory( HISTORY_PARENT_DIRECTORY ) || !make_directory( HISTORY_DIRECTORY ) )
    {
        ESP_LOGE( TAG, "cannot create %s: errno=%d", HISTORY_DIRECTORY, errno );
        return ESP_FAIL;
    }

    DIR *directory = opendir( HISTORY_DIRECTORY );
    if( NULL == directory )
    {
        ESP_LOGE( TAG, "cannot list %s: errno=%d", HISTORY_DIRECTORY, errno );
        return ESP_FAIL;
    }
    segment_count = 0U;
    next_segment_number = 1U;
    replay_total_bytes = 0U;
    char path[ HISTORY_PATH_MAX ];
    for( struct dirent *entry = readdir( directory ); NULL != entry; entry = readdir( directory ) )
    {
        uint32_t number = 0U;
        struct stat info;
        if( !parse_segment_name( entry->d_name, &number ) )
            continue;
        segment_path( number, path, sizeof( path ) );
        if( 0 != stat( path, &info ) || info.st_size < 0 )
            continue;
        note_segment( number, (uint32_t)info.st_size );
        replay_total_bytes += (uint64_t)info.st_size;
    }
    closedir( directory );

    struct stat legacy;
    legacy_present = 0 == stat( HISTORY_LEGACY_PATH, &legacy ) && S_ISREG( legacy.st_mode );
    if( legacy_present && legacy.st_size > 0 )
        replay_total_bytes += (uint64_t)legacy.st_size;

    reset_index();
    migration_point_count = 0U;
    replay_file = NULL;
    replay_in_legacy = false;
    replay_legacy_done = !legacy_present;
    replay_next_segment = 0U;
    replay_newest = false;
    replay_read_bytes = 0U;
    bad_lines = 0U;
    legacy_bad_lines = 0U;
    torn_lines = 0U;
    roll_segment = false;
    retention_warned = false;
    compaction_requested = false;
    state = HISTORY_STATE_REPLAYING;
    ESP_LOGI( TAG,
              "replaying %u segment(s), %" PRIu64 " bytes%s",
              (unsigned)segment_count,
              replay_total_bytes,
              legacy_present ? " and the legacy journal" : "" );
    return ESP_OK;
}

/** @brief Open the next replay source; false when every source was read. */
static bool replay_open_next( void )
{
    char path[ HISTORY_PATH_MAX ];
    while( true )
    {
        if( !replay_legacy_done )
        {
            /* The legacy journal comes first so a repeated migration assigns the same IDs. */
            replay_legacy_done = true;
            replay_in_legacy = true;
            replay_newest = false;
            replay_file = fopen( HISTORY_LEGACY_PATH, "r" );
            if( NULL != replay_file )
                return true;
            ESP_LOGW( TAG, "cannot open %s: errno=%d", HISTORY_LEGACY_PATH, errno );
            legacy_present = false;
            continue;
        }
        if( replay_next_segment >= segment_count )
            return false;
        replay_in_legacy = false;
        replay_newest = replay_next_segment + 1U == segment_count;
        segment_path( segments[ replay_next_segment++ ].number, path, sizeof( path ) );
        replay_file = fopen( path, "r" );
        if( NULL != replay_file )
            return true;
        if( ENOENT != errno )
        {
            ESP_LOGE( TAG, "cannot open %s: errno=%d", path, errno );
            close_journal( "segment unreadable" );
            return true; /* Not finished: the journal is closed and retried. */
        }
    }
}

static void count_bad_line( void )
{
    if( replay_in_legacy )
        ++legacy_bad_lines;
    else
        ++bad_lines;
}

static void finish_replay( void )
{
    state = HISTORY_STATE_READY;
    for( size_t index = 0U; index < pending_count; ++index )
        if( !pending[ index ].applied )
            apply_record( &pending[ index ] );
    next_flush_us = 0LL;
    if( 0U != bad_lines || 0U != legacy_bad_lines )
        ESP_LOGW( TAG,
                  "skipped %" PRIu32 " malformed history line(s) (%" PRIu32 " legacy)",
                  bad_lines + legacy_bad_lines,
                  legacy_bad_lines );
    if( 0U != torn_lines )
        ESP_LOGW( TAG, "ignored %" PRIu32 " interrupted history line(s)", torn_lines );
    ESP_LOGI( TAG,
              "history ready: %u identities, %u segment(s), %" PRIu64 " bytes",
              (unsigned)row_count,
              (unsigned)segment_count,
              replay_read_bytes );
    if( legacy_present )
    {
        ESP_LOGI( TAG, "migrating %s to %s", HISTORY_LEGACY_PATH, HISTORY_DIRECTORY );
        compaction_requested = true;
    }
    else if( replay_read_bytes > HISTORY_COMPACT_BYTES )
        compaction_requested = true;
}

static void replay_step( void )
{
    const int64_t started = esp_timer_get_time();
    for( unsigned step = 0U; step < HISTORY_REPLAY_LINES_PER_POLL; ++step )
    {
        if( NULL == replay_file )
        {
            if( !replay_open_next() )
            {
                finish_replay();
                return;
            }
            if( HISTORY_STATE_REPLAYING != state )
                return;
        }

        if( NULL == fgets( line_buffer, (int)( HISTORY_LINE_MAX + 2U ), replay_file ) )
        {
            const bool failed = 0 != ferror( replay_file );
            fclose( replay_file );
            replay_file = NULL;
            if( failed )
            {
                close_journal( "read failed" );
                return;
            }
            continue;
        }

        size_t length = strlen( line_buffer );
        replay_read_bytes += length;
        if( 0U == length )
            continue;
        if( '\n' != line_buffer[ length - 1U ] )
        {
            int character = fgetc( replay_file );
            if( EOF == character )
            {
                /* An unterminated tail: a write was interrupted. Never append after it. */
                if( !replay_in_legacy )
                {
                    ++torn_lines;
                    if( replay_newest )
                        roll_segment = true;
                }
                continue;
            }
            /* Overlong: drop the rest of it. */
            ++replay_read_bytes;
            while( '\n' != character && EOF != character )
            {
                character = fgetc( replay_file );
                ++replay_read_bytes;
            }
            count_bad_line();
            continue;
        }

        line_buffer[ --length ] = '\0';
        if( 0U < length && '\r' == line_buffer[ length - 1U ] )
            line_buffer[ --length ] = '\0';
        if( 0U == length )
            continue;
        const bool valid = replay_in_legacy ? replay_legacy_line( line_buffer, length )
                                            : replay_line( line_buffer, length );
        if( !valid )
            count_bad_line();
        if( esp_timer_get_time() - started > HISTORY_POLL_BUDGET_US )
            return;
    }
}

/* --- Writing ---------------------------------------------------------------------------------- */

static bool compaction_allowed( void )
{
    return HISTORY_STATE_READY == state && 0U == bad_lines && !index_degraded &&
           esp_timer_get_time() >= compaction_retry_at_us;
}

/**
 * @brief Queue records that belong together (a characterization and its location) as a whole.
 * @details A location record without an identity ID resolves to the most recently validated
 *          identity when applied: the characterization queued just before it.
 */
static esp_err_t queue_records( history_record_t *a_records, size_t a_count )
{
    /* Reserve journal room before changing the index, so nothing visible is unreplayable. */
    if( pending_count + a_count > HISTORY_PENDING_MAX ||
        !grow( (void **)&pending, &pending_capacity, pending_count + a_count, sizeof( *pending ) ) )
    {
        ESP_LOGW( TAG, "history record not queued: %u waiting", (unsigned)pending_count );
        return ESP_ERR_NO_MEM;
    }
    for( size_t index = 0U; index < a_count; ++index )
    {
        a_records[ index ].applied = false;
        if( HISTORY_STATE_READY == state || HISTORY_STATE_COMPACTING == state )
        {
            if( 0U < index && HISTORY_RECORD_LOCATION == a_records[ index ].kind &&
                0U == a_records[ index ].identity_id )
                a_records[ index ].identity_id = a_records[ index - 1U ].identity_id;
            apply_record( &a_records[ index ] );
        }
        pending[ pending_count++ ] = a_records[ index ];
    }
    return ESP_OK;
}

/**
 * @brief Segment for the next append.
 * @details Retention never deletes history that was not compacted: with every segment in use
 *          the newest one grows past its size (or, after an interrupted write, one more is
 *          opened) and compaction follows as soon as the records are written.
 */
static uint32_t append_segment( void )
{
    const history_segment_t *newest = 0U < segment_count ? &segments[ segment_count - 1U ] : NULL;
    if( NULL != newest && !roll_segment && newest->bytes < HISTORY_SEGMENT_BYTES )
        return newest->number;
    if( segment_count >= HISTORY_MAX_SEGMENTS )
    {
        if( compaction_allowed() )
        {
            compaction_requested = true;
            if( NULL != newest && !roll_segment )
                return newest->number;
            return next_segment_number;
        }
        if( !retention_warned )
            ESP_LOGW(
                TAG, "history exceeds %u segments and cannot be compacted", HISTORY_MAX_SEGMENTS );
        retention_warned = true;
    }
    return next_segment_number;
}

/**
 * @brief Append records to one segment and make them durable.
 * @param a_kept Receives how many leading records reached the card, also after a failure.
 */
static esp_err_t append_lines( uint32_t a_number,
                               const history_record_t *a_records,
                               const history_row_t *a_rows,
                               size_t a_count,
                               size_t *a_kept )
{
    char path[ HISTORY_PATH_MAX ];
    segment_path( a_number, path, sizeof( path ) );
    *a_kept = 0U;
    struct stat info;
    const uint32_t before =
        0 == stat( path, &info ) && info.st_size > 0 ? (uint32_t)info.st_size : 0U;
    FILE *file = fopen( path, "a" );
    if( NULL == file )
    {
        ESP_LOGW( TAG, "cannot append %s: errno=%d", path, errno );
        return ESP_FAIL;
    }
    bool ok = true;
    for( size_t index = 0U; ok && index < a_count; ++index )
    {
        const int length = NULL != a_records
                               ? format_record( &a_records[ index ], line_buffer, HISTORY_LINE_MAX )
                               : format_summary( &a_rows[ index ], line_buffer, HISTORY_LINE_MAX );
        if( length < 0 )
        {
            ESP_LOGW( TAG, "history record too long; dropped" );
            continue;
        }
        line_buffer[ length ] = '\n';
        ok = (size_t)length + 1U == fwrite( line_buffer, 1U, (size_t)length + 1U, file );
    }
    ok = ok && 0 == fflush( file ) && 0 == fsync( fileno( file ) );
    if( 0 != fclose( file ) )
        ok = false;

    const bool sized = 0 == stat( path, &info ) && info.st_size >= 0;
    if( sized )
        note_segment( a_number, (uint32_t)info.st_size );
    if( ok )
    {
        *a_kept = a_count;
        return ESP_OK;
    }
    if( sized )
    {
        /* Whole lines that reached the card are not written again. */
        const uint64_t written =
            (uint64_t)info.st_size > before ? (uint64_t)info.st_size - before : 0U;
        uint64_t covered = 0U;
        for( size_t index = 0U; index < a_count; ++index )
        {
            const int length =
                NULL != a_records
                    ? format_record( &a_records[ index ], line_buffer, HISTORY_LINE_MAX )
                    : format_summary( &a_rows[ index ], line_buffer, HISTORY_LINE_MAX );
            covered += length < 0 ? 0U : (uint64_t)length + 1U;
            if( covered > written )
                break;
            *a_kept = index + 1U;
        }
    }
    ESP_LOGW( TAG, "history write to %s failed: errno=%d", path, errno );
    return ESP_FAIL;
}

static void flush_pending( void )
{
    const int64_t now = esp_timer_get_time();
    if( 0U == pending_count || now < next_flush_us )
        return;
    next_flush_us = now + HISTORY_FLUSH_INTERVAL_US;
    const uint32_t number = append_segment();
    size_t kept = 0U;
    const esp_err_t result = append_lines( number, pending, NULL, pending_count, &kept );
    if( kept > 0U )
    {
        memmove( pending, &pending[ kept ], ( pending_count - kept ) * sizeof( *pending ) );
        pending_count -= kept;
    }
    if( ESP_OK == result )
    {
        if( write_failed )
            ESP_LOGI( TAG, "history journal writable again" );
        write_failed = false;
        roll_segment = false;
        return;
    }
    /* The segment may end in a partial line now: later lines go to a fresh one. */
    write_failed = true;
    roll_segment = true;
}

/* --- Compaction ------------------------------------------------------------------------------- */

static int compare_validated_order( const void *a_left, const void *a_right )
{
    const uint32_t left = ( (const history_row_t *)a_left )->validated_order;
    const uint32_t right = ( (const history_row_t *)a_right )->validated_order;
    return left == right ? 0 : ( left < right ? -1 : 1 );
}

/** @brief Snapshot the index; requires every record to be in the journal already. */
static void compaction_begin( void )
{
    compaction_requested = false;
    if( !compaction_allowed() || 0U != pending_count || write_failed )
        return;
    compact_count = 0U;
    for( size_t index = 0U; index < row_count; ++index )
        if( 0U != rows[ index ].entry.success_count )
            ++compact_count;
    compact_rows = memory_calloc(
        MEMORY_OWNER_CHARACTERIZATION, 0U == compact_count ? 1U : compact_count, sizeof( *rows ) );
    if( NULL == compact_rows )
    {
        ESP_LOGW( TAG, "history compaction postponed: no memory" );
        compaction_retry_at_us = esp_timer_get_time() + HISTORY_COMPACT_RETRY_INTERVAL_US;
        return;
    }
    size_t copied = 0U;
    for( size_t index = 0U; index < row_count; ++index )
        if( 0U != rows[ index ].entry.success_count )
            compact_rows[ copied++ ] = rows[ index ];
    /* Summaries replay in validation order, so "most recent" survives the rewrite. */
    qsort( compact_rows, compact_count, sizeof( *compact_rows ), compare_validated_order );
    compact_old_last = 0U < segment_count ? segments[ segment_count - 1U ].number : 0U;
    compact_output = 0U;
    compact_cursor = 0U;
    compact_point_cursor = 0U;
    compact_delete_index = 0U;
    compact_phase = HISTORY_COMPACT_WRITING;
    state = HISTORY_STATE_COMPACTING;
    ESP_LOGI( TAG,
              "history compaction: %u identities from %u segment(s)",
              (unsigned)compact_count,
              (unsigned)segment_count );
}

static void compaction_finish( bool a_committed )
{
    (void)memory_free( MEMORY_OWNER_CHARACTERIZATION, compact_rows );
    compact_rows = NULL;
    compact_count = 0U;
    state = HISTORY_STATE_READY;
    next_flush_us = 0LL;
    if( !a_committed )
    {
        /* Remove what was written; the old segments still hold everything. */
        char path[ HISTORY_PATH_MAX ];
        for( size_t index = segment_count; index > 0U; --index )
        {
            const uint32_t number = segments[ index - 1U ].number;
            if( number <= compact_old_last )
                break;
            segment_path( number, path, sizeof( path ) );
            if( 0 == unlink( path ) || ENOENT == errno )
                forget_segment( number );
        }
        roll_segment = true;
        compaction_retry_at_us = esp_timer_get_time() + HISTORY_COMPACT_RETRY_INTERVAL_US;
        ESP_LOGW( TAG, "history compaction abandoned" );
        return;
    }
    retention_warned = false;
    roll_segment = false;
    if( legacy_present )
    {
        (void)unlink( HISTORY_LEGACY_DONE_PATH );
        if( 0 == rename( HISTORY_LEGACY_PATH, HISTORY_LEGACY_DONE_PATH ) )
        {
            legacy_present = false;
            legacy_bad_lines = 0U;
            ESP_LOGI( TAG,
                      "legacy history migrated with %u location(s); kept as %s",
                      (unsigned)migration_point_count,
                      HISTORY_LEGACY_DONE_PATH );
            (void)memory_free( MEMORY_OWNER_CHARACTERIZATION, migration_points );
            migration_points = NULL;
            migration_point_count = 0U;
            migration_point_capacity = 0U;
        }
        else
            ESP_LOGE( TAG,
                      "cannot rename %s: errno=%d; migrating again later",
                      HISTORY_LEGACY_PATH,
                      errno );
    }
    ESP_LOGI( TAG,
              "history compaction committed: %u segment(s), %" PRIu64 " bytes",
              (unsigned)segment_count,
              characterization_history_bytes() );
}

static void compaction_step( void )
{
    const int64_t started = esp_timer_get_time();
    if( HISTORY_COMPACT_WRITING == compact_phase )
    {
        /* A migration first writes the legacy journal's located points as location records
           (RFScoutWeb places hotspots from them), then the summaries, which replay last and
           so fix every identity's bounds and sample count. */
        const size_t points = legacy_present ? migration_point_count : 0U;
        const bool writing_points = compact_point_cursor < points;
        if( !writing_points && compact_cursor >= compact_count )
        {
            compact_phase = HISTORY_COMPACT_DELETING;
            return;
        }
        const history_segment_t *output =
            0U != compact_output ? find_segment( compact_output ) : NULL;
        if( 0U == compact_output || ( NULL != output && output->bytes >= HISTORY_SEGMENT_BYTES ) )
            compact_output = next_segment_number;
        size_t chunk =
            writing_points ? points - compact_point_cursor : compact_count - compact_cursor;
        if( chunk > HISTORY_COMPACT_ENTRIES_PER_POLL )
            chunk = HISTORY_COMPACT_ENTRIES_PER_POLL;
        size_t kept = 0U;
        const esp_err_t result =
            writing_points
                ? append_lines( compact_output,
                                &migration_points[ compact_point_cursor ],
                                NULL,
                                chunk,
                                &kept )
                : append_lines(
                      compact_output, NULL, &compact_rows[ compact_cursor ], chunk, &kept );
        if( ESP_OK != result )
        {
            compaction_finish( false );
            return;
        }
        if( writing_points )
            compact_point_cursor += chunk;
        else
            compact_cursor += chunk;
        return;
    }

    /* Every summary is durable: the old segments can go. */
    char path[ HISTORY_PATH_MAX ];
    for( unsigned deleted = 0U; deleted < HISTORY_DELETES_PER_POLL; ++deleted )
    {
        if( compact_delete_index >= segment_count ||
            segments[ compact_delete_index ].number > compact_old_last )
        {
            compaction_finish( true );
            return;
        }
        const uint32_t number = segments[ compact_delete_index ].number;
        segment_path( number, path, sizeof( path ) );
        if( 0 == unlink( path ) || ENOENT == errno )
            forget_segment( number );
        else
        {
            /* Harmless: it replays before the summaries, which supersede it. */
            ESP_LOGW( TAG, "cannot delete %s: errno=%d", path, errno );
            ++compact_delete_index;
        }
        if( esp_timer_get_time() - started > HISTORY_POLL_BUDGET_US )
            return;
    }
}

/* --- Serial control --------------------------------------------------------------------------- */

#if CONFIG_HOTSPOTTER_SERIAL_CONTROL
static const char *state_text( void )
{
    switch( state )
    {
        case HISTORY_STATE_REPLAYING:
            return "replaying";
        case HISTORY_STATE_READY:
            return "ready";
        case HISTORY_STATE_COMPACTING:
            return "compacting";
        case HISTORY_STATE_CLOSED:
        default:
            return "closed";
    }
}

static void history_command( int a_argc, char *const a_argv[] )
{
    if( a_argc > 1 && 0 == strcmp( a_argv[ 1 ], "compact" ) )
    {
        const esp_err_t result = characterization_history_compact();
        serial_control_reply( "history compact %s",
                              ESP_OK == result ? "started" : esp_err_to_name( result ) );
        return;
    }
    if( a_argc > 1 )
    {
        serial_control_reply( "history: usage history [compact]" );
        return;
    }
    serial_control_reply( "history state=%s ready=%d percent=%u bad=%" PRIu32 " legacy_bad=%" PRIu32
                          " torn=%" PRIu32 " identities=%u bytes=%" PRIu64
                          " segments=%u pending=%u write_failed=%d migrating=%d",
                          state_text(),
                          characterization_history_ready() ? 1 : 0,
                          (unsigned)characterization_history_replay_percent(),
                          bad_lines,
                          legacy_bad_lines,
                          torn_lines,
                          (unsigned)row_count,
                          characterization_history_bytes(),
                          (unsigned)segment_count,
                          (unsigned)pending_count,
                          write_failed ? 1 : 0,
                          legacy_present ? 1 : 0 );
}
#endif

/* --- Public ----------------------------------------------------------------------------------- */

esp_err_t characterization_history_init( void )
{
    if( initialized )
        return ESP_OK;

    initialized = true;
    state = HISTORY_STATE_CLOSED;
    open_retry_at_us = 0LL;
    compaction_retry_at_us = 0LL;
#if CONFIG_HOTSPOTTER_SERIAL_CONTROL
    (void)serial_control_register( "history", "history [compact]", history_command );
#endif
    if( !storage_is_available() )
        return ESP_OK;
    return journal_open();
}

void characterization_history_poll( void )
{
    if( !initialized )
        return;
    if( !storage_is_available() )
    {
        if( HISTORY_STATE_CLOSED != state )
            close_journal( "card removed" );
        return;
    }
    switch( state )
    {
        case HISTORY_STATE_CLOSED:
            if( esp_timer_get_time() >= open_retry_at_us )
                (void)journal_open();
            break;
        case HISTORY_STATE_REPLAYING:
            replay_step();
            break;
        case HISTORY_STATE_COMPACTING:
            compaction_step();
            break;
        case HISTORY_STATE_READY:
            flush_pending();
            if( compaction_requested && 0U == pending_count && !write_failed )
                compaction_begin();
            else if( !legacy_present && esp_timer_get_time() >= legacy_check_at_us )
            {
                legacy_check_at_us = esp_timer_get_time() + HISTORY_LEGACY_CHECK_INTERVAL_US;
                struct stat info;
                if( 0 == stat( HISTORY_LEGACY_PATH, &info ) && S_ISREG( info.st_mode ) )
                {
                    /* Replay again with it, so it is migrated like at boot. */
                    close_journal( "legacy history appeared" );
                    open_retry_at_us = 0LL;
                }
            }
            break;
        default:
            break;
    }
}

bool characterization_history_is_available( void )
{
    return HISTORY_STATE_CLOSED != state && storage_is_available();
}

bool characterization_history_ready( void )
{
    return HISTORY_STATE_READY == state || HISTORY_STATE_COMPACTING == state;
}

uint8_t characterization_history_replay_percent( void )
{
    if( HISTORY_STATE_REPLAYING != state )
        return 100U;
    if( 0U == replay_total_bytes )
        return 0U;
    const uint64_t percent = replay_read_bytes * 100U / replay_total_bytes;
    return percent > 99U ? 99U : (uint8_t)percent;
}

uint32_t characterization_history_bad_lines( void )
{
    return bad_lines + legacy_bad_lines;
}

bool characterization_history_write_pending( void )
{
    return 0U < pending_count && ( write_failed || HISTORY_STATE_CLOSED == state );
}

esp_err_t characterization_history_compact( void )
{
    if( HISTORY_STATE_READY != state || 0U != bad_lines || index_degraded )
        return ESP_ERR_INVALID_STATE;
    compaction_retry_at_us = 0LL;
    compaction_requested = true;
    next_flush_us = 0LL;
    return ESP_OK;
}

uint64_t characterization_history_bytes( void )
{
    uint64_t bytes = 0U;
    for( size_t index = 0U; index < segment_count; ++index )
        bytes += segments[ index ].bytes;
    return bytes;
}

esp_err_t characterization_history_load( const uint8_t a_bssid[ 6 ],
                                         const char *a_ssid,
                                         wifi_auth_mode_t a_auth_mode,
                                         characterization_history_snapshot_t *a_snapshot )
{
    if( NULL == a_bssid || NULL == a_ssid || NULL == a_snapshot )
        return ESP_ERR_INVALID_ARG;
    memset( a_snapshot, 0, sizeof( *a_snapshot ) );
    if( !characterization_history_ready() )
        return ESP_ERR_INVALID_STATE;

    const history_row_t *row = resolve_row( a_bssid, a_ssid, (int32_t)a_auth_mode );
    if( NULL == row )
        return ESP_ERR_NOT_FOUND;

    a_snapshot->found = true;
    a_snapshot->status = row->entry.status;
    a_snapshot->validated_at = row->entry.validated_at;
    a_snapshot->evidence = row->entry.evidence;
    return ESP_OK;
}

esp_err_t characterization_history_record( const uint8_t a_bssid[ 6 ],
                                           const char *a_ssid,
                                           wifi_auth_mode_t a_auth_mode,
                                           uint8_t a_status,
                                           int8_t a_rssi_dbm,
                                           const characterization_network_config_t *a_network,
                                           int64_t a_validated_at,
                                           bool a_location_valid,
                                           double a_latitude_deg,
                                           double a_longitude_deg )
{
    if( NULL == a_bssid || NULL == a_ssid || '\0' == a_ssid[ 0 ] || NULL == a_network )
        return ESP_ERR_INVALID_ARG;
    if( HISTORY_STATUS_YELLOW != a_status && HISTORY_STATUS_GREEN != a_status )
        return ESP_ERR_INVALID_ARG;
    if( HISTORY_STATE_CLOSED == state )
        return ESP_ERR_INVALID_STATE;

    history_record_t record;
    memset( &record, 0, sizeof( record ) );
    record.kind = HISTORY_RECORD_CHARACTERIZATION;
    memcpy( record.bssid, a_bssid, sizeof( record.bssid ) );
    snprintf( record.ssid, sizeof( record.ssid ), "%s", a_ssid );
    record.auth_mode = (int32_t)a_auth_mode;
    record.utc = trusted_utc( a_validated_at );
    record.rssi_valid = true;
    record.rssi = a_rssi_dbm;
    record.status = a_status;
    record.network = *a_network;
    /* Client addresses are never journaled. */
    record.network.client_ip = 0U;
    record.network.dns_fallback = 0U;
    if( record.network.channel > 14U )
        record.network.channel = 0U;
    record.location_valid = a_location_valid && position_valid( a_latitude_deg, a_longitude_deg );
    record.latitude_deg = a_latitude_deg;
    record.longitude_deg = a_longitude_deg;
    if( !record.location_valid )
        return queue_records( &record, 1U );

    /* RFScoutWeb places hotspots only from location records: one follows at the same point. */
    history_record_t records[ 2 ];
    records[ 0 ] = record;
    location_for( &records[ 0 ], &records[ 1 ] );
    return queue_records( records, 2U );
}

esp_err_t characterization_history_observe( const uint8_t a_bssid[ 6 ],
                                            const char *a_ssid,
                                            wifi_auth_mode_t a_auth_mode,
                                            double a_latitude_deg,
                                            double a_longitude_deg )
{
    if( NULL == a_bssid || NULL == a_ssid || '\0' == a_ssid[ 0 ] ||
        !position_valid( a_latitude_deg, a_longitude_deg ) )
        return ESP_ERR_INVALID_ARG;
    if( !characterization_history_ready() )
        return ESP_ERR_INVALID_STATE;

    history_row_t *row = resolve_row( a_bssid, a_ssid, (int32_t)a_auth_mode );
    if( NULL == row )
        return ESP_ERR_NOT_FOUND;
    if( row->gate_valid && distance_m( row->gate_latitude_deg,
                                       row->gate_longitude_deg,
                                       a_latitude_deg,
                                       a_longitude_deg ) < HISTORY_LOCATION_MOVE_M )
        return ESP_OK;

    history_record_t record;
    memset( &record, 0, sizeof( record ) );
    record.kind = HISTORY_RECORD_LOCATION;
    record.identity_id = row->entry.identity_id;
    memcpy( record.bssid, a_bssid, sizeof( record.bssid ) );
    snprintf( record.ssid, sizeof( record.ssid ), "%s", a_ssid );
    record.auth_mode = (int32_t)a_auth_mode;
    time_t now = 0;
    record.utc = time_service_get( &now ) ? trusted_utc( (int64_t)now ) : 0LL;
    record.location_valid = true;
    record.latitude_deg = a_latitude_deg;
    record.longitude_deg = a_longitude_deg;
    return queue_records( &record, 1U );
}

static int compare_entries( const void *a_left, const void *a_right )
{
    const characterization_history_entry_t *left = a_left;
    const characterization_history_entry_t *right = a_right;
    if( left->status != right->status )
        return left->status > right->status ? -1 : 1;
    if( left->validated_at != right->validated_at )
        return left->validated_at > right->validated_at ? -1 : 1;
    const int bssid = memcmp( left->bssid, right->bssid, sizeof( left->bssid ) );
    if( 0 != bssid )
        return bssid;
    return left->identity_id == right->identity_id
               ? 0
               : ( left->identity_id < right->identity_id ? -1 : 1 );
}

esp_err_t characterization_history_list( characterization_history_entry_t *a_entries,
                                         size_t a_capacity,
                                         size_t *a_count )
{
    if( NULL == a_entries || 0U == a_capacity || NULL == a_count )
        return ESP_ERR_INVALID_ARG;

    *a_count = 0U;
    if( !characterization_history_ready() )
        return ESP_ERR_INVALID_STATE;

    for( size_t index = 0U; index < row_count && *a_count < a_capacity; ++index )
    {
        if( 0U == rows[ index ].entry.success_count )
            continue;
        a_entries[ *a_count ] = rows[ index ].entry;
        ++( *a_count );
    }
    qsort( a_entries, *a_count, sizeof( *a_entries ), compare_entries );
    return ESP_OK;
}

esp_err_t characterization_history_detail( const uint8_t a_bssid[ 6 ],
                                           const char *a_ssid,
                                           wifi_auth_mode_t a_auth_mode,
                                           characterization_history_entry_t *a_entry,
                                           characterization_network_config_t *a_network )
{
    if( NULL == a_bssid || NULL == a_ssid || NULL == a_entry || NULL == a_network )
        return ESP_ERR_INVALID_ARG;
    if( !characterization_history_ready() )
        return ESP_ERR_INVALID_STATE;

    const history_row_t *row = resolve_row( a_bssid, a_ssid, (int32_t)a_auth_mode );
    if( NULL == row )
        return ESP_ERR_NOT_FOUND;

    *a_entry = row->entry;
    *a_network = row->network;
    return ESP_OK;
}
