/**
    ntp_observe.h : Observational NTP query during a check
    Description: After DHCP, one SNTP request to pool.ntp.org through the joined network records
                 the network's time (and its difference from trusted local time). It never
                 changes an existing clock; the caller may adopt it only when the device has no
                 valid time at all, because the HTTPS check needs dates to verify certificates.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "esp_err.h"

#include <stdbool.h>
#include <stdint.h>

typedef enum
{
    NTP_OBSERVE_IDLE = 0,
    NTP_OBSERVE_RUNNING,
    NTP_OBSERVE_SUCCEEDED,
    NTP_OBSERVE_FAILED,
} ntp_observe_state_t;

typedef struct
{
    ntp_observe_state_t state;
    esp_err_t error;
    int64_t epoch;    /**< Server transmit time, Unix seconds. */
    bool delta_valid; /**< Trusted local time existed when the answer arrived. */
    int32_t delta_s;  /**< epoch minus local time. */
} ntp_observe_result_t;

/** @brief Start one query (2.5 s bound) on a worker task. */
esp_err_t ntp_observe_start( void );

/** @brief Snapshot of the latest query. */
void ntp_observe_result( ntp_observe_result_t *a_result );

/** @brief True while the worker runs. */
bool ntp_observe_active( void );

/** @brief Forget the last result. */
void ntp_observe_reset( void );
