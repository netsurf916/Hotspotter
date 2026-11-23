/**
    home_service.h : Home networks and automatic upload on arrival
    Description: A Home is a saved network where the device sits for long periods. When a Home
                 access point is heard (and a fresh GPS fix does not rule it out), the device
                 joins it, confirms the gateway matches what was recorded, and runs an
                 RFScoutWeb upload, once per visit. Leaving is declared 90 s after the last
                 sighting; returning within five minutes is the same visit.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "esp_err.h"
#include "esp_wifi_types_generic.h"
#include "services/characterization/characterization_grouping.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HOME_MAX_NETWORKS 4U
#define HOME_MAX_BSSIDS 12U

typedef struct
{
    char ssid[ 33 ];
    wifi_auth_mode_t auth_mode;
    uint8_t bssid_count;
    uint8_t bssids[ HOME_MAX_BSSIDS ][ 6 ];
    bool subnet_valid;
    uint32_t gateway; /**< lwIP network byte order. */
    uint32_t netmask;
    bool gateway_mac_valid;
    uint8_t gateway_mac[ 6 ];
    bool location_valid;
    double latitude_deg;
    double longitude_deg;
} home_network_t;

typedef struct
{
    bool auto_upload;      /**< Upload when a Home is reached. */
    uint8_t battery_floor; /**< 0 (off) to 90 percent; automatic runs wait below it. */
} home_settings_t;

typedef struct
{
    bool present;
    int index;           /**< Present Home, -1 when none. */
    int64_t seen_age_s;  /**< Seconds since the present Home was last heard. */
    bool visit_uploaded; /**< The automatic run of this visit finished successfully. */
    bool waiting_battery;
    char text[ 64 ]; /**< One-line description of the Home state. */
} home_status_t;

/** @brief Load Homes and settings. */
esp_err_t home_service_init( void );

/** @brief Track presence and start/stop the automatic upload; call from the main loop. */
void home_service_poll( void );

/** @brief Number of Homes. */
size_t home_service_count( void );

/** @brief A Home by index; valid until the Home list changes. */
const home_network_t *home_service_at( size_t a_index );

/**
 * @brief Make the network of an observed AP a Home, or refresh the Home it belongs to.
 * @details Every currently known BSSID of the same SSID/security joins the Home, with the
 *          gateway evidence of the latest characterization and the current GPS fix.
 */
esp_err_t home_service_add( const char *a_ssid, wifi_auth_mode_t a_auth_mode );

/**
 * @brief Make a network a Home from recorded evidence (the Hotspots history), wherever the
 *        device is now: its access points, gateway evidence and location are copied.
 */
esp_err_t home_service_add_known( const char *a_ssid,
                                  wifi_auth_mode_t a_auth_mode,
                                  const uint8_t ( *a_bssids )[ 6 ],
                                  size_t a_bssid_count,
                                  const characterization_network_evidence_t *a_evidence,
                                  bool a_location_valid,
                                  double a_latitude_deg,
                                  double a_longitude_deg );

/** @brief Remove a Home by index. */
esp_err_t home_service_remove( size_t a_index );

/** @brief Index of the Home with this SSID/security, or -1. */
int home_service_find( const char *a_ssid, wifi_auth_mode_t a_auth_mode );

/** @brief True when a_bssid belongs to any Home. */
bool home_service_is_home_bssid( const uint8_t a_bssid[ 6 ] );

/** @brief Presence snapshot. */
void home_service_status( home_status_t *a_status );

/** @brief True while a Home is present. */
bool home_service_present( void );

void home_service_settings( home_settings_t *a_settings );
esp_err_t home_service_set_settings( const home_settings_t *a_settings );

/**
 * @brief Check a joined network against a Home's recorded gateway evidence.
 * @details Learns the joined BSSID when the gateway matches. Missing evidence never fails.
 * @return true when the network is that Home.
 */
bool home_service_verify_joined( int a_index );

/** @brief Pretend every Home is out of range for a_seconds (serial-control testing). */
void home_service_simulate_away( uint32_t a_seconds );
