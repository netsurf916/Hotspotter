#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct
{
    bool available;
    bool fresh;
    uint8_t percentage;
    uint16_t voltage_mv;
} battery_status_t;

esp_err_t battery_init( void );
void battery_poll( void );
void battery_refresh( void );
bool battery_get_status( battery_status_t *status );
