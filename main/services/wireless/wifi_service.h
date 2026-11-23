/**
    wifi_service.h : Hotspotter Wi-Fi observation and station service
    Description: Provides passive AP scans retaining BSSID/security metadata plus explicit joins.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "esp_err.h"
#include "esp_wifi_types_generic.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HOTSPOTTER_WIFI_SSID_MAX_LENGTH 32U
#define HOTSPOTTER_WIFI_SCAN_MAX_RESULTS 64U

typedef struct
{
    char ssid[ HOTSPOTTER_WIFI_SSID_MAX_LENGTH + 1U ];
    uint8_t bssid[ 6 ];
    int8_t rssi_dbm;
    uint8_t channel;
    wifi_auth_mode_t auth_mode;
} hotspotter_wifi_ap_t;

typedef enum
{
    HOTSPOTTER_WIFI_IDLE = 0,
    HOTSPOTTER_WIFI_SCANNING,
    HOTSPOTTER_WIFI_CONNECTING,
    HOTSPOTTER_WIFI_CONNECTED,
    HOTSPOTTER_WIFI_FAILED
} hotspotter_wifi_state_t;

typedef struct
{
    hotspotter_wifi_state_t state;
    uint32_t scan_generation;
    int32_t disconnect_reason;
    uint32_t ipv4_address;
    uint32_t ipv4_netmask;
    uint32_t ipv4_gateway;
    uint32_t dns_main;
    uint32_t dns_backup;
    uint32_t dns_fallback;
    char ssid[ HOTSPOTTER_WIFI_SSID_MAX_LENGTH + 1U ];
    uint8_t bssid[ 6 ];
} hotspotter_wifi_status_t;

esp_err_t wifi_service_init( void );
esp_err_t wifi_service_passive_scan_start( void );
/** Number of APs in the most recently completed scan. */
size_t wifi_service_scan_count( void );

/**
 * Borrow one AP record from the most recently completed scan.
 *
 * The pointer is owned by wifi_service and remains valid until the next
 * completed scan or service reinitialization.
 */
const hotspotter_wifi_ap_t *wifi_service_scan_at( size_t a_index );
/**
 * Join one network as a station.
 *
 * @param a_ssid      Network name (1..32 bytes).
 * @param a_bssid     Optional BSSID to pin the association to one radio, or NULL.
 * @param a_password  Passphrase, or NULL/"" for open networks.
 * @param a_auth_mode Security mode the caller expects (as observed/configured). The station
 *                    refuses to associate with anything weaker, so a pinned BSSID cannot be
 *                    downgraded; transition modes accept their weaker member (e.g. WPA2/WPA3
 *                    accepts WPA2).
 */
/**
 * @brief Join an access point.
 * @param a_randomize_mac Use a fresh random locally administered station MAC for this
 *        association (third-party checks); false restores the factory MAC (trusted networks).
 */
esp_err_t wifi_service_connect( const char *a_ssid,
                                const uint8_t a_bssid[ 6 ],
                                const char *a_password,
                                wifi_auth_mode_t a_auth_mode,
                                bool a_randomize_mac );

/** @brief The station MAC in use now. */
void wifi_service_station_mac( uint8_t a_mac[ 6 ] );
esp_err_t wifi_service_disconnect( void );

/**
 * Read the connected network's IPv4 gateway hardware address from the station's ARP cache.
 *
 * Passive: only reports an entry the stack already resolved while exchanging traffic; no
 * ARP request or other LAN traffic is generated.
 *
 * @param a_mac Receives the 6-byte gateway MAC address.
 * @return ESP_OK on success; ESP_ERR_INVALID_STATE when not connected with a gateway;
 *         ESP_ERR_NOT_FOUND when the gateway is not in the ARP cache.
 */
esp_err_t wifi_service_get_gateway_mac( uint8_t a_mac[ 6 ] );
void wifi_service_status( hotspotter_wifi_status_t *a_status );
bool wifi_service_scan_active( void );

/**
 * @brief Receiver of every promiscuous frame while the sniffer runs.
 * @details Runs on the Wi-Fi driver task: it must copy what it needs and return without
 *          blocking. a_packet is a wifi_promiscuous_pkt_t, a_type a wifi_promiscuous_pkt_type_t.
 */
typedef void ( *wifi_service_frame_sink_t )( const void *a_packet, int a_type );

/** @brief Install the frame sink (one; NULL removes it). */
void wifi_service_set_frame_sink( wifi_service_frame_sink_t a_sink );
