/**
    update_service.h : Hotspotter OTA update orchestration service
    Description: Uses connectivity arbitration plus RFScout-derived OTA acquisition/install primitives.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "esp_err.h"

#include <stdbool.h>

typedef enum
{
    UPDATE_STATE_IDLE = 0,
    UPDATE_STATE_WAITING_FOR_NETWORK,
    UPDATE_STATE_CHECKING,
    UPDATE_STATE_CURRENT,
    UPDATE_STATE_AVAILABLE,
    UPDATE_STATE_DOWNLOADING,
    UPDATE_STATE_READY_TO_REBOOT,
    UPDATE_STATE_FAILED
} update_state_t;

typedef struct
{
    update_state_t state;
    esp_err_t error;
    char current_version[ 32 ];
    char available_version[ 32 ];
    bool using_user_added_network;
} update_status_t;

esp_err_t update_service_init( void );
void update_service_poll( void );
esp_err_t update_service_check( void );
void update_service_status( update_status_t *a_status );
