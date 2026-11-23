/**
    ui_model.h : Presentation models for the Nearby and Hotspots views
    Description: Groups retained live access points and durable history into networks by
                 SSID/security, split only on conflicting gateway evidence
                 (characterization_grouping), and provides the shared formatting of status,
                 activity, security, distance and bearing. Presentation only: characterization
                 truth stays in the characterization service.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "services/characterization/characterization_history.h"
#include "services/characterization/characterization_service.h"
#include "services/gps/gps.h"

#include "lvgl.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define UI_MODEL_CLUSTER_NONE UINT16_MAX

/* ---------- live networks ---------- */

typedef struct
{
    uint8_t representative_bssid[ 6 ];
    size_t bssid_count;
    uint16_t cluster;       /**< Network within the SSID/security group; 0 is the largest. */
    uint16_t cluster_count; /**< Networks sharing the SSID/security; > 1 shows "#N". */
} live_network_t;

typedef struct
{
    uint16_t retention_seconds;    /**< Keep unseen APs listed this long. */
    uint16_t retention_distance_m; /**< ...unless the device moved farther than this. */
} live_settings_t;

/** @brief Rebuild the grouped list when the model changed or ages out entries (1 Hz). */
void live_model_refresh( bool a_force );

/** @brief Incremented on every rebuild. */
uint32_t live_model_generation( void );

size_t live_model_count( void );
const live_network_t *live_model_at( size_t a_index );

/** @brief Best AP of a network (observed, best status, strongest). */
const characterization_ap_view_t *live_model_representative( const live_network_t *a_network );

/** @brief The member whose characterization activity is most advanced. */
const characterization_ap_view_t *live_model_activity_view( const live_network_t *a_network );

/**
 * @brief Find the network containing a BSSID, falling back to the best network with the same
 *        SSID/security when regrouping moved it.
 */
const live_network_t *
live_model_find( const uint8_t a_bssid[ 6 ], const char *a_ssid, wifi_auth_mode_t a_auth_mode );

/** @brief Members of a network, observed and strongest first. Returns the count written. */
size_t live_model_members( const live_network_t *a_network,
                           const characterization_ap_view_t **a_out,
                           size_t a_capacity );

/** @brief Number of retained networks in each status (for the summary). */
void live_model_summary( size_t *a_green, size_t *a_yellow, size_t *a_other, size_t *a_checking );

void live_model_settings( live_settings_t *a_settings );
void live_model_set_settings( const live_settings_t *a_settings );

/* ---------- durable hotspots ---------- */

typedef struct
{
    char ssid[ HOTSPOTTER_CHARACTERIZATION_SSID_MAX_LENGTH + 1U ];
    wifi_auth_mode_t auth_mode;
    size_t representative_index;
    size_t bssid_count;
    uint32_t success_count;
    uint16_t cluster;
    uint16_t cluster_count;
    uint8_t best_status;
    int64_t last_validated;
    uint32_t camera_evidence; /**< Any member's gateway camera hint. */
    bool distance_valid;
    double distance_m;
    const char *direction;
} hotspot_group_t;

/** @brief Reload history from SD (at most every 5 s unless forced) and regroup. */
void hotspot_model_refresh( bool a_force );

/** @brief Incremented on every reload. */
uint32_t hotspot_model_generation( void );

size_t hotspot_model_count( void );
const hotspot_group_t *hotspot_model_at( size_t a_index );

/** @brief Index of the group with this SSID/security containing a_bssid, or SIZE_MAX. */
size_t
hotspot_model_find( const char *a_ssid, wifi_auth_mode_t a_auth_mode, const uint8_t a_bssid[ 6 ] );

/** @brief Members of a group, nearest first when a fix exists. Returns the count written. */
size_t hotspot_model_members( const hotspot_group_t *a_group,
                              const characterization_history_entry_t **a_out,
                              size_t a_capacity );

/** @brief Total durable BSSIDs. */
size_t hotspot_model_bssid_total( void );

/* ---------- formatting ---------- */

const char *ui_auth_label( wifi_auth_mode_t a_mode );
lv_color_t ui_status_color( characterization_status_t a_status );

/** @brief Short status for an AP ("Internet", "Captive portal", "Needs password", ...). */
const char *ui_ap_status_text( const characterization_ap_view_t *a_ap );

/** @brief Color for ui_ap_status_text(): status color, blue while checking, grey otherwise. */
lv_color_t ui_ap_status_color( const characterization_ap_view_t *a_ap );

/** @brief Activity in words ("Joining", "HTTPS check", "Queued", "Below -80 dBm"), or "". */
void ui_activity_text( const characterization_ap_view_t *a_ap, char *a_out, size_t a_capacity );

/** @brief "AA:BB:CC:DD:EE:FF" */
void ui_format_mac( const uint8_t a_mac[ 6 ], char *a_out, size_t a_capacity );

/** @brief "192.168.1.1" from an lwIP network-order address; "-" for 0. */
void ui_format_ipv4( uint32_t a_address, char *a_out, size_t a_capacity );

/** @brief Distance and compass direction from a fix to a point. */
bool ui_distance( const gps_snapshot_t *a_gps,
                  double a_latitude_deg,
                  double a_longitude_deg,
                  double *a_distance_m,
                  const char **a_direction );

/** @brief "350 m NE", "2.4 km S", "18 km W". */
void ui_format_distance( double a_distance_m,
                         const char *a_direction,
                         char *a_out,
                         size_t a_capacity );

/** @brief Manufacturer from the OUI database, "Randomized MAC" or "Unknown vendor". */
const char *ui_vendor( const uint8_t a_bssid[ 6 ] );
