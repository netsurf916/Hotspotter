/**
    connectivity_service.h : Hotspotter connectivity arbitration service
    Description: Chooses and owns transient network connectivity on behalf of service consumers.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "esp_err.h"

#include <stdbool.h>
#include <stdint.h>

typedef enum
{
    CONNECTIVITY_CLIENT_NONE = 0,
    CONNECTIVITY_CLIENT_CHARACTERIZATION,
    CONNECTIVITY_CLIENT_UPDATE
} connectivity_client_t;

typedef enum
{
    CONNECTIVITY_IDLE = 0,
    CONNECTIVITY_SELECTING,
    CONNECTIVITY_CONNECTING,
    CONNECTIVITY_CONNECTED,
    CONNECTIVITY_UNAVAILABLE,
    CONNECTIVITY_FAILED
} connectivity_state_t;

typedef struct
{
    connectivity_client_t client;
    connectivity_state_t state;
    uint8_t bssid[ 6 ];
    int8_t rssi_dbm;
    bool user_added;
    esp_err_t error;
} connectivity_status_t;

/** Initialize connectivity arbitration. */
esp_err_t connectivity_service_init( void );

/** Advance broker state and react to Wi-Fi/characterization changes. */
void connectivity_service_poll( void );

/** Request broker-selected internet-capable connectivity. */
esp_err_t connectivity_service_request( connectivity_client_t a_client );

/**
 * Request connectivity to one currently visible BSSID.
 *
 * The broker retains only the stable BSSID identity and resolves current
 * characterization/profile state when servicing the request.
 */
esp_err_t connectivity_service_request_target( connectivity_client_t a_client,
                                               const uint8_t a_bssid[ 6 ] );

/**
 * Request connectivity to one BSSID with an explicit transient password.
 *
 * Only the characterization client may use this path. The password is retained
 * only until that client's request is released.
 */
esp_err_t connectivity_service_request_target_password( connectivity_client_t a_client,
                                                        const uint8_t a_bssid[ 6 ],
                                                        const char *a_password );

/** Mark whether a consumer is currently visible/foreground. */
void connectivity_service_set_visible( connectivity_client_t a_client, bool a_visible );

/** Release a client's connectivity request. */
void connectivity_service_release( connectivity_client_t a_client );

/** Return current broker status through caller-owned small storage. */
void connectivity_service_status( connectivity_status_t *a_status );

/** True when the named client currently owns the selected connection. */
bool connectivity_service_ready_for( connectivity_client_t a_client );
