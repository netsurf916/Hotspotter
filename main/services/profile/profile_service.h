/**
    profile_service.h : Hotspotter user network profile service
    Description: JSON-backed network identity and credential records stored in internal LittleFS.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "esp_err.h"
#include "esp_wifi_types_generic.h"

#include <stdbool.h>
#include <stddef.h>

#define HOTSPOTTER_PROFILE_ID_MAX_LENGTH 31U
#define HOTSPOTTER_PROFILE_SSID_MAX_LENGTH 32U
#define HOTSPOTTER_PROFILE_PASSWORD_MAX_LENGTH 64U

typedef struct
{
    char id[ HOTSPOTTER_PROFILE_ID_MAX_LENGTH + 1U ];
    char ssid[ HOTSPOTTER_PROFILE_SSID_MAX_LENGTH + 1U ];
    wifi_auth_mode_t auth_mode;
    char password[ HOTSPOTTER_PROFILE_PASSWORD_MAX_LENGTH + 1U ];
    bool user_added;
} hotspotter_network_profile_t;

esp_err_t profile_service_init( void );

/**
 * Save/update one network profile.
 *
 * If a_profile is non-NULL, it receives a borrowed read-only pointer to the
 * service-owned retained profile. The pointer remains valid until the profile
 * service is mutated.
 */
esp_err_t profile_service_save( const char *a_ssid,
                                wifi_auth_mode_t a_auth_mode,
                                const char *a_password,
                                const hotspotter_network_profile_t **a_profile );

/** Borrow a matching service-owned profile, or NULL when none exists. */
const hotspotter_network_profile_t *profile_service_find( const char *a_ssid,
                                                          wifi_auth_mode_t a_auth_mode );

/** Borrow a service-owned profile by stable ID, or NULL when none exists. */
const hotspotter_network_profile_t *profile_service_get( const char *a_profile_id );

/**
 * Remove one network profile, including its stored credential, by stable ID.
 *
 * Invalidates borrowed profile pointers. Returns ESP_ERR_NOT_FOUND when no profile
 * has that ID. If persisting the removal fails, the profile is retained in memory
 * so the service stays consistent with storage, and the persistence error is returned.
 */
esp_err_t profile_service_remove( const char *a_profile_id );

size_t profile_service_count( void );
