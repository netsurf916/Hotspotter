/**
    profile_service.h : Hotspotter saved network profiles
    Description: Passwords saved by the user, kept in internal LittleFS. Several profiles may
                 share an SSID; each one learns the access points it has joined, so two unrelated
                 networks with the same name stay apart and the right password is tried. A
                 profile is created at a minimum security and is used only at that security or
                 stronger (WEP profiles only on WEP).
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "esp_err.h"
#include "esp_wifi_types_generic.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HOTSPOTTER_PROFILE_ID_MAX_LENGTH 31U
#define HOTSPOTTER_PROFILE_SSID_MAX_LENGTH 32U
#define HOTSPOTTER_PROFILE_PASSWORD_MAX_LENGTH 64U
/** Access points remembered per profile; learning another forgets the oldest. */
#define HOTSPOTTER_PROFILE_BSSID_MAX 32U

/** Security ranks; a mixed mode ranks as the weakest security it accepts. */
typedef enum
{
    PROFILE_SECURITY_NONE = 0, /**< Open or OWE: no password. */
    PROFILE_SECURITY_WEP = 1,
    PROFILE_SECURITY_WPA = 2,
    PROFILE_SECURITY_WPA2 = 3,
    PROFILE_SECURITY_WPA3 = 4,
    PROFILE_SECURITY_UNSUPPORTED = 0xFF, /**< 802.1X enterprise, WAPI and unknown modes. */
} profile_security_t;

typedef struct
{
    char id[ HOTSPOTTER_PROFILE_ID_MAX_LENGTH + 1U ];
    char ssid[ HOTSPOTTER_PROFILE_SSID_MAX_LENGTH + 1U ];
    wifi_auth_mode_t auth_mode; /**< Security of the network it was first saved for. */
    profile_security_t min_security;
    char password[ HOTSPOTTER_PROFILE_PASSWORD_MAX_LENGTH + 1U ];
    bool user_added;
    uint8_t bssid_count;
    uint8_t bssids[ HOTSPOTTER_PROFILE_BSSID_MAX ][ 6 ]; /**< Oldest first. */
} hotspotter_network_profile_t;

esp_err_t profile_service_init( void );

/** @brief Security rank of an authentication mode. */
profile_security_t profile_service_security( wifi_auth_mode_t a_auth_mode );

/** @brief Human label for a rank ("WPA2", ...). */
const char *profile_service_security_label( profile_security_t a_security );

/** @brief True when a profile may be tried on an access point with this SSID/security. */
bool profile_service_compatible( const hotspotter_network_profile_t *a_profile,
                                 const char *a_ssid,
                                 wifi_auth_mode_t a_auth_mode );

/**
 * @brief Save a password for an SSID/security.
 * @details Updates the only compatible profile of that SSID when exactly one exists, otherwise
 *          creates a new one. Use profile_service_create() to force a separate profile.
 */
esp_err_t profile_service_save( const char *a_ssid,
                                wifi_auth_mode_t a_auth_mode,
                                const char *a_password,
                                const hotspotter_network_profile_t **a_profile );

/** @brief Create a new profile even when others share the SSID. */
esp_err_t profile_service_create( const char *a_ssid,
                                  wifi_auth_mode_t a_auth_mode,
                                  const char *a_password,
                                  const hotspotter_network_profile_t **a_profile );

/** @brief Replace a profile's password (its learned access points are kept). */
esp_err_t profile_service_set_password( const char *a_profile_id, const char *a_password );

/**
 * @brief Record that a profile joined an access point. The BSSID leaves any other profile,
 *        since an access point belongs to one profile.
 */
esp_err_t profile_service_learn( const char *a_profile_id, const uint8_t a_bssid[ 6 ] );

/** @brief The profile that has joined this exact access point, when still compatible. */
const hotspotter_network_profile_t *profile_service_for_bssid( const uint8_t a_bssid[ 6 ],
                                                               const char *a_ssid,
                                                               wifi_auth_mode_t a_auth_mode );

/** @brief First compatible profile for an SSID/security, or NULL. */
const hotspotter_network_profile_t *profile_service_find( const char *a_ssid,
                                                          wifi_auth_mode_t a_auth_mode );

/** @brief Number of compatible profiles for an SSID/security. */
size_t profile_service_count_for( const char *a_ssid, wifi_auth_mode_t a_auth_mode );

const hotspotter_network_profile_t *profile_service_get( const char *a_profile_id );
esp_err_t profile_service_remove( const char *a_profile_id );
size_t profile_service_count( void );

/** @brief Profile by index (0..count-1); valid until profiles change. */
const hotspotter_network_profile_t *profile_service_at( size_t a_index );

/** @brief Incremented whenever profiles change. */
uint32_t profile_service_generation( void );
