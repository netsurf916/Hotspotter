#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>
#include <time.h>

typedef enum
{
    TIME_SOURCE_NONE = 0,
    TIME_SOURCE_GPS,
    TIME_SOURCE_NETWORK,
    TIME_SOURCE_MANUAL,
} time_source_t;

esp_err_t time_service_init( void );
esp_err_t time_service_set_timezone( const char *posix );
bool time_service_valid( void );
time_source_t time_service_source( void );
esp_err_t time_service_offer( time_t utc_epoch, time_source_t source );
time_t time_service_now( void );
bool time_service_get( time_t *a_epoch );
bool time_service_format_iso8601_utc( time_t a_epoch, char *a_buffer, size_t a_capacity );
esp_err_t time_service_network_sync_start( void );
void time_service_network_sync_cancel( void );
bool time_service_network_syncing( void );
