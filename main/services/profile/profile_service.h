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
#define HOTSPOTTER_CREDENTIAL_ID_MAX_LENGTH 31U
#define HOTSPOTTER_PROFILE_CREDENTIAL_MAX_COUNT 4U

typedef struct
{
    char id[ HOTSPOTTER_CREDENTIAL_ID_MAX_LENGTH + 1U ];
    char password[ HOTSPOTTER_PROFILE_PASSWORD_MAX_LENGTH + 1U ];
} hotspotter_network_credential_t;

typedef struct
{
    char id[ HOTSPOTTER_PROFILE_ID_MAX_LENGTH + 1U ];
    char ssid[ HOTSPOTTER_PROFILE_SSID_MAX_LENGTH + 1U ];
    wifi_auth_mode_t auth_mode;
    hotspotter_network_credential_t credentials[ HOTSPOTTER_PROFILE_CREDENTIAL_MAX_COUNT ];
    size_t credential_count;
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

/**
 * Add/deduplicate one credential and optionally return the retained credential.
 *
 * Existing callers may continue using profile_service_save(); this form is
 * used when the exact credential identity matters to characterization.
 */
esp_err_t profile_service_save_credential( const char *a_ssid,
                                           wifi_auth_mode_t a_auth_mode,
                                           const char *a_password,
                                           const hotspotter_network_profile_t **a_profile,
                                           const hotspotter_network_credential_t **a_credential );

/** Borrow a matching service-owned profile, or NULL when none exists. */
const hotspotter_network_profile_t *profile_service_find( const char *a_ssid,
                                                          wifi_auth_mode_t a_auth_mode );

/** Borrow a service-owned profile by stable ID, or NULL when none exists. */
const hotspotter_network_profile_t *profile_service_get( const char *a_profile_id );

/** Borrow one credential from a profile, or NULL when out of range. */
const hotspotter_network_credential_t *
profile_service_credential_at( const hotspotter_network_profile_t *a_profile, size_t a_index );

/** Borrow one credential from a profile by stable credential ID. */
const hotspotter_network_credential_t *
profile_service_credential_find( const hotspotter_network_profile_t *a_profile,
                                 const char *a_credential_id );

esp_err_t profile_service_remove( const char *a_profile_id );

size_t profile_service_count( void );
