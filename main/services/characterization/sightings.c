/**
    sightings.c : Journal of eligible access-point sightings
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "sightings.h"

#include "services/gps/gps.h"
#include "services/storage/storage.h"
#include "services/time/time_service.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define SIGHTINGS_TRACKED 256U
#define SIGHTINGS_PENDING 48U
#define SIGHTINGS_SEGMENT_BYTES ( 256U * 1024U )
#define SIGHTINGS_MAX_SEGMENTS 32U
#define SIGHTINGS_MOVE_METERS 50.0
#define SIGHTINGS_FLUSH_US 1000000LL
#define SIGHTINGS_FRESH_MS 3000U

typedef struct
{
    uint8_t bssid[ 6 ];
    bool location_valid;
    double latitude;
    double longitude;
    int64_t used_us;
} sighting_gate_t;

typedef struct
{
    uint8_t bssid[ 6 ];
    char ssid[ 33 ];
    int32_t auth_mode;
    int8_t rssi;
    uint8_t channel;
    int64_t utc;
    bool location_valid;
    double latitude;
    double longitude;
} sighting_t;

static const char *TAG = "sightings";
static sighting_gate_t *gates;
static size_t gate_count;
static sighting_t *pending;
static size_t pending_count;
static int64_t flushed_us;
static uint32_t segment;
static bool segment_known;

static double moved_m( const sighting_gate_t *a_gate, double a_latitude, double a_longitude )
{
    const double latitude_m = ( a_latitude - a_gate->latitude ) * 111320.0;
    const double longitude_m =
        ( a_longitude - a_gate->longitude ) * 111320.0 * cos( a_latitude * 0.017453292519943295 );
    return sqrt( latitude_m * latitude_m + longitude_m * longitude_m );
}

esp_err_t sightings_init( void )
{
    gates = heap_caps_calloc(
        SIGHTINGS_TRACKED, sizeof( *gates ), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
    pending = heap_caps_calloc(
        SIGHTINGS_PENDING, sizeof( *pending ), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
    return NULL != gates && NULL != pending ? ESP_OK : ESP_ERR_NO_MEM;
}

void sightings_observe( const uint8_t a_bssid[ 6 ],
                        const char *a_ssid,
                        wifi_auth_mode_t a_auth_mode,
                        int8_t a_rssi_dbm,
                        uint8_t a_channel )
{
    if( NULL == gates || NULL == pending || NULL == a_bssid || pending_count >= SIGHTINGS_PENDING )
        return;
    time_t utc = 0;
    if( !time_service_get( &utc ) )
        return;
    gps_snapshot_t gps = { 0 };
    const bool fix =
        gps_snapshot_get( &gps ) && gps.location_valid && gps.location_age_ms <= SIGHTINGS_FRESH_MS;

    sighting_gate_t *gate = NULL;
    for( size_t index = 0U; index < gate_count; ++index )
    {
        if( 0 == memcmp( gates[ index ].bssid, a_bssid, 6U ) )
        {
            gate = &gates[ index ];
            break;
        }
    }
    const int64_t now = esp_timer_get_time();
    if( NULL != gate )
    {
        /* Without a fix nothing new is learned; with one, only after real movement. */
        if( !fix || ( gate->location_valid && moved_m( gate, gps.latitude_deg, gps.longitude_deg ) <
                                                  SIGHTINGS_MOVE_METERS ) )
            return;
    }
    else
    {
        if( gate_count < SIGHTINGS_TRACKED )
            gate = &gates[ gate_count++ ];
        else
        {
            /* Replace the least recently used gate. */
            gate = &gates[ 0 ];
            for( size_t index = 1U; index < gate_count; ++index )
                if( gates[ index ].used_us < gate->used_us )
                    gate = &gates[ index ];
        }
        memset( gate, 0, sizeof( *gate ) );
        memcpy( gate->bssid, a_bssid, 6U );
    }
    gate->used_us = now;
    gate->location_valid = fix;
    gate->latitude = gps.latitude_deg;
    gate->longitude = gps.longitude_deg;

    sighting_t *record = &pending[ pending_count++ ];
    memset( record, 0, sizeof( *record ) );
    memcpy( record->bssid, a_bssid, 6U );
    snprintf( record->ssid, sizeof( record->ssid ), "%s", NULL != a_ssid ? a_ssid : "" );
    record->auth_mode = (int32_t)a_auth_mode;
    record->rssi = a_rssi_dbm;
    record->channel = a_channel;
    record->utc = (int64_t)utc;
    record->location_valid = fix;
    record->latitude = gps.latitude_deg;
    record->longitude = gps.longitude_deg;
}

static void json_string( FILE *a_file, const char *a_text )
{
    fputc( '"', a_file );
    for( const unsigned char *cursor = (const unsigned char *)a_text; '\0' != *cursor; ++cursor )
    {
        if( '"' == *cursor || '\\' == *cursor )
            fprintf( a_file, "\\%c", *cursor );
        else if( *cursor < 0x20U )
            fprintf( a_file, "\\u%04x", *cursor );
        else
            fputc( *cursor, a_file );
    }
    fputc( '"', a_file );
}

static void segment_path( uint32_t a_segment, char *a_path, size_t a_capacity )
{
    snprintf( a_path, a_capacity, SIGHTINGS_DIRECTORY "/sightings-%08" PRIu32 ".jsonl", a_segment );
}

static void find_segment( void )
{
    uint32_t newest = 0U;
    uint32_t oldest = UINT32_MAX;
    size_t count = 0U;
    DIR *directory = opendir( SIGHTINGS_DIRECTORY );
    if( NULL != directory )
    {
        struct dirent *entry = NULL;
        while( NULL != ( entry = readdir( directory ) ) )
        {
            unsigned long number = 0UL;
            if( 1 == sscanf( entry->d_name, "sightings-%8lu.jsonl", &number ) )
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
    /* Retention: keep the newest segments only. */
    while( count > SIGHTINGS_MAX_SEGMENTS && oldest < newest )
    {
        char path[ 80 ];
        segment_path( oldest++, path, sizeof( path ) );
        if( 0 == unlink( path ) )
            --count;
    }
    segment_known = true;
}

void sightings_poll( void )
{
    const int64_t now = esp_timer_get_time();
    if( 0U == pending_count || now - flushed_us < SIGHTINGS_FLUSH_US )
        return;
    flushed_us = now;
    if( !storage_is_available() )
    {
        pending_count = 0U;
        return;
    }
    if( 0 != mkdir( SIGHTINGS_DIRECTORY, 0755 ) && EEXIST != errno )
        return;
    if( !segment_known )
        find_segment();
    char path[ 80 ];
    segment_path( segment, path, sizeof( path ) );
    struct stat info;
    if( 0 == stat( path, &info ) && info.st_size >= (off_t)SIGHTINGS_SEGMENT_BYTES )
    {
        ++segment;
        if( segment > SIGHTINGS_MAX_SEGMENTS )
        {
            char oldest[ 80 ];
            segment_path( segment - SIGHTINGS_MAX_SEGMENTS, oldest, sizeof( oldest ) );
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
    for( size_t index = 0U; index < pending_count; ++index )
    {
        const sighting_t *record = &pending[ index ];
        fprintf(
            file,
            "{\"schema\":1,\"type\":\"observation\",\"source\":\"wifi\","
            "\"address\":\"%02X:%02X:%02X:%02X:%02X:%02X\",\"utc\":%lld,\"rssi\":%d,\"channel\":%u",
            record->bssid[ 0 ],
            record->bssid[ 1 ],
            record->bssid[ 2 ],
            record->bssid[ 3 ],
            record->bssid[ 4 ],
            record->bssid[ 5 ],
            (long long)record->utc,
            (int)record->rssi,
            (unsigned)record->channel );
        if( record->location_valid )
            fprintf( file, ",\"lat\":%.7f,\"lon\":%.7f", record->latitude, record->longitude );
        fputs( ",\"ssid\":", file );
        json_string( file, record->ssid );
        fprintf( file, ",\"auth_mode\":%ld}\n", (long)record->auth_mode );
    }
    fclose( file );
    pending_count = 0U;
}
