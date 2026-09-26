#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

typedef struct
{
    bool available;
    bool location_valid;
    bool time_valid;
    double latitude_deg;
    double longitude_deg;
    float altitude_m;
    float speed_mps;
    uint8_t satellites;
    time_t utc_epoch;
    uint32_t location_age_ms;
    uint32_t time_age_ms;
} gps_snapshot_t;

esp_err_t gps_init( void );
void gps_poll( void );
bool gps_snapshot_get( gps_snapshot_t *snapshot );
bool gps_available( void );
