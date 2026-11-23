/**
    gateway_probe.h : Experimental gateway camera hint
    Description: After a LIMITED (yellow) check, one bounded HTTP HEAD / to the DHCP gateway on
                 port 80 classifies the response headers for camera/ONVIF evidence. It sends no
                 credentials, follows no redirects and reads no body. Each started probe saves
                 a report to /sdcard/hotspots/gateway_probes/ for RFScoutWeb. The result is a
                 hint about the gateway only, never proof of a camera or of the BSSID's identity.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "esp_err.h"

#include <stdbool.h>
#include <stdint.h>

#define GATEWAY_PROBE_DIRECTORY "/sdcard/hotspots/gateway_probes"

/** Evidence flags in gateway_probe_result_t.camera_evidence and history camera_evidence. */
#define GATEWAY_PROBE_EVIDENCE_SERVER 0x01U /**< Server header names a camera/ONVIF product. */
#define GATEWAY_PROBE_EVIDENCE_REALM 0x02U  /**< WWW-Authenticate realm names one. */
#define GATEWAY_PROBE_EVIDENCE_OTHER 0x04U  /**< Another validated camera-specific header. */

typedef enum
{
    GATEWAY_PROBE_IDLE = 0,
    GATEWAY_PROBE_RUNNING,
    GATEWAY_PROBE_DONE, /**< Finished (any HTTP outcome or transport error). */
    GATEWAY_PROBE_CANCELLED,
} gateway_probe_state_t;

typedef struct
{
    gateway_probe_state_t state;
    esp_err_t transport; /**< ESP_OK when an HTTP status was received. */
    int http_status;     /**< 0 when none. */
    uint32_t camera_evidence;
} gateway_probe_result_t;

/**
 * @brief Start one probe of a gateway on the connected subnet.
 * @param a_gateway Gateway IPv4 in lwIP network byte order.
 * @param a_bssid Access point being checked (report name and contents).
 * @return ESP_ERR_INVALID_STATE while another probe runs.
 */
esp_err_t gateway_probe_start( uint32_t a_gateway, const uint8_t a_bssid[ 6 ] );

/** @brief Ask a running probe to stop; it finishes within its deadline. */
void gateway_probe_cancel( void );

/** @brief Snapshot of the latest probe. */
void gateway_probe_result( gateway_probe_result_t *a_result );

/** @brief True while the worker still runs (the station must not be torn down). */
bool gateway_probe_active( void );

/** @brief Forget the last result before the next check. */
void gateway_probe_reset( void );

/**
 * @brief Write the pending report to the SD card; call from the main task after the probe
 *        finished or was cancelled. Never affects checks.
 */
void gateway_probe_poll( void );
