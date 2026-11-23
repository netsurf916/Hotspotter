/**
    characterization_service.c : Hotspotter characterization service
    Description: Owns persistent semantic AP state and active characterization orchestration.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "characterization_service.h"

#include "characterization_history.h"

#include "services/connectivity/connectivity_probe.h"
#include "services/connectivity/connectivity_service.h"
#include "services/connectivity/gateway_probe.h"
#include "services/connectivity/ntp_observe.h"
#include "sightings.h"
#include "services/memory/memory.h"
#include "services/gps/gps.h"
#include "services/profile/profile_service.h"
#include "services/storage/log_writer.h"
#include "services/storage/persistent_store.h"
#include "services/time/time_service.h"
#include "services/wireless/wifi_service.h"
#include "esp_log.h"
#include "esp_timer.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define OBSERVATION_MISS_GRACE_SCANS 2U
#define AUTOMATIC_MIN_RSSI_DBM -80
#define AUTOMATIC_RETRY_IMPROVEMENT_DB 4
/*
 * Scheduling window: after each completed passive scan, new automatic attempts may start only
 * within this budget (one nominal 14-channel x 200 ms sweep), keeping scan/characterization
 * time roughly balanced. It never interrupts an attempt that has already started.
 */
#define CHARACTERIZATION_WINDOW_US 2800000LL
/* Per-attempt workflow bounds: association + DHCP, then one HTTPS viability probe. */
#define CHARACTERIZATION_ASSOCIATION_TIMEOUT_US 15000000LL
#define CHARACTERIZATION_PROBE_TIMEOUT_MS 10000U
#define CHARACTERIZATION_INITIAL_CAPACITY 32U
/* Live table ceiling; past it the lowest-priority, longest-unseen inactive entry yields. */
#define CHARACTERIZATION_MAX_ENTRIES 192U
/* A BSSID counts as visible evidence for its profile while heard this recently. */
#define PROFILE_VISIBLE_EVIDENCE_US 8000000LL
/* The gateway camera hint is bounded by its own 2.5 s deadline; this is a backstop. */
#define CAMERA_HINT_GUARD_US 4000000LL
#define SETTINGS_STORE_KEY "char/settings"
#define SETTINGS_VERSION 1U
#define HISTORY_PENDING_INITIAL_CAPACITY 8U

typedef struct
{
    characterization_ap_view_t view;
    bool occupied;
    bool present;
    bool session_active;
    uint8_t missed_scans;
    bool attempted_in_session;
    bool failed_auto_rssi_valid;
    int8_t failed_auto_rssi_dbm;
    bool history_checked;
    /** Profile chosen with Join with profile; used for the next attempt only. */
    char override_profile_id[ HOTSPOTTER_PROFILE_ID_MAX_LENGTH + 1U ];
} characterization_entry_t;

typedef struct
{
    uint32_t version;
    characterization_settings_t settings;
} settings_record_t;

typedef struct
{
    uint8_t bssid[ 6 ];
    char ssid[ HOTSPOTTER_CHARACTERIZATION_SSID_MAX_LENGTH + 1U ];
    wifi_auth_mode_t auth_mode;
    uint8_t status;
    int8_t rssi_dbm;
    characterization_network_config_t network;
    int64_t validated_at;
    bool location_valid;
    double latitude_deg;
    double longitude_deg;
} pending_history_write_t;

static const char *TAG = "characterization";
static characterization_entry_t *entries;
static size_t entry_count;
static size_t entry_capacity;
static size_t *view_order;
static size_t view_count;
static pending_history_write_t *pending_history_writes;
static size_t pending_history_count;
static size_t pending_history_capacity;
static uint32_t scan_generation;
static uint32_t model_generation;
static int64_t characterization_window_deadline_us;
static characterization_settings_t settings = { .auto_check = true, .match_distance_m = 100U };
static bool initialized;

static bool active_request;
static bool active_request_manual;
static int64_t active_request_started_us;
static int64_t active_request_last_poll_us;
static int8_t active_request_rssi_dbm;
static uint8_t active_bssid[ 6 ];
static bool probe_started;
static bool probe_invalidated;
static bool ntp_started;
static bool ntp_done;
static bool camera_started;
static int64_t camera_started_us;
static bool manual_request_pending;
static uint8_t manual_bssid[ 6 ];

static const char *security_label( wifi_auth_mode_t a_mode )
{
    switch( a_mode )
    {
        case WIFI_AUTH_OPEN:
            return "OPEN";
        case WIFI_AUTH_WEP:
            return "WEP";
        case WIFI_AUTH_WPA_PSK:
            return "WPA";
        case WIFI_AUTH_WPA2_PSK:
            return "WPA2";
        case WIFI_AUTH_WPA_WPA2_PSK:
            return "WPA1/2";
        case WIFI_AUTH_WPA3_PSK:
        case WIFI_AUTH_WPA2_WPA3_PSK:
            return "WPA3";
        default:
            return "SECURE";
    }
}

static bool grow_capacity( size_t a_current, size_t a_required, size_t *a_capacity )
{
    if( NULL == a_capacity )
        return false;

    size_t capacity = 0U < a_current ? a_current : CHARACTERIZATION_INITIAL_CAPACITY;
    while( capacity < a_required )
    {
        if( capacity > SIZE_MAX / 2U )
            return false;
        capacity *= 2U;
    }
    *a_capacity = capacity;
    return true;
}

static bool ensure_entry_capacity( size_t a_required )
{
    if( a_required <= entry_capacity )
        return true;

    size_t capacity = 0U;
    if( !grow_capacity( entry_capacity, a_required, &capacity ) )
        return false;

    characterization_entry_t *resized_entries =
        memory_resize( MEMORY_OWNER_CHARACTERIZATION, entries, capacity, sizeof( *entries ) );
    if( NULL == resized_entries )
        return false;
    entries = resized_entries;

    size_t *resized_order =
        memory_resize( MEMORY_OWNER_CHARACTERIZATION, view_order, capacity, sizeof( *view_order ) );
    if( NULL == resized_order )
        return false;
    view_order = resized_order;
    entry_capacity = capacity;
    return true;
}

static bool ensure_pending_history_capacity( size_t a_required )
{
    if( a_required <= pending_history_capacity )
        return true;

    size_t capacity =
        0U < pending_history_capacity ? pending_history_capacity : HISTORY_PENDING_INITIAL_CAPACITY;
    while( capacity < a_required )
    {
        if( capacity > SIZE_MAX / 2U )
            return false;
        capacity *= 2U;
    }

    pending_history_write_t *resized = memory_resize( MEMORY_OWNER_CHARACTERIZATION,
                                                      pending_history_writes,
                                                      capacity,
                                                      sizeof( *pending_history_writes ) );
    if( NULL == resized )
        return false;

    pending_history_writes = resized;
    pending_history_capacity = capacity;
    return true;
}

static characterization_entry_t *find_entry( const uint8_t a_bssid[ 6 ] )
{
    if( NULL == entries || NULL == a_bssid )
        return NULL;

    for( size_t index = 0U; index < entry_count; ++index )
        if( entries[ index ].occupied && 0 == memcmp( entries[ index ].view.bssid,
                                                      a_bssid,
                                                      sizeof( entries[ index ].view.bssid ) ) )
            return &entries[ index ];

    return NULL;
}

/* Admission tier, highest priority first (RFScout Hotspots capacity policy). */
static unsigned entry_tier( const characterization_ap_view_t *a_view )
{
    switch( a_view->credential )
    {
        case CREDENTIAL_NOT_NEEDED:
            return 1U;
        case CREDENTIAL_KNOWN:
        case CREDENTIAL_INFERRED:
            return 2U;
        case CREDENTIAL_AMBIGUOUS:
        case CREDENTIAL_UNMATCHED:
        case CREDENTIAL_NONE:
            return 3U;
        case CREDENTIAL_UNSUPPORTED:
        default:
            return 4U;
    }
}

static characterization_entry_t *allocate_entry( void )
{
    if( entry_count < CHARACTERIZATION_MAX_ENTRIES && ensure_entry_capacity( entry_count + 1U ) )
    {
        characterization_entry_t *entry = &entries[ entry_count++ ];
        memset( entry, 0, sizeof( *entry ) );
        return entry;
    }

    /*
     * Full: recycle an entry not heard in this scan and not being checked, lowest-priority
     * tier first, then the longest unseen. Persistent history and profiles are unaffected.
     */
    characterization_entry_t *victim = NULL;
    for( size_t index = 0U; index < entry_count; ++index )
    {
        characterization_entry_t *entry = &entries[ index ];
        if( entry->present || entry->view.characterization_pending ||
            ( manual_request_pending &&
              0 == memcmp( entry->view.bssid, manual_bssid, sizeof( manual_bssid ) ) ) )
            continue;
        if( NULL == victim || entry_tier( &entry->view ) > entry_tier( &victim->view ) ||
            ( entry_tier( &entry->view ) == entry_tier( &victim->view ) &&
              entry->view.last_observed_us < victim->view.last_observed_us ) )
            victim = entry;
    }
    if( NULL != victim )
        memset( victim, 0, sizeof( *victim ) );
    return victim;
}

static int compare_views( const characterization_ap_view_t *a_left,
                          const characterization_ap_view_t *a_right )
{
    if( a_left->status != a_right->status )
        return a_left->status > a_right->status ? -1 : 1;
    if( a_left->rssi_dbm != a_right->rssi_dbm )
        return a_left->rssi_dbm > a_right->rssi_dbm ? -1 : 1;
    return memcmp( a_left->bssid, a_right->bssid, sizeof( a_left->bssid ) );
}

static void rebuild_order( void )
{
    view_count = 0U;
    for( size_t index = 0U; index < entry_count; ++index )
    {
        if( entries[ index ].occupied && entries[ index ].present )
            view_order[ view_count++ ] = index;
    }

    for( size_t index = 1U; index < view_count; ++index )
    {
        const size_t item = view_order[ index ];
        size_t position = index;
        while( position > 0U && compare_views( &entries[ item ].view,
                                               &entries[ view_order[ position - 1U ] ].view ) < 0 )
        {
            view_order[ position ] = view_order[ position - 1U ];
            --position;
        }
        view_order[ position ] = item;
    }
}

/* True when one of the profile's learned BSSIDs was heard within the last few seconds. */
static bool profile_visible_here( const hotspotter_network_profile_t *a_profile, int64_t a_now )
{
    for( size_t bssid = 0U; bssid < a_profile->bssid_count; ++bssid )
    {
        const characterization_entry_t *entry = find_entry( a_profile->bssids[ bssid ] );
        if( NULL != entry && 0 < entry->view.last_observed_us &&
            a_now - entry->view.last_observed_us <= PROFILE_VISIBLE_EVIDENCE_US )
            return true;
    }
    return false;
}

/* True when the current fix is within Match distance of a learned BSSID's history location. */
static bool profile_near_history( const hotspotter_network_profile_t *a_profile,
                                  const gps_snapshot_t *a_gps )
{
    if( 0U == settings.match_distance_m || NULL == a_gps || !a_gps->location_valid )
        return false;
    for( size_t bssid = 0U; bssid < a_profile->bssid_count; ++bssid )
    {
        characterization_history_entry_t history;
        characterization_network_config_t network;
        if( ESP_OK != characterization_history_detail( a_profile->bssids[ bssid ],
                                                       a_profile->ssid,
                                                       a_profile->auth_mode,
                                                       &history,
                                                       &network ) ||
            !history.location_valid )
            continue;
        /* Distance to the location bounds (zero inside them). */
        const double latitude =
            fmin( fmax( a_gps->latitude_deg, history.min_latitude_deg ), history.max_latitude_deg );
        const double longitude = fmin( fmax( a_gps->longitude_deg, history.min_longitude_deg ),
                                       history.max_longitude_deg );
        const double dy = ( a_gps->latitude_deg - latitude ) * 111320.0;
        const double dx = ( a_gps->longitude_deg - longitude ) * 111320.0 *
                          cos( a_gps->latitude_deg * 0.017453292519943295 );
        if( sqrt( dx * dx + dy * dy ) <= (double)settings.match_distance_m )
            return true;
    }
    return false;
}

/*
 * Resolve which saved profile may be tried on this access point. Exact learned BSSIDs win;
 * otherwise exactly one same-SSID compatible profile with evidence here is inferred. A lone
 * profile that has learned nothing yet (saved for this name, never joined) is inferred too,
 * so a fresh password is tried without first proving itself elsewhere.
 */
static void apply_profile_metadata( characterization_entry_t *a_entry )
{
    if( NULL == a_entry )
        return;
    characterization_ap_view_t *a_view = &a_entry->view;
    memset( a_view->profile_id, 0, sizeof( a_view->profile_id ) );
    a_view->known = false;
    a_view->user_added = false;
    a_view->profile_candidates = 0U;

    const profile_security_t security = profile_service_security( a_view->auth_mode );
    const hotspotter_network_profile_t *chosen = NULL;
    if( PROFILE_SECURITY_NONE == security )
        a_view->credential = CREDENTIAL_NOT_NEEDED;
    else if( PROFILE_SECURITY_UNSUPPORTED == security )
        a_view->credential = CREDENTIAL_UNSUPPORTED;
    else
    {
        a_view->profile_candidates =
            (uint8_t)profile_service_count_for( a_view->ssid, a_view->auth_mode );
        chosen = profile_service_for_bssid( a_view->bssid, a_view->ssid, a_view->auth_mode );
        if( NULL != chosen )
            a_view->credential = CREDENTIAL_KNOWN;
        else if( 0U == a_view->profile_candidates )
            a_view->credential = CREDENTIAL_NONE;
        else
        {
            const int64_t now = esp_timer_get_time();
            gps_snapshot_t gps = { 0 };
            const bool fix = gps_snapshot_get( &gps ) && gps.location_valid;
            size_t with_evidence = 0U;
            const hotspotter_network_profile_t *evidenced = NULL;
            for( size_t index = 0U; index < profile_service_count(); ++index )
            {
                const hotspotter_network_profile_t *profile = profile_service_at( index );
                if( !profile_service_compatible( profile, a_view->ssid, a_view->auth_mode ) )
                    continue;
                const bool evidence =
                    ( 0U == profile->bssid_count && 1U == a_view->profile_candidates ) ||
                    profile_visible_here( profile, now ) ||
                    ( fix && profile_near_history( profile, &gps ) );
                if( evidence )
                {
                    ++with_evidence;
                    evidenced = profile;
                }
            }
            if( 1U == with_evidence )
            {
                a_view->credential = CREDENTIAL_INFERRED;
                chosen = evidenced;
            }
            else
                a_view->credential =
                    0U == with_evidence ? CREDENTIAL_UNMATCHED : CREDENTIAL_AMBIGUOUS;
        }
    }

    /* Join with profile: the chosen profile serves the next attempt. */
    if( '\0' != a_entry->override_profile_id[ 0 ] )
    {
        const hotspotter_network_profile_t *override =
            profile_service_get( a_entry->override_profile_id );
        if( NULL != override &&
            profile_service_compatible( override, a_view->ssid, a_view->auth_mode ) )
            chosen = override;
        else
            memset( a_entry->override_profile_id, 0, sizeof( a_entry->override_profile_id ) );
    }

    if( NULL != chosen )
    {
        snprintf( a_view->profile_id, sizeof( a_view->profile_id ), "%s", chosen->id );
        a_view->known = true;
        a_view->user_added = chosen->user_added;
    }
    a_view->eligible = '\0' != a_view->ssid[ 0 ] &&
                       ( CREDENTIAL_NOT_NEEDED == a_view->credential || NULL != chosen );
}

static void reset_session_attempt_state( characterization_entry_t *a_entry )
{
    if( NULL == a_entry )
        return;

    a_entry->attempted_in_session = false;
    a_entry->failed_auto_rssi_valid = false;
    a_entry->failed_auto_rssi_dbm = 0;
}

static bool automatic_attempt_eligible( const characterization_entry_t *a_entry )
{
    if( !settings.auto_check ||
        ( characterization_history_is_available() && !characterization_history_ready() ) )
        return false;
    /* A chosen profile is for a manual attempt only. */
    if( NULL == a_entry || '\0' != a_entry->override_profile_id[ 0 ] )
        return false;
    if( !a_entry->present || !a_entry->view.eligible || a_entry->view.characterization_pending ||
        a_entry->view.rssi_dbm < AUTOMATIC_MIN_RSSI_DBM )
        return false;

    if( !a_entry->attempted_in_session )
        return true;

    return a_entry->failed_auto_rssi_valid &&
           a_entry->view.rssi_dbm >= a_entry->failed_auto_rssi_dbm + AUTOMATIC_RETRY_IMPROVEMENT_DB;
}

static void update_observation( characterization_entry_t *a_entry,
                                const hotspotter_wifi_ap_t *a_observation,
                                bool a_new_entry )
{
    if( NULL == a_entry || NULL == a_observation )
        return;

    characterization_ap_view_t *view = &a_entry->view;

    /*
     * A hidden SSID is only known on scans where an authoritative AP-originated probe
     * response for this BSSID was overheard; other scans report the beacon's empty SSID.
     * An empty SSID is absence of evidence, not a new identity, so retain the name already
     * established for this BSSID while its security mode is unchanged. A different
     * non-empty SSID (or a security change) is still treated as an identity change.
     */
    const bool ssid_withheld = !a_new_entry && '\0' == a_observation->ssid[ 0 ] &&
                               '\0' != view->ssid[ 0 ] &&
                               a_observation->auth_mode == view->auth_mode;
    const bool identity_changed =
        !a_new_entry && !ssid_withheld &&
        ( a_observation->auth_mode != view->auth_mode ||
          0 != strncmp(
                   view->ssid, a_observation->ssid, HOTSPOTTER_CHARACTERIZATION_SSID_MAX_LENGTH ) );
    if( a_new_entry )
    {
        memset( view, 0, sizeof( *view ) );
        a_entry->session_active = true;
        a_entry->missed_scans = 0U;
        reset_session_attempt_state( a_entry );
        a_entry->history_checked = false;
    }
    else if( identity_changed )
    {
        view->status = CHARACTERIZATION_STATUS_RED;
        view->characterized = false;
        view->captive_portal = false;
        view->characterization_queued = false;
        view->characterization_pending = false;
        memset( &view->network_evidence, 0, sizeof( view->network_evidence ) );
        reset_session_attempt_state( a_entry );
        a_entry->history_checked = false;
        view->last_attempt = ATTEMPT_NONE;
        view->camera_evidence = 0U;
    }

    if( !ssid_withheld )
    {
        memset( view->ssid, 0, sizeof( view->ssid ) );
        memcpy( view->ssid, a_observation->ssid, HOTSPOTTER_CHARACTERIZATION_SSID_MAX_LENGTH );
    }
    memcpy( view->bssid, a_observation->bssid, sizeof( view->bssid ) );
    view->rssi_dbm = a_observation->rssi_dbm;
    view->channel = a_observation->channel;
    view->auth_mode = a_observation->auth_mode;
    view->security_label = security_label( a_observation->auth_mode );
    apply_profile_metadata( a_entry );

    if( !a_entry->history_checked && view->characterized )
        a_entry->history_checked = true;
    else if( !a_entry->history_checked && characterization_history_is_available() )
    {
        characterization_history_snapshot_t historical;
        const esp_err_t history_result =
            characterization_history_load( view->bssid, view->ssid, view->auth_mode, &historical );
        if( ESP_OK == history_result || ESP_ERR_NOT_FOUND == history_result )
            a_entry->history_checked = true;

        if( ESP_OK == history_result && historical.found )
        {
            view->status = (characterization_status_t)historical.status;
            view->characterized = true;
            view->captive_portal = false;
            view->network_evidence = historical.evidence;
            /* A validated history identity marks the AP worth journaling as a sighting. */
        }
    }

    gps_snapshot_t gps;
    if( gps_snapshot_get( &gps ) && gps.location_valid )
    {
        view->last_observed_location_valid = true;
        view->last_observed_latitude_deg = gps.latitude_deg;
        view->last_observed_longitude_deg = gps.longitude_deg;
        /* History adds a location point when this identity's receiver moved 50 m. */
        if( view->characterized )
            (void)characterization_history_observe(
                view->bssid, view->ssid, view->auth_mode, gps.latitude_deg, gps.longitude_deg );
    }
    view->last_observed_us = esp_timer_get_time();
    view->currently_observed = true;
    a_entry->occupied = true;
    a_entry->present = true;
    if( ( view->eligible || view->characterized ) && '\0' != view->ssid[ 0 ] )
        sightings_observe(
            view->bssid, view->ssid, view->auth_mode, view->rssi_dbm, view->channel );
}

static void refresh_observations( void )
{
    hotspotter_wifi_status_t status;
    wifi_service_status( &status );
    if( status.scan_generation == scan_generation )
        return;

    scan_generation = status.scan_generation;
    if( NULL == entries )
        return;

    for( size_t index = 0U; index < entry_count; ++index )
        if( entries[ index ].occupied )
        {
            entries[ index ].present = false;
            entries[ index ].view.currently_observed = false;
        }

    bool matched[ HOTSPOTTER_WIFI_SCAN_MAX_RESULTS ] = { false };
    size_t count = wifi_service_scan_count();
    if( count > HOTSPOTTER_WIFI_SCAN_MAX_RESULTS )
        count = HOTSPOTTER_WIFI_SCAN_MAX_RESULTS;

    for( size_t index = 0U; index < count; ++index )
    {
        const hotspotter_wifi_ap_t *observation = wifi_service_scan_at( index );
        if( NULL == observation )
            continue;

        characterization_entry_t *entry = find_entry( observation->bssid );
        if( NULL == entry )
            continue;

        if( !entry->session_active )
        {
            entry->session_active = true;
            reset_session_attempt_state( entry );
        }
        entry->missed_scans = 0U;
        update_observation( entry, observation, false );
        matched[ index ] = true;
    }

    for( size_t index = 0U; index < count; ++index )
    {
        if( matched[ index ] )
            continue;

        const hotspotter_wifi_ap_t *observation = wifi_service_scan_at( index );
        if( NULL == observation )
            continue;

        characterization_entry_t *entry = allocate_entry();
        if( NULL == entry )
            break;

        update_observation( entry, observation, true );
    }

    for( size_t index = 0U; index < entry_count; ++index )
    {
        characterization_entry_t *entry = &entries[ index ];
        if( !entry->occupied )
            continue;

        if( !entry->present && entry->session_active )
        {
            if( entry->missed_scans < UINT8_MAX )
                ++entry->missed_scans;
            if( entry->missed_scans > OBSERVATION_MISS_GRACE_SCANS )
            {
                entry->session_active = false;
                entry->missed_scans = 0U;
            }
        }

        entry->view.characterization_queued = automatic_attempt_eligible( entry );
    }

    rebuild_order();
    ++model_generation;
    characterization_window_deadline_us = esp_timer_get_time() + CHARACTERIZATION_WINDOW_US;
}

static void refresh_activity_state( void )
{
    connectivity_status_t connectivity = { 0 };
    connectivity_service_status( &connectivity );

    for( size_t index = 0U; index < entry_count; ++index )
    {
        characterization_entry_t *entry = &entries[ index ];
        characterization_ap_view_t *view = &entry->view;
        view->characterization_activity = CHARACTERIZATION_ACTIVITY_NONE;
        view->characterization_threshold_dbm = 0;

        if( !entry->occupied || !entry->present || !view->eligible )
            continue;

        if( view->characterization_pending &&
            0 == memcmp( view->bssid, active_bssid, sizeof( view->bssid ) ) )
        {
            if( CONNECTIVITY_CLIENT_CHARACTERIZATION != connectivity.client &&
                CONNECTIVITY_CLIENT_NONE != connectivity.client )
                view->characterization_activity = CHARACTERIZATION_ACTIVITY_PREEMPTED;
            else if( CONNECTIVITY_CONNECTED != connectivity.state || !ntp_started )
                view->characterization_activity = CHARACTERIZATION_ACTIVITY_JOIN;
            else if( !ntp_done )
                view->characterization_activity = CHARACTERIZATION_ACTIVITY_TIME;
            else if( camera_started )
                view->characterization_activity = CHARACTERIZATION_ACTIVITY_CAMERA;
            else
                view->characterization_activity = CHARACTERIZATION_ACTIVITY_HTTPS;
            continue;
        }

        if( view->characterization_queued )
        {
            view->characterization_activity = CHARACTERIZATION_ACTIVITY_QUEUED;
            continue;
        }

        if( characterization_history_is_available() && !characterization_history_ready() )
        {
            view->characterization_activity = CHARACTERIZATION_ACTIVITY_WAITING_HISTORY;
            continue;
        }

        if( !entry->attempted_in_session && view->rssi_dbm < AUTOMATIC_MIN_RSSI_DBM )
        {
            view->characterization_activity = CHARACTERIZATION_ACTIVITY_SIGNAL_GATE;
            view->characterization_threshold_dbm = AUTOMATIC_MIN_RSSI_DBM;
        }
        else if( entry->failed_auto_rssi_valid )
        {
            const int threshold = entry->failed_auto_rssi_dbm + AUTOMATIC_RETRY_IMPROVEMENT_DB;
            if( view->rssi_dbm < threshold )
            {
                view->characterization_activity = CHARACTERIZATION_ACTIVITY_SIGNAL_GATE;
                view->characterization_threshold_dbm = (int8_t)threshold;
            }
        }
    }
}

static characterization_ap_view_t *find_present_view( const uint8_t a_bssid[ 6 ] )
{
    characterization_entry_t *entry = find_entry( a_bssid );
    return NULL != entry && entry->present ? &entry->view : NULL;
}

static characterization_entry_t *find_next_queued_entry( void )
{
    characterization_entry_t *selected = NULL;
    for( size_t index = 0U; index < entry_count; ++index )
    {
        characterization_entry_t *entry = &entries[ index ];
        if( !entry->occupied || !entry->present || !entry->view.characterization_queued )
            continue;

        if( NULL == selected )
        {
            selected = entry;
            continue;
        }

        if( entry->view.rssi_dbm > selected->view.rssi_dbm ||
            ( entry->view.rssi_dbm == selected->view.rssi_dbm && entry->view.user_added &&
              !selected->view.user_added ) )
            selected = entry;
    }
    return selected;
}

static esp_err_t start_request( characterization_entry_t *a_entry, bool a_manual )
{
    if( NULL == a_entry || !a_entry->present || !a_entry->view.eligible )
        return ESP_ERR_INVALID_STATE;
    if( !a_manual && !automatic_attempt_eligible( a_entry ) )
        return ESP_ERR_INVALID_STATE;
    if( active_request || connectivity_probe_active() )
        return ESP_ERR_INVALID_STATE;

    const esp_err_t result = connectivity_service_request_target(
        CONNECTIVITY_CLIENT_CHARACTERIZATION, a_entry->view.bssid );
    if( ESP_OK != result )
        return result;

    active_request = true;
    active_request_manual = a_manual;
    active_request_started_us = esp_timer_get_time();
    active_request_last_poll_us = active_request_started_us;
    active_request_rssi_dbm = a_entry->view.rssi_dbm;
    probe_started = false;
    probe_invalidated = false;
    ntp_started = false;
    ntp_done = false;
    camera_started = false;
    ntp_observe_reset();
    gateway_probe_reset();
    ++a_entry->view.attempts;
    memcpy( active_bssid, a_entry->view.bssid, sizeof( active_bssid ) );
    if( !a_manual )
        a_entry->attempted_in_session = true;
    a_entry->view.characterization_queued = false;
    a_entry->view.characterization_pending = true;
    return ESP_OK;
}

static bool enqueue_history_write( const pending_history_write_t *a_write )
{
    if( NULL == a_write || !ensure_pending_history_capacity( pending_history_count + 1U ) )
        return false;

    pending_history_writes[ pending_history_count++ ] = *a_write;
    return true;
}

static esp_err_t write_history_snapshot( const pending_history_write_t *a_write )
{
    if( NULL == a_write )
        return ESP_ERR_INVALID_ARG;

    return characterization_history_record( a_write->bssid,
                                            a_write->ssid,
                                            a_write->auth_mode,
                                            a_write->status,
                                            a_write->rssi_dbm,
                                            &a_write->network,
                                            a_write->validated_at,
                                            a_write->location_valid,
                                            a_write->latitude_deg,
                                            a_write->longitude_deg );
}

static void flush_pending_history( void )
{
    if( 0U == pending_history_count || !characterization_history_is_available() )
        return;

    size_t flushed = 0U;
    while( flushed < pending_history_count )
    {
        const esp_err_t result = write_history_snapshot( &pending_history_writes[ flushed ] );
        if( ESP_OK != result )
            break;
        ++flushed;
    }

    if( 0U == flushed )
        return;

    if( flushed < pending_history_count )
        memmove( pending_history_writes,
                 &pending_history_writes[ flushed ],
                 ( pending_history_count - flushed ) * sizeof( *pending_history_writes ) );
    pending_history_count -= flushed;
    ESP_LOGI( TAG, "flushed %u deferred history record(s)", (unsigned)flushed );
}

static void persist_characterization( const characterization_ap_view_t *a_view,
                                      const characterization_network_config_t *a_network )
{
    if( NULL == a_view || NULL == a_network )
        return;

    pending_history_write_t write;
    memset( &write, 0, sizeof( write ) );
    memcpy( write.bssid, a_view->bssid, sizeof( write.bssid ) );
    snprintf( write.ssid, sizeof( write.ssid ), "%s", a_view->ssid );
    write.auth_mode = a_view->auth_mode;
    write.status = (uint8_t)a_view->status;
    write.rssi_dbm = a_view->rssi_dbm;
    write.network = *a_network;

    time_t epoch = 0;
    write.validated_at = time_service_get( &epoch ) ? (int64_t)epoch : 0LL;

    gps_snapshot_t gps;
    if( gps_snapshot_get( &gps ) && gps.location_valid )
    {
        write.location_valid = true;
        write.latitude_deg = gps.latitude_deg;
        write.longitude_deg = gps.longitude_deg;
    }

    const esp_err_t result = write_history_snapshot( &write );
    if( ESP_OK == result )
        return;

    if( enqueue_history_write( &write ) )
        ESP_LOGW( TAG,
                  "history write deferred for %02X:%02X:%02X:%02X:%02X:%02X: %s",
                  write.bssid[ 0 ],
                  write.bssid[ 1 ],
                  write.bssid[ 2 ],
                  write.bssid[ 3 ],
                  write.bssid[ 4 ],
                  write.bssid[ 5 ],
                  esp_err_to_name( result ) );
    else
        ESP_LOGE( TAG,
                  "history write lost after persistence and PSRAM queue failure for "
                  "%02X:%02X:%02X:%02X:%02X:%02X",
                  write.bssid[ 0 ],
                  write.bssid[ 1 ],
                  write.bssid[ 2 ],
                  write.bssid[ 3 ],
                  write.bssid[ 4 ],
                  write.bssid[ 5 ] );
}

static void record_active_auto_failure( characterization_entry_t *a_entry )
{
    if( NULL == a_entry || active_request_manual )
        return;

    a_entry->failed_auto_rssi_valid = true;
    a_entry->failed_auto_rssi_dbm = active_request_rssi_dbm;
}

static void log_check_event( const characterization_ap_view_t *a_view,
                             characterization_attempt_t a_attempt );

static void finish_active_request( characterization_ap_view_t *a_view,
                                   characterization_attempt_t a_attempt )
{
    if( NULL != a_view )
    {
        a_view->characterization_pending = false;
        a_view->last_attempt = a_attempt;
        a_view->last_attempt_us = esp_timer_get_time();
        log_check_event( a_view, a_attempt );
        characterization_entry_t *entry = find_entry( a_view->bssid );
        if( NULL != entry )
            memset( entry->override_profile_id, 0, sizeof( entry->override_profile_id ) );
    }
    if( gateway_probe_active() )
        gateway_probe_cancel();

    connectivity_service_release( CONNECTIVITY_CLIENT_CHARACTERIZATION );
    if( !connectivity_probe_active() )
        (void)connectivity_probe_reset();

    active_request = false;
    active_request_manual = false;
    active_request_started_us = 0LL;
    active_request_last_poll_us = 0LL;
    active_request_rssi_dbm = 0;
    probe_started = false;
    probe_invalidated = false;
    ntp_started = false;
    ntp_done = false;
    camera_started = false;
    memset( active_bssid, 0, sizeof( active_bssid ) );
    rebuild_order();
    ++model_generation;
}

/* One "hotspot" log line per finished check: no SSID, client address or public IP. */
static void log_check_event( const characterization_ap_view_t *a_view,
                             characterization_attempt_t a_attempt )
{
    if( !log_writer_is_active() )
        return;
    log_record_t record;
    if( !log_begin( &record, "hotspot" ) )
        return;
    char bssid[ 18 ];
    snprintf( bssid,
              sizeof( bssid ),
              "%02X:%02X:%02X:%02X:%02X:%02X",
              a_view->bssid[ 0 ],
              a_view->bssid[ 1 ],
              a_view->bssid[ 2 ],
              a_view->bssid[ 3 ],
              a_view->bssid[ 4 ],
              a_view->bssid[ 5 ] );
    (void)log_str( &record, "bssid", bssid );
    (void)log_int( &record, "channel", a_view->channel );
    (void)log_int( &record, "rssi", a_view->rssi_dbm );
    (void)log_str( &record, "security", a_view->security_label );
    (void)log_str( &record, "outcome", characterization_attempt_label( a_attempt ) );
    (void)log_bool( &record, "manual", active_request_manual );
    (void)log_bool( &record, "ntp", ntp_done );
    if( 0U != a_view->camera_evidence )
        (void)log_uint( &record, "camera_evidence", a_view->camera_evidence );
    if( 0 != a_view->last_attempt_reason )
        (void)log_int( &record, "reason", a_view->last_attempt_reason );
    (void)log_end( &record );
}

/**
 * One diagnostic line per finished attempt so outcomes are visible on the serial console.
 * Logs BSSID and outcome only; SSIDs, credentials and network addresses are not logged.
 */
static void log_attempt_outcome( const char *a_outcome, const char *a_detail )
{
    ESP_LOGI( TAG,
              "%s attempt %02X:%02X:%02X:%02X:%02X:%02X: %s%s%s",
              active_request_manual ? "manual" : "automatic",
              active_bssid[ 0 ],
              active_bssid[ 1 ],
              active_bssid[ 2 ],
              active_bssid[ 3 ],
              active_bssid[ 4 ],
              active_bssid[ 5 ],
              a_outcome,
              NULL != a_detail ? " - " : "",
              NULL != a_detail ? a_detail : "" );
}

static void poll_active_request( void )
{
    if( !active_request )
        return;

    characterization_entry_t *entry = find_entry( active_bssid );
    characterization_ap_view_t *view = NULL != entry && entry->present ? &entry->view : NULL;
    if( NULL == view )
    {
        log_attempt_outcome( "ended", "AP no longer observed" );
        finish_active_request( NULL != entry ? &entry->view : NULL, ATTEMPT_ABORTED );
        return;
    }

    if( !view->eligible )
    {
        /* Credentials were removed mid-attempt; do not join or record without them. */
        log_attempt_outcome( "ended", "AP no longer eligible" );
        finish_active_request( view, ATTEMPT_ABORTED );
        return;
    }

    const int64_t now = esp_timer_get_time();
    connectivity_status_t connectivity;
    connectivity_service_status( &connectivity );

    if( CONNECTIVITY_CLIENT_CHARACTERIZATION != connectivity.client )
    {
        /* Time spent preempted by another client does not count against the association bound. */
        if( 0LL < active_request_last_poll_us )
            active_request_started_us += now - active_request_last_poll_us;
        active_request_last_poll_us = now;
        if( probe_started )
            probe_invalidated = true;
        return;
    }

    active_request_last_poll_us = now;

    connectivity_probe_status_t probe = { 0 };
    bool probe_terminal = false;
    if( probe_invalidated )
    {
        if( connectivity_probe_active() )
            return;

        (void)connectivity_probe_reset();
        probe_started = false;
        probe_invalidated = false;
    }
    else if( probe_started )
    {
        connectivity_probe_status( &probe );
        probe_terminal =
            CONNECTIVITY_PROBE_SUCCEEDED == probe.state || CONNECTIVITY_PROBE_FAILED == probe.state;
    }

    if( !ntp_started && now - active_request_started_us >= CHARACTERIZATION_ASSOCIATION_TIMEOUT_US )
    {
        /*
         * Association/DHCP did not complete within the workflow bound (for example a
         * network that associates but never answers DHCP). Without this the request would
         * hold the radio indefinitely and stop all passive scanning. This is attempt
         * evidence only, like any other association failure.
         */
        log_attempt_outcome( "failed", "association/DHCP timed out" );
        record_active_auto_failure( entry );
        view->last_attempt_reason = 0;
        finish_active_request( view, ATTEMPT_TIMED_OUT );
        return;
    }

    if( CONNECTIVITY_FAILED == connectivity.state ||
        CONNECTIVITY_UNAVAILABLE == connectivity.state )
    {
        /*
         * Association failure is attempt evidence only. Preserve any prior
         * validated green/yellow state and simply end this attempt.
         */
        hotspotter_wifi_status_t failed_wifi;
        wifi_service_status( &failed_wifi );
        char detail[ 80 ];
        if( CONNECTIVITY_UNAVAILABLE == connectivity.state )
            snprintf( detail, sizeof( detail ), "target unavailable" );
        else
            snprintf( detail,
                      sizeof( detail ),
                      "association failed (%s, Wi-Fi reason %ld)",
                      esp_err_to_name( connectivity.error ),
                      (long)failed_wifi.disconnect_reason );
        log_attempt_outcome( "failed", detail );
        record_active_auto_failure( entry );
        view->last_attempt_reason = failed_wifi.disconnect_reason;
        finish_active_request( view, ATTEMPT_JOIN_FAILED );
        return;
    }

    if( CONNECTIVITY_CONNECTED != connectivity.state )
        return;

    /* Observational NTP first: it also gives a clockless device dates for the TLS check. */
    if( !ntp_started )
    {
        ntp_started = true;
        if( ESP_OK != ntp_observe_start() )
            ntp_done = true;
        return;
    }
    if( !ntp_done )
    {
        if( ntp_observe_active() )
            return;
        ntp_done = true;
        ntp_observe_result_t ntp;
        ntp_observe_result( &ntp );
        if( NTP_OBSERVE_SUCCEEDED == ntp.state && !time_service_valid() )
            (void)time_service_offer( (time_t)ntp.epoch, TIME_SOURCE_NETWORK );
    }

    if( !probe_started )
    {
        (void)connectivity_probe_reset();

        const esp_err_t probe_result =
            connectivity_probe_start( CHARACTERIZATION_PROBE_TIMEOUT_MS );
        if( ESP_OK != probe_result )
        {
            log_attempt_outcome( "failed", esp_err_to_name( probe_result ) );
            record_active_auto_failure( entry );
            finish_active_request( view, ATTEMPT_ABORTED );
            return;
        }
        probe_started = true;
        return;
    }

    if( !probe_terminal )
    {
        connectivity_probe_status( &probe );
        if( CONNECTIVITY_PROBE_RUNNING == probe.state || CONNECTIVITY_PROBE_IDLE == probe.state )
            return;
    }

    /* After a LIMITED result: one bounded HEAD to the gateway for the camera hint. */
    if( CONNECTIVITY_PROBE_FAILED == probe.state )
    {
        hotspotter_wifi_status_t joined;
        wifi_service_status( &joined );
        if( !camera_started && 0U != joined.ipv4_gateway &&
            ( joined.ipv4_gateway & joined.ipv4_netmask ) ==
                ( joined.ipv4_address & joined.ipv4_netmask ) &&
            ESP_OK == gateway_probe_start( joined.ipv4_gateway, view->bssid ) )
        {
            camera_started = true;
            camera_started_us = now;
            return;
        }
        if( camera_started && gateway_probe_active() )
        {
            /* The probe ends within its own deadline; never tear the station down under it. */
            if( now - camera_started_us >= CAMERA_HINT_GUARD_US )
                gateway_probe_cancel();
            return;
        }
    }

    if( CONNECTIVITY_PROBE_SUCCEEDED == probe.state )
    {
        view->status = CHARACTERIZATION_STATUS_GREEN;
        view->characterized = true;
        view->captive_portal = false;
        log_attempt_outcome( "GREEN", NULL );
    }
    else if( CONNECTIVITY_PROBE_FAILED == probe.state )
    {
        /*
         * Association + DHCP succeeded, but verified normal HTTPS did not.
         * This is a meaningful restricted/limited characterization.
         */
        view->status = CHARACTERIZATION_STATUS_YELLOW;
        view->characterized = true;
        view->captive_portal = false;
        char detail[ 80 ];
        snprintf( detail,
                  sizeof( detail ),
                  "HTTPS %s, HTTP %d",
                  esp_err_to_name( probe.error ),
                  probe.http_status );
        log_attempt_outcome( "YELLOW", detail );
    }

    const bool green = CONNECTIVITY_PROBE_SUCCEEDED == probe.state;
    if( view->characterized )
    {
        entry->attempted_in_session = true;
        entry->failed_auto_rssi_valid = false;
        hotspotter_wifi_status_t wifi;
        wifi_service_status( &wifi );
        characterization_network_config_t network = {
            .client_ip = wifi.ipv4_address,
            .netmask = wifi.ipv4_netmask,
            .gateway = wifi.ipv4_gateway,
            .dns_main = wifi.dns_main,
            .dns_backup = wifi.dns_backup,
            .dns_fallback = wifi.dns_fallback,
            .channel = view->channel,
        };
        ntp_observe_result_t ntp;
        ntp_observe_result( &ntp );
        network.ntp_valid = NTP_OBSERVE_SUCCEEDED == ntp.state;
        network.ntp_epoch = ntp.epoch;
        network.ntp_delta_valid = network.ntp_valid && ntp.delta_valid;
        network.ntp_delta_s = ntp.delta_s;
        view->camera_evidence = 0U;
        if( camera_started )
        {
            gateway_probe_result_t camera;
            gateway_probe_result( &camera );
            view->camera_evidence = camera.camera_evidence;
            network.camera_evidence = camera.camera_evidence;
        }
        /* A secured join teaches its profile this access point. */
        if( CREDENTIAL_NOT_NEEDED != view->credential && '\0' != view->profile_id[ 0 ] &&
            ESP_OK == profile_service_learn( view->profile_id, view->bssid ) )
            view->credential = CREDENTIAL_KNOWN;
        snprintf( network.public_ip, sizeof( network.public_ip ), "%s", probe.public_ip );
        snprintf( network.cloudflare_colo,
                  sizeof( network.cloudflare_colo ),
                  "%s",
                  probe.cloudflare_colo );
        /* Still associated here; the gateway was resolved by the probe's own traffic. */
        network.gateway_mac_valid = ESP_OK == wifi_service_get_gateway_mac( network.gateway_mac );
        characterization_history_network_evidence( &network, &view->network_evidence );
        persist_characterization( view, &network );
    }

    finish_active_request( view, green ? ATTEMPT_GREEN : ATTEMPT_YELLOW );
}

static void load_settings( void )
{
    settings_record_t record;
    size_t length = 0U;
    if( ESP_OK == system_store_read( SETTINGS_STORE_KEY, &record, sizeof( record ), &length ) &&
        sizeof( record ) == length && SETTINGS_VERSION == record.version &&
        record.settings.match_distance_m <= 2000U )
        settings = record.settings;
}

esp_err_t characterization_service_init( void )
{
    entries = NULL;
    view_order = NULL;
    pending_history_writes = NULL;
    entry_count = 0U;
    entry_capacity = 0U;
    view_count = 0U;
    pending_history_count = 0U;
    pending_history_capacity = 0U;
    if( !ensure_entry_capacity( CHARACTERIZATION_INITIAL_CAPACITY ) )
    {
        (void)memory_release_owner( MEMORY_OWNER_CHARACTERIZATION );
        entries = NULL;
        view_order = NULL;
        return ESP_ERR_NO_MEM;
    }
    scan_generation = UINT32_MAX;
    characterization_window_deadline_us = 0LL;
    load_settings();
    active_request = false;
    active_request_manual = false;
    active_request_started_us = 0LL;
    active_request_last_poll_us = 0LL;
    active_request_rssi_dbm = 0;
    probe_started = false;
    probe_invalidated = false;
    memset( active_bssid, 0, sizeof( active_bssid ) );
    manual_request_pending = false;
    memset( manual_bssid, 0, sizeof( manual_bssid ) );
    (void)characterization_history_init();
    initialized = true;

    const esp_err_t result = wifi_service_passive_scan_start();
    return ESP_OK == result || ESP_ERR_INVALID_STATE == result ? ESP_OK : result;
}

void characterization_service_poll( void )
{
    if( !initialized )
        return;

    characterization_history_poll();
    flush_pending_history();
    gateway_probe_poll();
    refresh_observations();
    poll_active_request();

    const int64_t now = esp_timer_get_time();
    connectivity_status_t connectivity;
    connectivity_service_status( &connectivity );
    const bool radio_owned_by_other_client =
        CONNECTIVITY_CLIENT_NONE != connectivity.client &&
        CONNECTIVITY_CLIENT_CHARACTERIZATION != connectivity.client &&
        ( CONNECTIVITY_CONNECTING == connectivity.state ||
          CONNECTIVITY_CONNECTED == connectivity.state );

    if( !radio_owned_by_other_client && !active_request && !wifi_service_scan_active() &&
        manual_request_pending )
    {
        characterization_entry_t *entry = find_entry( manual_bssid );
        if( NULL == entry || !entry->present || !entry->view.eligible )
        {
            if( NULL != entry )
                entry->view.characterization_queued = automatic_attempt_eligible( entry );
            manual_request_pending = false;
            memset( manual_bssid, 0, sizeof( manual_bssid ) );
        }
        else if( ESP_OK == start_request( entry, true ) )
        {
            manual_request_pending = false;
            memset( manual_bssid, 0, sizeof( manual_bssid ) );
            refresh_activity_state();
            return;
        }
    }

    if( !radio_owned_by_other_client && !active_request && !wifi_service_scan_active() &&
        now < characterization_window_deadline_us )
    {
        characterization_entry_t *next = find_next_queued_entry();
        if( NULL != next )
        {
            (void)start_request( next, false );
            refresh_activity_state();
            return;
        }
    }

    if( !radio_owned_by_other_client && !active_request && !wifi_service_scan_active() )
        (void)wifi_service_passive_scan_start();

    refresh_activity_state();
}

size_t characterization_service_access_point_count( void )
{
    return view_count;
}

const characterization_ap_view_t *characterization_service_access_point_at( size_t a_index )
{
    if( NULL == entries || a_index >= view_count )
        return NULL;
    return &entries[ view_order[ a_index ] ].view;
}

const characterization_ap_view_t *
characterization_service_access_point_find( const uint8_t a_bssid[ 6 ] )
{
    return find_present_view( a_bssid );
}

size_t characterization_service_known_access_point_count( void )
{
    /*
     * Every slot below entry_count is occupied: allocate_entry() hands out (or
     * recycles) a slot and refresh_observations() populates it immediately.
     * Indexing is therefore direct, which keeps per-frame UI iteration O(n)
     * instead of O(n^2) as the retained set grows.
     */
    return NULL != entries ? entry_count : 0U;
}

const characterization_ap_view_t *characterization_service_known_access_point_at( size_t a_index )
{
    if( NULL == entries || a_index >= entry_count || !entries[ a_index ].occupied )
        return NULL;
    return &entries[ a_index ].view;
}

uint32_t characterization_service_generation( void )
{
    return model_generation;
}

const characterization_ap_view_t *
characterization_service_known_access_point_find( const uint8_t a_bssid[ 6 ] )
{
    characterization_entry_t *entry = find_entry( a_bssid );
    return NULL != entry ? &entry->view : NULL;
}

void characterization_service_profiles_changed( void )
{
    if( NULL == entries )
        return;

    for( size_t index = 0U; index < entry_count; ++index )
    {
        characterization_entry_t *entry = &entries[ index ];
        if( !entry->occupied )
            continue;

        apply_profile_metadata( entry );
        /* Removed credentials withdraw queued work; an active attempt ends on its next poll. */
        if( !entry->view.eligible )
            entry->view.characterization_queued = false;
    }

    if( manual_request_pending )
    {
        const characterization_entry_t *manual = find_entry( manual_bssid );
        if( NULL == manual || !manual->view.eligible )
        {
            manual_request_pending = false;
            memset( manual_bssid, 0, sizeof( manual_bssid ) );
        }
    }

    rebuild_order();
    ++model_generation;
}

esp_err_t characterization_service_request( const uint8_t a_bssid[ 6 ] )
{
    if( !initialized || NULL == a_bssid )
        return ESP_ERR_INVALID_ARG;

    characterization_entry_t *entry = find_entry( a_bssid );
    if( NULL == entry || !entry->present )
        return ESP_ERR_NOT_FOUND;
    if( !entry->view.eligible )
        return ESP_ERR_INVALID_STATE;

    if( active_request || connectivity_probe_active() )
    {
        if( manual_request_pending && 0 != memcmp( manual_bssid, a_bssid, sizeof( manual_bssid ) ) )
        {
            characterization_entry_t *superseded = find_entry( manual_bssid );
            if( NULL != superseded )
                superseded->view.characterization_queued = automatic_attempt_eligible( superseded );
        }

        manual_request_pending = true;
        memcpy( manual_bssid, a_bssid, sizeof( manual_bssid ) );
        entry->view.characterization_queued = true;
        return ESP_OK;
    }

    return start_request( entry, true );
}

bool characterization_service_busy( void )
{
    return active_request || connectivity_probe_active();
}

esp_err_t characterization_service_request_with_profile( const uint8_t a_bssid[ 6 ],
                                                         const char *a_profile_id )
{
    characterization_entry_t *entry = find_entry( a_bssid );
    const hotspotter_network_profile_t *profile = profile_service_get( a_profile_id );
    if( NULL == entry || NULL == profile )
        return ESP_ERR_NOT_FOUND;
    if( !profile_service_compatible( profile, entry->view.ssid, entry->view.auth_mode ) )
        return ESP_ERR_INVALID_ARG;
    snprintf( entry->override_profile_id, sizeof( entry->override_profile_id ), "%s", profile->id );
    apply_profile_metadata( entry );
    ++model_generation;
    const esp_err_t result = characterization_service_request( a_bssid );
    if( ESP_OK != result )
    {
        memset( entry->override_profile_id, 0, sizeof( entry->override_profile_id ) );
        apply_profile_metadata( entry );
    }
    return result;
}

void characterization_service_settings( characterization_settings_t *a_settings )
{
    if( NULL != a_settings )
        *a_settings = settings;
}

esp_err_t characterization_service_set_settings( const characterization_settings_t *a_settings )
{
    if( NULL == a_settings || a_settings->match_distance_m > 2000U )
        return ESP_ERR_INVALID_ARG;
    const settings_record_t record = { .version = SETTINGS_VERSION, .settings = *a_settings };
    const esp_err_t result = system_store_write( SETTINGS_STORE_KEY, &record, sizeof( record ) );
    if( ESP_OK != result )
        return result;
    settings = *a_settings;
    characterization_service_profiles_changed();
    return ESP_OK;
}

const char *characterization_credential_label( characterization_credential_t a_credential )
{
    switch( a_credential )
    {
        case CREDENTIAL_NOT_NEEDED:
            return "No password";
        case CREDENTIAL_KNOWN:
            return "Known";
        case CREDENTIAL_INFERRED:
            return "Inferred";
        case CREDENTIAL_AMBIGUOUS:
            return "Pick password";
        case CREDENTIAL_UNMATCHED:
            return "Pick password";
        case CREDENTIAL_NONE:
            return "Needs password";
        case CREDENTIAL_UNSUPPORTED:
        default:
            return "Unsupported";
    }
}

const char *characterization_attempt_label( characterization_attempt_t a_attempt )
{
    switch( a_attempt )
    {
        case ATTEMPT_GREEN:
            return "Internet";
        case ATTEMPT_YELLOW:
            return "Limited";
        case ATTEMPT_JOIN_FAILED:
            return "Join failed";
        case ATTEMPT_TIMED_OUT:
            return "Timed out";
        case ATTEMPT_ABORTED:
            return "Stopped";
        case ATTEMPT_NONE:
        default:
            return "Not checked";
    }
}
