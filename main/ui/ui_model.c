/**
    ui_model.c : Presentation models for the Nearby and Hotspots views
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "ui_model.h"
#include "ui_theme.h"

#include "services/characterization/characterization_grouping.h"
#include "services/memory/memory.h"
#include "services/storage/persistent_store.h"
#include "services/wireless/oui_database.h"

#include "esp_timer.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LIVE_REFRESH_INTERVAL_US 1000000LL
#define HOTSPOT_REFRESH_INTERVAL_US 5000000LL
#define LIVE_SETTINGS_STORE_KEY "ui/wifi"
#define LIVE_SETTINGS_VERSION 1U
#define LIVE_DEFAULT_RETENTION_SECONDS 90U
#define LIVE_DEFAULT_RETENTION_DISTANCE_M 150U
#define DEG_TO_RAD 0.017453292519943295
#define RAD_TO_DEG 57.29577951308232
#define METERS_PER_DEGREE_LATITUDE 111320.0
#define EARTH_RADIUS_M 6371000.0

typedef struct
{
    uint8_t bssid[ 6 ];
    uint16_t cluster;
    uint16_t cluster_count;
} live_assignment_t;

typedef struct
{
    uint32_t version;
    live_settings_t settings;
} live_settings_record_t;

/* Grouping scratch shared by both rebuilds (main task only). */
static characterization_group_member_t *grouping_members;
static characterization_group_cluster_t *grouping_clusters;
static size_t grouping_capacity;

static live_settings_t live_settings;
static bool live_settings_loaded;
static live_network_t *live_rows;
static size_t live_row_capacity;
static size_t live_count;
static const characterization_ap_view_t **live_aps;
static live_assignment_t *live_assignments;
static size_t live_assignment_capacity;
static size_t live_assignment_count;
static uint32_t live_generation;
static uint32_t live_model_seen;
static int64_t live_refreshed_us;
static bool live_built;

static characterization_history_entry_t *hotspot_rows;
static size_t hotspot_row_capacity;
static size_t hotspot_count;
static uint16_t *hotspot_row_cluster;
static size_t *hotspot_order;
static size_t hotspot_index_capacity;
static hotspot_group_t *hotspot_groups;
static size_t hotspot_group_capacity;
static size_t hotspot_group_count;
static uint32_t hotspot_generation;
static int64_t hotspot_refreshed_us;
static bool hotspot_built;

/* ---------- capacity helpers ---------- */

static bool
grow( void **a_pointer, size_t *a_capacity, size_t a_required, size_t a_minimum, size_t a_size )
{
    if( a_required <= *a_capacity )
        return true;
    size_t capacity = 0U < *a_capacity ? *a_capacity : a_minimum;
    while( capacity < a_required )
    {
        if( capacity > SIZE_MAX / 2U )
            return false;
        capacity *= 2U;
    }
    void *resized = memory_resize( MEMORY_OWNER_UI, *a_pointer, capacity, a_size );
    if( NULL == resized )
        return false;
    *a_pointer = resized;
    *a_capacity = capacity;
    return true;
}

static bool ensure_grouping( size_t a_required )
{
    size_t capacity = grouping_capacity;
    if( !grow(
            (void **)&grouping_members, &capacity, a_required, 16U, sizeof( *grouping_members ) ) )
        return false;
    size_t cluster_capacity = grouping_capacity;
    if( !grow( (void **)&grouping_clusters,
               &cluster_capacity,
               capacity,
               16U,
               sizeof( *grouping_clusters ) ) )
        return false;
    grouping_capacity = capacity < cluster_capacity ? capacity : cluster_capacity;
    return true;
}

static size_t partition_run( size_t a_count )
{
    size_t clusters =
        characterization_grouping_partition( grouping_members, a_count, grouping_clusters );
    if( 0U == clusters )
    {
        clusters = 1U;
        for( size_t member = 0U; member < a_count; ++member )
            grouping_members[ member ].cluster = 0U;
    }
    return clusters;
}

/* ---------- live ---------- */

static void load_live_settings( void )
{
    live_settings = ( live_settings_t ){
        .retention_seconds = LIVE_DEFAULT_RETENTION_SECONDS,
        .retention_distance_m = LIVE_DEFAULT_RETENTION_DISTANCE_M,
    };
    live_settings_record_t record;
    size_t length = 0U;
    if( ESP_OK ==
            system_store_read( LIVE_SETTINGS_STORE_KEY, &record, sizeof( record ), &length ) &&
        sizeof( record ) == length && LIVE_SETTINGS_VERSION == record.version &&
        0U < record.settings.retention_seconds && 0U < record.settings.retention_distance_m )
        live_settings = record.settings;
    live_settings_loaded = true;
}

void live_model_settings( live_settings_t *a_settings )
{
    if( !live_settings_loaded )
        load_live_settings();
    if( NULL != a_settings )
        *a_settings = live_settings;
}

void live_model_set_settings( const live_settings_t *a_settings )
{
    if( NULL == a_settings || 0U == a_settings->retention_seconds ||
        0U == a_settings->retention_distance_m )
        return;
    live_settings = *a_settings;
    const live_settings_record_t record = { .version = LIVE_SETTINGS_VERSION,
                                            .settings = live_settings };
    (void)system_store_write( LIVE_SETTINGS_STORE_KEY, &record, sizeof( record ) );
    live_model_refresh( true );
}

static bool retained( const characterization_ap_view_t *a_ap )
{
    if( NULL == a_ap )
        return false;
    if( a_ap->currently_observed )
        return true;
    const int64_t now = esp_timer_get_time();
    if( a_ap->last_observed_us <= 0 ||
        now - a_ap->last_observed_us > (int64_t)live_settings.retention_seconds * 1000000LL )
        return false;
    gps_snapshot_t gps;
    if( !a_ap->last_observed_location_valid || !gps_snapshot_get( &gps ) || !gps.location_valid )
        return true;
    const double latitude_delta_m =
        ( gps.latitude_deg - a_ap->last_observed_latitude_deg ) * METERS_PER_DEGREE_LATITUDE;
    const double average_latitude_rad =
        ( gps.latitude_deg + a_ap->last_observed_latitude_deg ) * 0.5 * DEG_TO_RAD;
    const double longitude_delta_m = ( gps.longitude_deg - a_ap->last_observed_longitude_deg ) *
                                     METERS_PER_DEGREE_LATITUDE * cos( average_latitude_rad );
    const double limit = (double)live_settings.retention_distance_m;
    return latitude_delta_m * latitude_delta_m + longitude_delta_m * longitude_delta_m <=
           limit * limit;
}

static bool better_representative( const characterization_ap_view_t *a_candidate,
                                   const characterization_ap_view_t *a_current )
{
    if( NULL == a_current )
        return true;
    if( a_candidate->currently_observed != a_current->currently_observed )
        return a_candidate->currently_observed;
    if( a_candidate->status != a_current->status )
        return a_candidate->status > a_current->status;
    return a_candidate->rssi_dbm > a_current->rssi_dbm;
}

static int compare_group_aps( const void *a_left, const void *a_right )
{
    const characterization_ap_view_t *left = *(const characterization_ap_view_t *const *)a_left;
    const characterization_ap_view_t *right = *(const characterization_ap_view_t *const *)a_right;
    const int ssid_order = strcmp( left->ssid, right->ssid );
    if( 0 != ssid_order )
        return ssid_order;
    if( left->auth_mode != right->auth_mode )
        return left->auth_mode < right->auth_mode ? -1 : 1;
    return memcmp( left->bssid, right->bssid, sizeof( left->bssid ) );
}

static int compare_assignments( const void *a_left, const void *a_right )
{
    return memcmp( ( (const live_assignment_t *)a_left )->bssid,
                   ( (const live_assignment_t *)a_right )->bssid,
                   6U );
}

static const live_assignment_t *assignment_of( const uint8_t a_bssid[ 6 ] )
{
    if( NULL == a_bssid || 0U == live_assignment_count )
        return NULL;
    live_assignment_t key;
    memcpy( key.bssid, a_bssid, sizeof( key.bssid ) );
    return bsearch( &key,
                    live_assignments,
                    live_assignment_count,
                    sizeof( *live_assignments ),
                    compare_assignments );
}

static uint16_t cluster_of( const characterization_ap_view_t *a_ap )
{
    const live_assignment_t *assignment = NULL != a_ap ? assignment_of( a_ap->bssid ) : NULL;
    return NULL != assignment ? assignment->cluster : UI_MODEL_CLUSTER_NONE;
}

static bool same_network( const characterization_ap_view_t *a_candidate,
                          const characterization_ap_view_t *a_reference,
                          uint16_t a_cluster )
{
    return NULL != a_candidate && NULL != a_reference && retained( a_candidate ) &&
           a_candidate->auth_mode == a_reference->auth_mode &&
           0 == strcmp( a_candidate->ssid, a_reference->ssid ) &&
           cluster_of( a_candidate ) == a_cluster;
}

static int compare_live_rows( const void *a_left, const void *a_right )
{
    const live_network_t *left = a_left;
    const live_network_t *right = a_right;
    const characterization_ap_view_t *left_ap =
        characterization_service_known_access_point_find( left->representative_bssid );
    const characterization_ap_view_t *right_ap =
        characterization_service_known_access_point_find( right->representative_bssid );
    if( NULL == left_ap || NULL == right_ap )
        return NULL != left_ap ? -1 : ( NULL != right_ap ? 1 : 0 );
    if( left_ap->currently_observed != right_ap->currently_observed )
        return left_ap->currently_observed ? -1 : 1;
    if( left_ap->status != right_ap->status )
        return left_ap->status > right_ap->status ? -1 : 1;
    if( left_ap->rssi_dbm != right_ap->rssi_dbm )
        return left_ap->rssi_dbm > right_ap->rssi_dbm ? -1 : 1;
    const int ssid_order = strcmp( left_ap->ssid, right_ap->ssid );
    if( 0 != ssid_order )
        return ssid_order;
    return memcmp( left_ap->bssid, right_ap->bssid, sizeof( left_ap->bssid ) );
}

static void rebuild_live( void )
{
    live_count = 0U;
    live_assignment_count = 0U;
    const size_t ap_count = characterization_service_known_access_point_count();
    const size_t required = 0U < ap_count ? ap_count : 1U;
    size_t aps_capacity = live_assignment_capacity;
    if( !grow( (void **)&live_rows, &live_row_capacity, required, 16U, sizeof( *live_rows ) ) ||
        !grow( (void **)&live_aps, &aps_capacity, required, 16U, sizeof( *live_aps ) ) ||
        !grow( (void **)&live_assignments,
               &live_assignment_capacity,
               aps_capacity,
               16U,
               sizeof( *live_assignments ) ) ||
        !ensure_grouping( required ) )
        return;

    size_t listed = 0U;
    for( size_t index = 0U; index < ap_count; ++index )
    {
        const characterization_ap_view_t *ap =
            characterization_service_known_access_point_at( index );
        if( NULL == ap || !retained( ap ) || '\0' == ap->ssid[ 0 ] )
            continue;
        live_aps[ listed++ ] = ap;
    }
    if( listed > 1U )
        qsort( live_aps, listed, sizeof( *live_aps ), compare_group_aps );

    size_t run_start = 0U;
    while( run_start < listed )
    {
        const characterization_ap_view_t *first = live_aps[ run_start ];
        size_t run_end = run_start + 1U;
        while( run_end < listed && live_aps[ run_end ]->auth_mode == first->auth_mode &&
               0 == strcmp( live_aps[ run_end ]->ssid, first->ssid ) )
            ++run_end;
        const size_t run_length = run_end - run_start;
        for( size_t member = 0U; member < run_length; ++member )
        {
            const characterization_ap_view_t *ap = live_aps[ run_start + member ];
            grouping_members[ member ] = ( characterization_group_member_t ){
                .evidence = ap->network_evidence,
                .location_valid = ap->last_observed_location_valid,
                .latitude_deg = ap->last_observed_latitude_deg,
                .longitude_deg = ap->last_observed_longitude_deg,
            };
        }
        const size_t clusters = partition_run( run_length );
        for( size_t cluster = 0U; cluster < clusters; ++cluster )
        {
            live_network_t *row = &live_rows[ live_count++ ];
            const characterization_ap_view_t *representative = NULL;
            memset( row, 0, sizeof( *row ) );
            row->cluster = (uint16_t)cluster;
            row->cluster_count = (uint16_t)clusters;
            for( size_t member = 0U; member < run_length; ++member )
            {
                if( cluster != grouping_members[ member ].cluster )
                    continue;
                const characterization_ap_view_t *ap = live_aps[ run_start + member ];
                ++row->bssid_count;
                if( better_representative( ap, representative ) )
                    representative = ap;
                live_assignment_t *assignment = &live_assignments[ live_assignment_count++ ];
                memcpy( assignment->bssid, ap->bssid, sizeof( assignment->bssid ) );
                assignment->cluster = (uint16_t)cluster;
                assignment->cluster_count = (uint16_t)clusters;
            }
            if( NULL != representative )
                memcpy( row->representative_bssid,
                        representative->bssid,
                        sizeof( row->representative_bssid ) );
        }
        run_start = run_end;
    }
    if( live_assignment_count > 1U )
        qsort( live_assignments,
               live_assignment_count,
               sizeof( *live_assignments ),
               compare_assignments );
    if( live_count > 1U )
        qsort( live_rows, live_count, sizeof( *live_rows ), compare_live_rows );
}

void live_model_refresh( bool a_force )
{
    if( !live_settings_loaded )
        load_live_settings();
    const uint32_t model = characterization_service_generation();
    const int64_t now = esp_timer_get_time();
    if( !a_force && live_built && model == live_model_seen &&
        now - live_refreshed_us < LIVE_REFRESH_INTERVAL_US )
        return;
    live_built = true;
    live_model_seen = model;
    live_refreshed_us = now;
    rebuild_live();
    ++live_generation;
}

uint32_t live_model_generation( void )
{
    return live_generation;
}

size_t live_model_count( void )
{
    return live_count;
}

const live_network_t *live_model_at( size_t a_index )
{
    return a_index < live_count ? &live_rows[ a_index ] : NULL;
}

const characterization_ap_view_t *live_model_representative( const live_network_t *a_network )
{
    return NULL != a_network
               ? characterization_service_known_access_point_find( a_network->representative_bssid )
               : NULL;
}

static unsigned activity_priority( characterization_activity_t a_activity )
{
    switch( a_activity )
    {
        case CHARACTERIZATION_ACTIVITY_HTTPS:
            return 5U;
        case CHARACTERIZATION_ACTIVITY_TIME:
        case CHARACTERIZATION_ACTIVITY_CAMERA:
            return 5U;
        case CHARACTERIZATION_ACTIVITY_PREEMPTED:
            return 4U;
        case CHARACTERIZATION_ACTIVITY_JOIN:
            return 3U;
        case CHARACTERIZATION_ACTIVITY_QUEUED:
            return 2U;
        case CHARACTERIZATION_ACTIVITY_SIGNAL_GATE:
            return 1U;
        case CHARACTERIZATION_ACTIVITY_NONE:
        default:
            return 0U;
    }
}

const characterization_ap_view_t *live_model_activity_view( const live_network_t *a_network )
{
    const characterization_ap_view_t *representative = live_model_representative( a_network );
    if( NULL == representative )
        return NULL;
    const characterization_ap_view_t *selected = representative;
    unsigned selected_priority = activity_priority( selected->characterization_activity );
    const uint16_t cluster = cluster_of( representative );
    for( size_t index = 0U; index < characterization_service_known_access_point_count(); ++index )
    {
        const characterization_ap_view_t *candidate =
            characterization_service_known_access_point_at( index );
        if( !same_network( candidate, representative, cluster ) )
            continue;
        const unsigned priority = activity_priority( candidate->characterization_activity );
        if( priority > selected_priority )
        {
            selected = candidate;
            selected_priority = priority;
        }
    }
    return selected;
}

const live_network_t *
live_model_find( const uint8_t a_bssid[ 6 ], const char *a_ssid, wifi_auth_mode_t a_auth_mode )
{
    const live_assignment_t *assignment = assignment_of( a_bssid );
    const live_network_t *fallback = NULL;
    for( size_t index = 0U; index < live_count; ++index )
    {
        const characterization_ap_view_t *ap = live_model_representative( &live_rows[ index ] );
        if( NULL == ap || ap->auth_mode != a_auth_mode || 0 != strcmp( ap->ssid, a_ssid ) )
            continue;
        if( NULL != assignment && live_rows[ index ].cluster == assignment->cluster )
            return &live_rows[ index ];
        if( NULL == fallback )
            fallback = &live_rows[ index ];
    }
    return fallback;
}

static int compare_members( const void *a_left, const void *a_right )
{
    const characterization_ap_view_t *left = *(const characterization_ap_view_t *const *)a_left;
    const characterization_ap_view_t *right = *(const characterization_ap_view_t *const *)a_right;
    if( left->currently_observed != right->currently_observed )
        return left->currently_observed ? -1 : 1;
    if( left->rssi_dbm != right->rssi_dbm )
        return left->rssi_dbm > right->rssi_dbm ? -1 : 1;
    return memcmp( left->bssid, right->bssid, 6U );
}

size_t live_model_members( const live_network_t *a_network,
                           const characterization_ap_view_t **a_out,
                           size_t a_capacity )
{
    const characterization_ap_view_t *representative = live_model_representative( a_network );
    if( NULL == representative || NULL == a_out )
        return 0U;
    const uint16_t cluster = cluster_of( representative );
    size_t count = 0U;
    for( size_t index = 0U;
         index < characterization_service_known_access_point_count() && count < a_capacity;
         ++index )
    {
        const characterization_ap_view_t *candidate =
            characterization_service_known_access_point_at( index );
        if( same_network( candidate, representative, cluster ) )
            a_out[ count++ ] = candidate;
    }
    if( count > 1U )
        qsort( (void *)a_out, count, sizeof( *a_out ), compare_members );
    return count;
}

void live_model_summary( size_t *a_green, size_t *a_yellow, size_t *a_other, size_t *a_checking )
{
    size_t green = 0U;
    size_t yellow = 0U;
    size_t other = 0U;
    size_t checking = 0U;
    for( size_t index = 0U; index < live_count; ++index )
    {
        const characterization_ap_view_t *ap = live_model_representative( &live_rows[ index ] );
        const characterization_ap_view_t *activity =
            live_model_activity_view( &live_rows[ index ] );
        if( NULL != activity &&
            ( CHARACTERIZATION_ACTIVITY_JOIN == activity->characterization_activity ||
              CHARACTERIZATION_ACTIVITY_HTTPS == activity->characterization_activity ) )
            ++checking;
        if( NULL != ap && ap->characterized && CHARACTERIZATION_STATUS_GREEN == ap->status )
            ++green;
        else if( NULL != ap && ap->characterized && CHARACTERIZATION_STATUS_YELLOW == ap->status )
            ++yellow;
        else
            ++other;
    }
    if( NULL != a_green )
        *a_green = green;
    if( NULL != a_yellow )
        *a_yellow = yellow;
    if( NULL != a_other )
        *a_other = other;
    if( NULL != a_checking )
        *a_checking = checking;
}

/* ---------- hotspots ---------- */

static int compare_hotspot_order( const void *a_left, const void *a_right )
{
    const size_t left = *(const size_t *)a_left;
    const size_t right = *(const size_t *)a_right;
    const int ssid_order = strcmp( hotspot_rows[ left ].ssid, hotspot_rows[ right ].ssid );
    if( 0 != ssid_order )
        return ssid_order;
    if( hotspot_rows[ left ].auth_mode != hotspot_rows[ right ].auth_mode )
        return hotspot_rows[ left ].auth_mode < hotspot_rows[ right ].auth_mode ? -1 : 1;
    return left < right ? -1 : ( left > right ? 1 : 0 );
}

static bool row_in_group( size_t a_row, const hotspot_group_t *a_group )
{
    const characterization_history_entry_t *entry = &hotspot_rows[ a_row ];
    return entry->auth_mode == a_group->auth_mode &&
           hotspot_row_cluster[ a_row ] == a_group->cluster &&
           0 == strcmp( entry->ssid, a_group->ssid );
}

static int compare_hotspot_groups( const void *a_left, const void *a_right )
{
    const hotspot_group_t *left = a_left;
    const hotspot_group_t *right = a_right;
    if( left->distance_valid != right->distance_valid )
        return left->distance_valid ? -1 : 1;
    if( left->distance_valid && left->distance_m != right->distance_m )
        return left->distance_m < right->distance_m ? -1 : 1;
    if( !left->distance_valid && left->last_validated != right->last_validated )
        return left->last_validated > right->last_validated ? -1 : 1;
    const int ssid_order = strcmp( left->ssid, right->ssid );
    if( 0 != ssid_order )
        return ssid_order;
    if( left->auth_mode != right->auth_mode )
        return left->auth_mode < right->auth_mode ? -1 : 1;
    return (int)left->cluster - (int)right->cluster;
}

static void rebuild_hotspot_groups( void )
{
    hotspot_group_count = 0U;
    size_t order_capacity = hotspot_index_capacity;
    if( 0U == hotspot_count ||
        !grow( (void **)&hotspot_groups,
               &hotspot_group_capacity,
               hotspot_count,
               16U,
               sizeof( *hotspot_groups ) ) ||
        !grow( (void **)&hotspot_order,
               &order_capacity,
               hotspot_count,
               32U,
               sizeof( *hotspot_order ) ) ||
        !grow( (void **)&hotspot_row_cluster,
               &hotspot_index_capacity,
               order_capacity,
               32U,
               sizeof( *hotspot_row_cluster ) ) ||
        !ensure_grouping( hotspot_count ) )
        return;

    for( size_t index = 0U; index < hotspot_count; ++index )
        hotspot_order[ index ] = index;
    qsort( hotspot_order, hotspot_count, sizeof( *hotspot_order ), compare_hotspot_order );

    gps_snapshot_t gps = { 0 };
    const bool have_fix = gps_snapshot_get( &gps ) && gps.location_valid;

    size_t run_start = 0U;
    while( run_start < hotspot_count )
    {
        const characterization_history_entry_t *first = &hotspot_rows[ hotspot_order[ run_start ] ];
        size_t run_end = run_start + 1U;
        while( run_end < hotspot_count &&
               hotspot_rows[ hotspot_order[ run_end ] ].auth_mode == first->auth_mode &&
               0 == strcmp( hotspot_rows[ hotspot_order[ run_end ] ].ssid, first->ssid ) )
            ++run_end;
        const size_t run_length = run_end - run_start;
        for( size_t member = 0U; member < run_length; ++member )
        {
            const characterization_history_entry_t *entry =
                &hotspot_rows[ hotspot_order[ run_start + member ] ];
            grouping_members[ member ] = ( characterization_group_member_t ){
                .evidence = entry->evidence,
                .location_valid = entry->location_valid,
                .latitude_deg = entry->centroid_latitude_deg,
                .longitude_deg = entry->centroid_longitude_deg,
            };
        }
        const size_t clusters = partition_run( run_length );
        const size_t first_group = hotspot_group_count;
        for( size_t cluster = 0U; cluster < clusters; ++cluster )
        {
            hotspot_group_t *created = &hotspot_groups[ first_group + cluster ];
            memset( created, 0, sizeof( *created ) );
            snprintf( created->ssid, sizeof( created->ssid ), "%s", first->ssid );
            created->auth_mode = first->auth_mode;
            created->representative_index = SIZE_MAX;
            created->cluster = (uint16_t)cluster;
            created->cluster_count = (uint16_t)clusters;
        }
        hotspot_group_count += clusters;
        for( size_t member = 0U; member < run_length; ++member )
        {
            const size_t row = hotspot_order[ run_start + member ];
            const characterization_history_entry_t *entry = &hotspot_rows[ row ];
            const uint16_t cluster = grouping_members[ member ].cluster;
            hotspot_group_t *group = &hotspot_groups[ first_group + cluster ];
            hotspot_row_cluster[ row ] = cluster;
            if( row < group->representative_index )
                group->representative_index = row;
            ++group->bssid_count;
            group->success_count += entry->success_count;
            group->camera_evidence |= entry->camera_evidence;
            if( entry->status > group->best_status )
                group->best_status = entry->status;
            if( entry->validated_at > group->last_validated )
                group->last_validated = entry->validated_at;
            double distance = 0.0;
            const char *direction = NULL;
            if( have_fix && entry->location_valid &&
                ui_distance( &gps,
                             entry->centroid_latitude_deg,
                             entry->centroid_longitude_deg,
                             &distance,
                             &direction ) &&
                ( !group->distance_valid || distance < group->distance_m ) )
            {
                group->distance_valid = true;
                group->distance_m = distance;
                group->direction = direction;
            }
        }
        run_start = run_end;
    }
    if( hotspot_group_count > 1U )
        qsort( hotspot_groups,
               hotspot_group_count,
               sizeof( *hotspot_groups ),
               compare_hotspot_groups );
}

void hotspot_model_refresh( bool a_force )
{
    const int64_t now = esp_timer_get_time();
    if( !a_force && hotspot_built && now - hotspot_refreshed_us < HOTSPOT_REFRESH_INTERVAL_US )
        return;
    hotspot_built = true;
    hotspot_refreshed_us = now;
    hotspot_count = 0U;
    if( !grow( (void **)&hotspot_rows, &hotspot_row_capacity, 32U, 32U, sizeof( *hotspot_rows ) ) )
        return;
    while( true )
    {
        size_t count = 0U;
        if( ESP_OK != characterization_history_list( hotspot_rows, hotspot_row_capacity, &count ) )
        {
            hotspot_count = 0U;
            break;
        }
        hotspot_count = count;
        if( count < hotspot_row_capacity )
            break;
        if( !grow( (void **)&hotspot_rows,
                   &hotspot_row_capacity,
                   hotspot_row_capacity + 1U,
                   32U,
                   sizeof( *hotspot_rows ) ) )
            break;
    }
    rebuild_hotspot_groups();
    ++hotspot_generation;
}

uint32_t hotspot_model_generation( void )
{
    return hotspot_generation;
}

size_t hotspot_model_count( void )
{
    return hotspot_group_count;
}

const hotspot_group_t *hotspot_model_at( size_t a_index )
{
    return a_index < hotspot_group_count ? &hotspot_groups[ a_index ] : NULL;
}

size_t hotspot_model_bssid_total( void )
{
    return hotspot_count;
}

size_t
hotspot_model_find( const char *a_ssid, wifi_auth_mode_t a_auth_mode, const uint8_t a_bssid[ 6 ] )
{
    size_t fallback = SIZE_MAX;
    for( size_t index = 0U; index < hotspot_group_count; ++index )
    {
        const hotspot_group_t *group = &hotspot_groups[ index ];
        if( group->auth_mode != a_auth_mode || 0 != strcmp( group->ssid, a_ssid ) )
            continue;
        if( SIZE_MAX == fallback )
            fallback = index;
        for( size_t row = 0U; NULL != a_bssid && row < hotspot_count; ++row )
        {
            if( row_in_group( row, group ) &&
                0 == memcmp( hotspot_rows[ row ].bssid, a_bssid, 6U ) )
                return index;
        }
    }
    return fallback;
}

typedef struct
{
    const characterization_history_entry_t *entry;
    double distance;
    bool distance_valid;
} member_sort_t;

size_t hotspot_model_members( const hotspot_group_t *a_group,
                              const characterization_history_entry_t **a_out,
                              size_t a_capacity )
{
    if( NULL == a_group || NULL == a_out )
        return 0U;
    gps_snapshot_t gps = { 0 };
    const bool have_fix = gps_snapshot_get( &gps ) && gps.location_valid;
    size_t count = 0U;
    for( size_t row = 0U; row < hotspot_count && count < a_capacity; ++row )
    {
        if( row_in_group( row, a_group ) )
            a_out[ count++ ] = &hotspot_rows[ row ];
    }
    /* Insertion sort: groups are small. Nearest first with a fix, otherwise history order. */
    for( size_t index = 1U; have_fix && index < count; ++index )
    {
        const characterization_history_entry_t *current = a_out[ index ];
        double current_distance = 1e12;
        const char *direction = NULL;
        if( current->location_valid )
            (void)ui_distance( &gps,
                               current->centroid_latitude_deg,
                               current->centroid_longitude_deg,
                               &current_distance,
                               &direction );
        size_t position = index;
        while( position > 0U )
        {
            const characterization_history_entry_t *previous = a_out[ position - 1U ];
            double previous_distance = 1e12;
            if( previous->location_valid )
                (void)ui_distance( &gps,
                                   previous->centroid_latitude_deg,
                                   previous->centroid_longitude_deg,
                                   &previous_distance,
                                   &direction );
            if( previous_distance <= current_distance )
                break;
            a_out[ position ] = previous;
            --position;
        }
        a_out[ position ] = current;
    }
    return count;
}

/* ---------- formatting ---------- */

const char *ui_auth_label( wifi_auth_mode_t a_mode )
{
    switch( a_mode )
    {
        case WIFI_AUTH_OPEN:
            return "Open";
        case WIFI_AUTH_OWE:
            return "OWE";
        case WIFI_AUTH_WEP:
            return "WEP";
        case WIFI_AUTH_WPA_PSK:
            return "WPA";
        case WIFI_AUTH_WPA2_PSK:
            return "WPA2";
        case WIFI_AUTH_WPA_WPA2_PSK:
            return "WPA/WPA2";
        case WIFI_AUTH_WPA3_PSK:
            return "WPA3";
        case WIFI_AUTH_WPA2_WPA3_PSK:
            return "WPA2/WPA3";
        case WIFI_AUTH_WPA2_ENTERPRISE:
        case WIFI_AUTH_WPA3_ENTERPRISE:
        case WIFI_AUTH_WPA2_WPA3_ENTERPRISE:
            return "Enterprise";
        default:
            return "Secured";
    }
}

lv_color_t ui_status_color( characterization_status_t a_status )
{
    switch( a_status )
    {
        case CHARACTERIZATION_STATUS_GREEN:
            return UI_COLOR_GREEN;
        case CHARACTERIZATION_STATUS_YELLOW:
            return UI_COLOR_YELLOW;
        case CHARACTERIZATION_STATUS_RED:
        default:
            return UI_COLOR_RED;
    }
}

const char *ui_ap_status_text( const characterization_ap_view_t *a_ap )
{
    if( NULL == a_ap )
        return "";
    if( a_ap->characterization_pending )
        return "Checking";
    if( a_ap->characterized )
    {
        switch( a_ap->status )
        {
            case CHARACTERIZATION_STATUS_GREEN:
                return "Internet";
            case CHARACTERIZATION_STATUS_YELLOW:
                if( 0U != a_ap->camera_evidence )
                    return "Limited, camera hint";
                return a_ap->captive_portal ? "Captive portal" : "Limited";
            case CHARACTERIZATION_STATUS_RED:
            default:
                return "No Internet";
        }
    }
    if( a_ap->characterization_queued )
        return "Queued";
    if( !a_ap->eligible )
        return characterization_credential_label( a_ap->credential );
    if( ATTEMPT_JOIN_FAILED == a_ap->last_attempt || ATTEMPT_TIMED_OUT == a_ap->last_attempt )
        return characterization_attempt_label( a_ap->last_attempt );
    return "Unchecked";
}

lv_color_t ui_ap_status_color( const characterization_ap_view_t *a_ap )
{
    if( NULL == a_ap )
        return UI_COLOR_DIM;
    if( a_ap->characterization_pending )
        return UI_COLOR_BLUE;
    if( a_ap->characterized )
        return ui_status_color( a_ap->status );
    return a_ap->eligible ? UI_COLOR_MUTED : UI_COLOR_DIM;
}

void ui_activity_text( const characterization_ap_view_t *a_ap, char *a_out, size_t a_capacity )
{
    if( NULL == a_out || 0U == a_capacity )
        return;
    a_out[ 0 ] = '\0';
    if( NULL == a_ap )
        return;
    switch( a_ap->characterization_activity )
    {
        case CHARACTERIZATION_ACTIVITY_SIGNAL_GATE:
            snprintf( a_out, a_capacity, "Waits for %d dBm", a_ap->characterization_threshold_dbm );
            break;
        case CHARACTERIZATION_ACTIVITY_QUEUED:
            snprintf( a_out, a_capacity, "Queued" );
            break;
        case CHARACTERIZATION_ACTIVITY_JOIN:
            snprintf( a_out, a_capacity, "Joining" );
            break;
        case CHARACTERIZATION_ACTIVITY_HTTPS:
            snprintf( a_out, a_capacity, "HTTPS check" );
            break;
        case CHARACTERIZATION_ACTIVITY_PREEMPTED:
            snprintf( a_out, a_capacity, "Paused" );
            break;
        case CHARACTERIZATION_ACTIVITY_TIME:
            snprintf( a_out, a_capacity, "Network time" );
            break;
        case CHARACTERIZATION_ACTIVITY_CAMERA:
            snprintf( a_out, a_capacity, "Gateway hint" );
            break;
        case CHARACTERIZATION_ACTIVITY_WAITING_HISTORY:
            snprintf( a_out, a_capacity, "History loading" );
            break;
        case CHARACTERIZATION_ACTIVITY_NONE:
        default:
            break;
    }
}

void ui_format_mac( const uint8_t a_mac[ 6 ], char *a_out, size_t a_capacity )
{
    snprintf( a_out,
              a_capacity,
              "%02X:%02X:%02X:%02X:%02X:%02X",
              a_mac[ 0 ],
              a_mac[ 1 ],
              a_mac[ 2 ],
              a_mac[ 3 ],
              a_mac[ 4 ],
              a_mac[ 5 ] );
}

void ui_format_ipv4( uint32_t a_address, char *a_out, size_t a_capacity )
{
    if( 0U == a_address )
    {
        snprintf( a_out, a_capacity, "-" );
        return;
    }
    const uint8_t *bytes = (const uint8_t *)&a_address;
    snprintf( a_out, a_capacity, "%u.%u.%u.%u", bytes[ 0 ], bytes[ 1 ], bytes[ 2 ], bytes[ 3 ] );
}

bool ui_distance( const gps_snapshot_t *a_gps,
                  double a_latitude_deg,
                  double a_longitude_deg,
                  double *a_distance_m,
                  const char **a_direction )
{
    static const char *const directions[] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
    if( NULL == a_gps || !a_gps->location_valid || NULL == a_distance_m || NULL == a_direction )
        return false;
    const double latitude1 = a_gps->latitude_deg * DEG_TO_RAD;
    const double latitude2 = a_latitude_deg * DEG_TO_RAD;
    const double delta_latitude = ( a_latitude_deg - a_gps->latitude_deg ) * DEG_TO_RAD;
    const double delta_longitude = ( a_longitude_deg - a_gps->longitude_deg ) * DEG_TO_RAD;
    const double sin_half_latitude = sin( delta_latitude * 0.5 );
    const double sin_half_longitude = sin( delta_longitude * 0.5 );
    const double haversine =
        sin_half_latitude * sin_half_latitude +
        cos( latitude1 ) * cos( latitude2 ) * sin_half_longitude * sin_half_longitude;
    *a_distance_m = EARTH_RADIUS_M * 2.0 * atan2( sqrt( haversine ), sqrt( 1.0 - haversine ) );
    double bearing = atan2( sin( delta_longitude ) * cos( latitude2 ),
                            cos( latitude1 ) * sin( latitude2 ) -
                                sin( latitude1 ) * cos( latitude2 ) * cos( delta_longitude ) ) *
                     RAD_TO_DEG;
    if( bearing < 0.0 )
        bearing += 360.0;
    *a_direction = directions[ (unsigned)( ( bearing + 22.5 ) / 45.0 ) % 8U ];
    return true;
}

void ui_format_distance( double a_distance_m,
                         const char *a_direction,
                         char *a_out,
                         size_t a_capacity )
{
    const char *direction = NULL != a_direction ? a_direction : "";
    if( a_distance_m < 1000.0 )
        snprintf( a_out, a_capacity, "%.0f m %s", a_distance_m, direction );
    else if( a_distance_m < 10000.0 )
        snprintf( a_out, a_capacity, "%.1f km %s", a_distance_m / 1000.0, direction );
    else
        snprintf( a_out, a_capacity, "%.0f km %s", a_distance_m / 1000.0, direction );
}

const char *ui_vendor( const uint8_t a_bssid[ 6 ] )
{
    const char *vendor = oui_database_lookup( a_bssid );
    if( NULL != vendor )
        return vendor;
    return 0U != ( a_bssid[ 0 ] & 0x02U ) ? "Randomized MAC" : "Unknown vendor";
}
