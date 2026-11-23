/**
    breadcrumbs.c : GPS breadcrumb track on the SD card
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "breadcrumbs.h"

#include "services/gps/gps.h"
#include "services/storage/storage.h"
#include "services/time/time_service.h"

#include "esp_log.h"
#include "esp_timer.h"

#include <errno.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>

#define BREADCRUMBS_FRESH_MS 3000U
#define BREADCRUMBS_STILL_METERS 8.0
#define MPS_TO_MPH 2.2369362920544

static const char *TAG = "breadcrumbs";
static int64_t last_sample_us;
static bool have_last;
static double last_latitude;
static double last_longitude;
static uint32_t written;
static bool directory_ready;

/* Seconds between samples for a speed, interpolated: still 60 s, walking ~30 s, driving 1 s. */
static int64_t interval_us( float a_speed_mps )
{
    static const float speeds[] = { 0.0f, 0.5f, 1.0f, 2.0f, 3.0f, 5.0f, 7.0f, 10.0f };
    static const float seconds[] = { 60.0f, 45.0f, 30.0f, 12.0f, 6.0f, 3.0f, 2.0f, 1.0f };
    if( !( a_speed_mps >= 0.0f ) )
        a_speed_mps = 0.0f;
    for( size_t index = 1U; index < sizeof( speeds ) / sizeof( speeds[ 0 ] ); ++index )
    {
        if( a_speed_mps < speeds[ index ] )
        {
            const float part =
                ( a_speed_mps - speeds[ index - 1U ] ) / ( speeds[ index ] - speeds[ index - 1U ] );
            return (int64_t)( ( seconds[ index - 1U ] +
                                part * ( seconds[ index ] - seconds[ index - 1U ] ) ) *
                              1000000.0f );
        }
    }
    return 1000000LL;
}

static double moved_m( double a_latitude, double a_longitude )
{
    const double latitude_m = ( a_latitude - last_latitude ) * 111320.0;
    const double longitude_m =
        ( a_longitude - last_longitude ) * 111320.0 * cos( a_latitude * 0.017453292519943295 );
    return sqrt( latitude_m * latitude_m + longitude_m * longitude_m );
}

esp_err_t breadcrumbs_init( void )
{
    last_sample_us = 0;
    have_last = false;
    written = 0U;
    directory_ready = false;
    return ESP_OK;
}

void breadcrumbs_poll( void )
{
    const int64_t now_us = esp_timer_get_time();
    if( have_last && now_us - last_sample_us < 1000000LL )
        return;
    gps_snapshot_t gps = { 0 };
    time_t utc = 0;
    if( !storage_is_available() || !gps_snapshot_get( &gps ) || !gps.location_valid ||
        gps.location_age_ms > BREADCRUMBS_FRESH_MS || !time_service_get( &utc ) )
        return;
    if( have_last )
    {
        if( now_us - last_sample_us < interval_us( gps.speed_mps ) )
            return;
        /* Standing still: one sample a minute is enough, and only after real movement or 10 min. */
        if( gps.speed_mps < 0.5f &&
            moved_m( gps.latitude_deg, gps.longitude_deg ) < BREADCRUMBS_STILL_METERS &&
            now_us - last_sample_us < 600000000LL )
            return;
    }

    if( !directory_ready )
    {
        if( 0 != mkdir( BREADCRUMBS_DIRECTORY, 0755 ) && EEXIST != errno )
            return;
        directory_ready = true;
    }
    struct tm day = { 0 };
    gmtime_r( &utc, &day );
    char path[ 80 ];
    snprintf( path,
              sizeof( path ),
              BREADCRUMBS_DIRECTORY "/breadcrumbs-%04d-%02d-%02d.jsonl",
              day.tm_year + 1900,
              day.tm_mon + 1,
              day.tm_mday );
    FILE *file = fopen( path, "a" );
    if( NULL == file )
    {
        ESP_LOGW( TAG, "open %s failed: errno=%d", path, errno );
        directory_ready = false;
        last_sample_us = now_us;
        return;
    }
    fprintf( file,
             "{\"type\":\"breadcrumb\",\"utc\":%lld,\"lat\":%.7f,\"lon\":%.7f,\"speed_mph\":%.2f,"
             "\"alt_m\":%.1f,\"sats\":%u}\n",
             (long long)utc,
             gps.latitude_deg,
             gps.longitude_deg,
             (double)gps.speed_mps * MPS_TO_MPH,
             (double)gps.altitude_m,
             (unsigned)gps.satellites );
    fclose( file );
    ++written;
    last_sample_us = now_us;
    last_latitude = gps.latitude_deg;
    last_longitude = gps.longitude_deg;
    have_last = true;
}

uint32_t breadcrumbs_written( void )
{
    return written;
}
