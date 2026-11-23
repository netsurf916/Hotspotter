/**
    upload_service.h : RFScoutWeb upload client
    Description: Enrolls the device with an RFScoutWeb server ("knock and approve") and pushes
                 what the SD card holds that the server has not acknowledged: Hotspots history,
                 sightings, GPS breadcrumbs, gateway probe reports, the device logs (schema 3
                 records) and closed PCAPNG capture segments. Every source resumes from its own
                 durable cursor. The service requests its own network through the connectivity
                 service.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "esp_err.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define UPLOAD_ENDPOINT_MAX 160U
#define UPLOAD_DEFAULT_ENDPOINT "https://null.link/rfscout/"

typedef enum
{
    UPLOAD_SOURCE_HISTORY = 0, /**< Hotspots validated history. */
    UPLOAD_SOURCE_SIGHTINGS,   /**< Sightings of eligible access points. */
    UPLOAD_SOURCE_TRACK,       /**< Daily GPS breadcrumb files. */
    UPLOAD_SOURCE_CAPTURES,    /**< Closed PCAPNG segments. */
    UPLOAD_SOURCE_PROBES,      /**< Gateway probe reports, one file each. */
    UPLOAD_SOURCE_LOGS,        /**< The device's own JSON logs. */
    UPLOAD_SOURCE_LORA,        /**< LoRa scanner journal segments. */
    UPLOAD_SOURCE_COUNT
} upload_source_t;

typedef enum
{
    UPLOAD_STATE_IDLE = 0,
    UPLOAD_STATE_CONNECTING, /**< Waiting for a network and a valid clock. */
    UPLOAD_STATE_ENROLLING,
    UPLOAD_STATE_SENDING,
    UPLOAD_STATE_DONE,
    UPLOAD_STATE_FAILED,
    UPLOAD_STATE_RETRY_WAIT, /**< Failed attempt; another follows. */
} upload_state_t;

typedef enum
{
    UPLOAD_ENROLLMENT_UNKNOWN = 0,
    UPLOAD_ENROLLMENT_PENDING,
    UPLOAD_ENROLLMENT_APPROVED,
    UPLOAD_ENROLLMENT_REVOKED,
    UPLOAD_ENROLLMENT_CONFLICT, /**< HTTP 409: an admin must Remove the pending entry. */
    UPLOAD_ENROLLMENT_BUSY,     /**< HTTP 503: too many pending enrollments. */
} upload_enrollment_t;

typedef struct
{
    upload_state_t state;
    upload_enrollment_t enrollment;
    bool automatic; /**< Started by a Home arrival. */
    esp_err_t error;
    int http_status;
    const char *phase;      /**< Source being sent, or "". */
    uint32_t sent;          /**< Records sent this run. */
    uint32_t accepted;      /**< Records new to the server this run. */
    uint32_t files_sent;    /**< Captures delivered this run. */
    uint32_t files_pending; /**< Captures found to send this run. */
    uint8_t file_percent;   /**< Progress of the capture being streamed. */
    uint8_t attempt;        /**< 1-based attempt of this run. */
    uint8_t attempts_max;
    int32_t retry_in_s;       /**< Seconds to the next attempt in RETRY_WAIT. */
    int64_t last_success_utc; /**< End of the last fully successful run, 0 if none. */
    uint32_t last_sent;
    uint32_t last_accepted;
    char message[ 72 ]; /**< One-line human summary of the state. */
} upload_status_t;

/** @brief Load identity, token, endpoint and sources. */
esp_err_t upload_service_init( void );

/** @brief Drive connectivity, retries and completion; call from the main loop. */
void upload_service_poll( void );

/**
 * @brief Start a run.
 * @param a_automatic True for a Home arrival.
 * @param a_target BSSID to join, or NULL to use the best known Internet-capable network.
 */
esp_err_t upload_service_start( bool a_automatic, const uint8_t a_target[ 6 ] );

/** @brief Stop the run and release the network. */
void upload_service_stop( void );

/** @brief True while a run is connecting, sending or waiting to retry. */
bool upload_service_active( void );

/** @brief Snapshot of the upload state. */
void upload_service_status( upload_status_t *a_status );

/** @brief Copy the endpoint (always ends with '/'). */
void upload_service_endpoint( char *a_out, size_t a_capacity );

/** @brief Set and persist an https:// endpoint; a missing trailing '/' is added. */
esp_err_t upload_service_set_endpoint( const char *a_endpoint );

/** @brief Token fingerprint "xxxx-xxxx-xxxx-xxxx" (first 8 bytes of SHA-256 of the token). */
void upload_service_fingerprint( char *a_out, size_t a_capacity );

/** @brief Device ID sent to the server ("hotspotter-" + 12 hex digits of the base MAC). */
const char *upload_service_device_id( void );

/** @brief Whether a source is sent. */
bool upload_service_source_enabled( upload_source_t a_source );

/** @brief Turn a source on or off and persist the choice. */
esp_err_t upload_service_set_source_enabled( upload_source_t a_source, bool a_enabled );

/** @brief Display name of a source. */
const char *upload_service_source_name( upload_source_t a_source );

/** @brief Display text of an enrollment state. */
const char *upload_service_enrollment_text( upload_enrollment_t a_enrollment );
