#include "time_service.h"

#include "esp_netif_sntp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#define TIME_REASONABLE_EPOCH 1577836800LL
#define TIME_NTP_SERVER "pool.ntp.org"

static time_source_t source;
static bool network_sync_initialized;
static bool network_sync_active;

static void network_sync_callback( struct timeval *a_time )
{
    if( NULL == a_time )
        return;

    network_sync_active = false;
    (void)time_service_offer( a_time->tv_sec, TIME_SOURCE_NETWORK );
}

esp_err_t time_service_set_timezone( const char *posix )
{
    if( !posix || !posix[ 0 ] )
        return ESP_ERR_INVALID_ARG;
    if( setenv( "TZ", posix, 1 ) != 0 )
        return ESP_FAIL;
    tzset();
    return ESP_OK;
}

esp_err_t time_service_init( void )
{
    source = time( NULL ) >= (time_t)TIME_REASONABLE_EPOCH ? TIME_SOURCE_MANUAL : TIME_SOURCE_NONE;
    return time_service_set_timezone( "UTC0" );
}

bool time_service_valid( void )
{
    return time( NULL ) >= (time_t)TIME_REASONABLE_EPOCH;
}

time_source_t time_service_source( void )
{
    return source;
}

esp_err_t time_service_offer( time_t utc_epoch, time_source_t new_source )
{
    if( utc_epoch < (time_t)TIME_REASONABLE_EPOCH || new_source == TIME_SOURCE_NONE )
        return ESP_ERR_INVALID_ARG;
    if( source != TIME_SOURCE_NONE && new_source > source )
        return ESP_OK;
    struct timeval tv = { .tv_sec = utc_epoch, .tv_usec = 0 };
    if( settimeofday( &tv, NULL ) != 0 )
        return ESP_FAIL;
    source = new_source;
    return ESP_OK;
}

time_t time_service_now( void )
{
    return time( NULL );
}

bool time_service_get( time_t *a_epoch )
{
    if( NULL == a_epoch || !time_service_valid() )
        return false;
    *a_epoch = time_service_now();
    return true;
}

bool time_service_format_iso8601_utc( time_t a_epoch, char *a_buffer, size_t a_capacity )
{
    if( NULL == a_buffer || 0U == a_capacity )
        return false;

    struct tm utc;
    if( NULL == gmtime_r( &a_epoch, &utc ) )
        return false;

    return 0U != strftime( a_buffer, a_capacity, "%Y-%m-%dT%H:%M:%SZ", &utc );
}

esp_err_t time_service_network_sync_start( void )
{
    if( network_sync_active )
        return ESP_OK;

    if( network_sync_initialized )
        esp_netif_sntp_deinit();

    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG( TIME_NTP_SERVER );
    config.sync_cb = network_sync_callback;
    const esp_err_t result = esp_netif_sntp_init( &config );
    if( ESP_OK == result )
    {
        network_sync_initialized = true;
        network_sync_active = true;
    }
    else
    {
        network_sync_initialized = false;
        network_sync_active = false;
    }
    return result;
}

void time_service_network_sync_cancel( void )
{
    if( network_sync_initialized )
        esp_netif_sntp_deinit();
    network_sync_initialized = false;
    network_sync_active = false;
}

bool time_service_network_syncing( void )
{
    return network_sync_active;
}
