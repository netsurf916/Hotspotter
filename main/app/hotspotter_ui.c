/**
    hotspotter_ui.c : Hotspotter tabbed touch UI
    Description: Presents characterization-service state using the Hotspotter project theme.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "hotspotter_ui.h"

#include "services/characterization/characterization_grouping.h"
#include "services/characterization/characterization_service.h"
#include "services/characterization/characterization_history.h"
#include "services/connectivity/connectivity_service.h"
#include "services/display/display.h"
#include "services/display/display_idle.h"
#include "services/gps/gps.h"
#include "services/input/gesture.h"
#include "services/input/input.h"
#include "services/input/touch.h"
#include "services/memory/memory.h"
#include "services/power/battery.h"
#include "services/profile/profile_service.h"
#include "services/storage/storage.h"
#include "services/storage/persistent_store.h"
#include "services/update/update_service.h"
#include "services/wireless/oui_database.h"
#include "services/time/time_service.h"
#include "ui/button.h"
#include "ui/tabs.h"
#include "ui/text.h"
#include "ui/theme.h"

#include "esp_err.h"
#include "esp_timer.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HEADER_HEIGHT 30
#define LIST_HEADER_DIVIDER_Y 52
#define LIST_TOP 54
#define LIST_BOTTOM ( UI_TABS_Y - 2 )
#define ROW_HEIGHT 26
#define VISIBLE_ROWS 6U
#define WIFI_DETAIL_VISIBLE_ROWS 3U
#define WIFI_DETAIL_ROW_HEIGHT 28
#define WIFI_DETAIL_LIST_TOP 104
#define WIFI_DETAIL_LIST_BOTTOM 188
#define BSSID_DETAIL_LINE_HEIGHT 18
#define BSSID_DETAIL_LIST_TOP 38
#define BSSID_DETAIL_LIST_BOTTOM 198
#define BSSID_DETAIL_VISIBLE_LINES 9U
#define PASSWORD_VISIBLE_MAX 34U
#define UPDATE_VISIBLE_ROWS 5U
#define UPDATE_ROW_HEIGHT 28
#define HOTSPOT_VISIBLE_ROWS 6U
#define HOTSPOT_ROW_HEIGHT 26
#define HOTSPOT_DETAIL_VISIBLE_ROWS 3U
#define HOTSPOT_DETAIL_ROW_HEIGHT 36
#define HOTSPOT_DETAIL_LIST_TOP 84
#define HOTSPOT_DETAIL_LIST_BOTTOM 192
#define HOTSPOT_REFRESH_INTERVAL_US 5000000LL
#define WIFI_LIST_REFRESH_INTERVAL_US 1000000LL
#define UI_WIFI_SETTINGS_STORE_KEY "ui/wifi"
#define UI_WIFI_SETTINGS_VERSION 1U
#define UI_WIFI_DEFAULT_RETENTION_SECONDS 90U
#define UI_WIFI_DEFAULT_RETENTION_DISTANCE_M 150U
#define DEG_TO_RAD 0.017453292519943295
#define METERS_PER_DEGREE_LATITUDE 111320.0
#define EARTH_RADIUS_M 6371000.0
#define RAD_TO_DEG 57.29577951308232
#define SCROLLBAR_X 296
#define SCROLLBAR_WIDTH 22
#define SCROLLBAR_BUTTON_HEIGHT 22
#define SCROLLBAR_TRACK_WIDTH 5
#define SCROLLBAR_TRACK_X_OFFSET 7
#define SCROLLBAR_MIN_THUMB_HEIGHT 12
#define NETWORK_CLUSTER_NONE UINT16_MAX

typedef enum
{
    UI_TAB_WIFI = 0,
    UI_TAB_HOTSPOTS,
    UI_TAB_UPDATES,
    UI_TAB_SYSTEM,
    UI_TAB_COUNT
} ui_tab_t;

typedef struct
{
    uint8_t representative_bssid[ 6 ];
    size_t visible_bssid_count;
    uint16_t cluster;       /**< network within the SSID/security group, 0 is the largest */
    uint16_t cluster_count; /**< networks sharing this SSID/security; >1 shows " #N" */
} wifi_list_row_t;

/** BSSID-keyed network assignment from the last LIVE rebuild, sorted by BSSID. */
typedef struct
{
    uint8_t bssid[ 6 ];
    uint16_t cluster;
    uint16_t cluster_count;
} wifi_network_assignment_t;

typedef struct
{
    char ssid[ HOTSPOTTER_CHARACTERIZATION_SSID_MAX_LENGTH + 1U ];
    wifi_auth_mode_t auth_mode;
    size_t representative_index;
    size_t bssid_count;
    uint32_t success_count;
    uint16_t cluster;
    uint16_t cluster_count;
    bool distance_valid; /**< cached nearest-member distance used for ordering */
    double distance_m;
} hotspot_group_t;

typedef struct
{
    uint16_t retention_seconds;
    uint16_t retention_distance_m;
} ui_wifi_settings_t;

typedef struct
{
    uint32_t version;
    ui_wifi_settings_t settings;
} ui_wifi_settings_record_t;

static const char *const tab_labels[] = { "LIVE", "HOTSPOTS", "UPDATES", "SYSTEM" };
static ui_tab_t active_tab;
static bool detail_open;
static uint8_t selected_bssid[ 6 ];
static bool selected_bssid_valid;
static char selected_ssid[ HOTSPOTTER_CHARACTERIZATION_SSID_MAX_LENGTH + 1U ];
static wifi_auth_mode_t selected_auth_mode;
static uint16_t selected_cluster;
static uint16_t selected_cluster_count;
static wifi_list_row_t *wifi_rows;
static size_t wifi_row_capacity;
static size_t wifi_count;
static const characterization_ap_view_t **wifi_group_aps;
static wifi_network_assignment_t *wifi_assignments;
static size_t wifi_assignment_capacity;
static size_t wifi_assignment_count;
static characterization_group_member_t *grouping_members;
static characterization_group_cluster_t *grouping_clusters;
static size_t grouping_capacity;
static size_t wifi_scroll_offset;
static size_t wifi_detail_scroll_offset;
static bool bssid_detail_open;
static bool bssid_detail_historical;
static uint8_t bssid_detail_bssid[ 6 ];
static char bssid_detail_ssid[ HOTSPOTTER_CHARACTERIZATION_SSID_MAX_LENGTH + 1U ];
static wifi_auth_mode_t bssid_detail_auth_mode;
static size_t bssid_detail_scroll_offset;
static characterization_history_entry_t *hotspot_rows;
static size_t hotspot_row_capacity;
static size_t hotspot_count;
static uint16_t *hotspot_row_cluster;
static size_t *hotspot_row_group;
static size_t *hotspot_order;
static size_t hotspot_index_capacity;
static hotspot_group_t *hotspot_groups;
static size_t hotspot_group_capacity;
static size_t hotspot_group_count;
static size_t hotspot_scroll_offset;
static bool hotspot_detail_open;
static size_t hotspot_detail_scroll_offset;
static size_t hotspot_selected_index;
static char hotspot_selected_ssid[ HOTSPOTTER_CHARACTERIZATION_SSID_MAX_LENGTH + 1U ];
static wifi_auth_mode_t hotspot_selected_auth_mode;
static uint8_t hotspot_selected_bssid[ 6 ];
static bool hotspot_selection_valid;
static int64_t hotspot_last_refresh_us;
static bool settings_open;
static ui_wifi_settings_t wifi_settings;
static bool update_builds_open;
static bool update_build_detail_open;
static size_t update_selected_build;
static size_t update_build_scroll_offset;
static bool update_open_builds_after_check;

static bool credential_editor_open;
static bool credential_edit_existing;
static bool credential_view_open;
static char credential_ssid[ HOTSPOTTER_CHARACTERIZATION_SSID_MAX_LENGTH + 1U ];
static uint8_t credential_bssid[ 6 ];
static wifi_auth_mode_t credential_auth_mode;
static char credential_security_label[ 12 ];
static char credential_password[ HOTSPOTTER_PROFILE_PASSWORD_MAX_LENGTH + 1U ];
static size_t credential_password_length;
static esp_err_t credential_result = ESP_OK;

static void load_wifi_settings( void )
{
    wifi_settings = ( ui_wifi_settings_t ){
        .retention_seconds = UI_WIFI_DEFAULT_RETENTION_SECONDS,
        .retention_distance_m = UI_WIFI_DEFAULT_RETENTION_DISTANCE_M,
    };

    ui_wifi_settings_record_t record;
    size_t length = 0U;
    if( ESP_OK ==
            system_store_read( UI_WIFI_SETTINGS_STORE_KEY, &record, sizeof( record ), &length ) &&
        sizeof( record ) == length && UI_WIFI_SETTINGS_VERSION == record.version &&
        0U < record.settings.retention_seconds && 0U < record.settings.retention_distance_m )
        wifi_settings = record.settings;
}

static void save_wifi_settings( void )
{
    const ui_wifi_settings_record_t record = {
        .version = UI_WIFI_SETTINGS_VERSION,
        .settings = wifi_settings,
    };
    (void)system_store_write( UI_WIFI_SETTINGS_STORE_KEY, &record, sizeof( record ) );
}

static bool wifi_view_retained( const characterization_ap_view_t *a_ap )
{
    if( NULL == a_ap )
        return false;
    if( a_ap->currently_observed )
        return true;

    const int64_t now = esp_timer_get_time();
    if( a_ap->last_observed_us <= 0 ||
        now - a_ap->last_observed_us > (int64_t)wifi_settings.retention_seconds * 1000000LL )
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
    const double distance_squared =
        latitude_delta_m * latitude_delta_m + longitude_delta_m * longitude_delta_m;
    const double limit = (double)wifi_settings.retention_distance_m;
    return distance_squared <= limit * limit;
}

static uint16_t
step_setting( uint16_t a_value, const uint16_t *a_options, size_t a_count, int a_direction )
{
    if( NULL == a_options || 0U == a_count || 0 == a_direction )
        return a_value;

    size_t closest = 0U;
    for( size_t index = 0U; index < a_count; ++index )
    {
        if( a_options[ index ] == a_value )
        {
            closest = index;
            break;
        }
        if( a_options[ index ] < a_value )
            closest = index;
    }

    if( a_direction < 0 )
        return 0U == closest ? a_options[ 0 ] : a_options[ closest - 1U ];
    return closest + 1U >= a_count ? a_options[ a_count - 1U ] : a_options[ closest + 1U ];
}

static bool
grown_capacity( size_t a_current, size_t a_required, size_t a_minimum, size_t *a_capacity )
{
    size_t capacity = 0U < a_current ? a_current : a_minimum;
    while( capacity < a_required )
    {
        if( capacity > SIZE_MAX / 2U )
            return false;
        capacity *= 2U;
    }
    *a_capacity = capacity;
    return true;
}

/* Grouping scratch is shared by the LIVE and HOTSPOTS rebuilds (UI task only). */
static bool ensure_grouping_capacity( size_t a_required )
{
    size_t capacity = 0U;
    if( a_required <= grouping_capacity )
        return true;
    if( !grown_capacity( grouping_capacity, a_required, 16U, &capacity ) )
        return false;

    characterization_group_member_t *members =
        memory_resize( MEMORY_OWNER_UI, grouping_members, capacity, sizeof( *grouping_members ) );
    if( NULL == members )
        return false;
    grouping_members = members;

    characterization_group_cluster_t *clusters =
        memory_resize( MEMORY_OWNER_UI, grouping_clusters, capacity, sizeof( *grouping_clusters ) );
    if( NULL == clusters )
        return false;
    grouping_clusters = clusters;

    grouping_capacity = capacity;
    return true;
}

/*
 * Partition one SSID/security run into evidence-based networks. Falls back to a single
 * network if the helper rejects the input, so a group is never dropped.
 */
static size_t partition_group_run( size_t a_count )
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

static bool ensure_hotspot_index_capacity( size_t a_required )
{
    size_t capacity = 0U;
    if( a_required <= hotspot_index_capacity )
        return true;
    if( !grown_capacity( hotspot_index_capacity, a_required, 32U, &capacity ) )
        return false;

    uint16_t *clusters = memory_resize(
        MEMORY_OWNER_UI, hotspot_row_cluster, capacity, sizeof( *hotspot_row_cluster ) );
    if( NULL == clusters )
        return false;
    hotspot_row_cluster = clusters;

    size_t *groups =
        memory_resize( MEMORY_OWNER_UI, hotspot_row_group, capacity, sizeof( *hotspot_row_group ) );
    if( NULL == groups )
        return false;
    hotspot_row_group = groups;

    size_t *order =
        memory_resize( MEMORY_OWNER_UI, hotspot_order, capacity, sizeof( *hotspot_order ) );
    if( NULL == order )
        return false;
    hotspot_order = order;

    hotspot_index_capacity = capacity;
    return true;
}

static bool ensure_hotspot_row_capacity( size_t a_required )
{
    if( a_required <= hotspot_row_capacity )
        return true;

    size_t capacity = 32U;
    if( 0U < hotspot_row_capacity )
        capacity = hotspot_row_capacity;
    while( capacity < a_required )
    {
        if( capacity > SIZE_MAX / 2U )
            return false;
        capacity *= 2U;
    }

    characterization_history_entry_t *resized =
        memory_resize( MEMORY_OWNER_UI, hotspot_rows, capacity, sizeof( *hotspot_rows ) );
    if( NULL == resized )
        return false;

    hotspot_rows = resized;
    hotspot_row_capacity = capacity;
    return true;
}

static bool ensure_hotspot_group_capacity( size_t a_required )
{
    if( a_required <= hotspot_group_capacity )
        return true;

    size_t capacity = 16U;
    if( 0U < hotspot_group_capacity )
        capacity = hotspot_group_capacity;
    while( capacity < a_required )
    {
        if( capacity > SIZE_MAX / 2U )
            return false;
        capacity *= 2U;
    }

    hotspot_group_t *resized =
        memory_resize( MEMORY_OWNER_UI, hotspot_groups, capacity, sizeof( *hotspot_groups ) );
    if( NULL == resized )
        return false;

    hotspot_groups = resized;
    hotspot_group_capacity = capacity;
    return true;
}

static const characterization_history_entry_t *
hotspot_group_nearest_entry( const hotspot_group_t *a_group,
                             const gps_snapshot_t *a_gps,
                             double *a_distance_m,
                             const char **a_direction );

static void sort_hotspot_groups_by_distance( void );

static bool hotspot_row_in_group( size_t a_row, const hotspot_group_t *a_group )
{
    const characterization_history_entry_t *entry = &hotspot_rows[ a_row ];
    return entry->auth_mode == a_group->auth_mode &&
           hotspot_row_cluster[ a_row ] == a_group->cluster &&
           0 == strcmp( entry->ssid, a_group->ssid );
}

static int compare_hotspot_order( const void *a_left, const void *a_right )
{
    const size_t left = *(const size_t *)a_left;
    const size_t right = *(const size_t *)a_right;
    const characterization_history_entry_t *left_entry = &hotspot_rows[ left ];
    const characterization_history_entry_t *right_entry = &hotspot_rows[ right ];

    const int ssid_order = strcmp( left_entry->ssid, right_entry->ssid );
    if( 0 != ssid_order )
        return ssid_order;
    if( left_entry->auth_mode != right_entry->auth_mode )
        return left_entry->auth_mode < right_entry->auth_mode ? -1 : 1;
    return left < right ? -1 : ( left > right ? 1 : 0 );
}

/*
 * Group durable history by SSID/security, then split each group into networks only where
 * recorded evidence conflicts (characterization_grouping). Cost is O(n log n + n * k).
 * hotspot_row_group is valid until the groups are sorted.
 */
static void rebuild_hotspot_groups( void )
{
    hotspot_group_count = 0U;
    if( 0U == hotspot_count || !ensure_hotspot_group_capacity( hotspot_count ) ||
        !ensure_hotspot_index_capacity( hotspot_count ) ||
        !ensure_grouping_capacity( hotspot_count ) )
        return;

    for( size_t index = 0U; index < hotspot_count; ++index )
        hotspot_order[ index ] = index;
    qsort( hotspot_order, hotspot_count, sizeof( *hotspot_order ), compare_hotspot_order );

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

        const size_t clusters = partition_group_run( run_length );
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
            const uint16_t cluster = grouping_members[ member ].cluster;
            hotspot_group_t *group = &hotspot_groups[ first_group + cluster ];

            hotspot_row_cluster[ row ] = cluster;
            hotspot_row_group[ row ] = first_group + cluster;
            /* History is listed best-first, so the lowest row index represents the network. */
            if( row < group->representative_index )
                group->representative_index = row;
            ++group->bssid_count;
            group->success_count += hotspot_rows[ row ].success_count;
        }

        run_start = run_end;
    }
}

static void refresh_hotspots( bool a_force )
{
    const int64_t now = esp_timer_get_time();
    if( !a_force && now - hotspot_last_refresh_us < HOTSPOT_REFRESH_INTERVAL_US )
        return;

    hotspot_last_refresh_us = now;
    if( !ensure_hotspot_row_capacity( 32U ) )
    {
        hotspot_count = 0U;
        return;
    }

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
        if( !ensure_hotspot_row_capacity( hotspot_row_capacity + 1U ) )
            break;
    }

    rebuild_hotspot_groups();
    sort_hotspot_groups_by_distance();

    if( hotspot_detail_open && hotspot_selection_valid )
    {
        /* Follow the selected network through regrouping by its representative BSSID. */
        size_t selected_row = SIZE_MAX;
        for( size_t row = 0U; row < hotspot_count; ++row )
        {
            const characterization_history_entry_t *entry = &hotspot_rows[ row ];
            if( entry->auth_mode == hotspot_selected_auth_mode &&
                0 == memcmp( entry->bssid, hotspot_selected_bssid, sizeof( entry->bssid ) ) &&
                0 == strcmp( entry->ssid, hotspot_selected_ssid ) )
            {
                selected_row = row;
                break;
            }
        }

        bool found = false;
        for( size_t index = 0U; index < hotspot_group_count; ++index )
        {
            if( hotspot_groups[ index ].auth_mode == hotspot_selected_auth_mode &&
                0 == strcmp( hotspot_groups[ index ].ssid, hotspot_selected_ssid ) &&
                ( SIZE_MAX == selected_row ||
                  hotspot_row_in_group( selected_row, &hotspot_groups[ index ] ) ) )
            {
                hotspot_selected_index = index;
                found = true;
                break;
            }
        }
        if( !found )
        {
            hotspot_detail_open = false;
            hotspot_selection_valid = false;
        }
    }

    const size_t max_offset = hotspot_group_count > HOTSPOT_VISIBLE_ROWS
                                  ? hotspot_group_count - HOTSPOT_VISIBLE_ROWS
                                  : 0U;
    if( hotspot_scroll_offset > max_offset )
        hotspot_scroll_offset = max_offset;
}

static void scroll_hotspots( int a_direction )
{
    const size_t max_offset = hotspot_group_count > HOTSPOT_VISIBLE_ROWS
                                  ? hotspot_group_count - HOTSPOT_VISIBLE_ROWS
                                  : 0U;
    if( a_direction < 0 && hotspot_scroll_offset > 0U )
        --hotspot_scroll_offset;
    else if( a_direction > 0 && hotspot_scroll_offset < max_offset )
        ++hotspot_scroll_offset;
}

static const char *auth_mode_label( wifi_auth_mode_t a_mode )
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

static uint16_t status_color( characterization_status_t a_status )
{
    switch( a_status )
    {
        case CHARACTERIZATION_STATUS_GREEN:
            return HOTSPOTTER_COLOR_STATUS_GREEN;
        case CHARACTERIZATION_STATUS_YELLOW:
            return HOTSPOTTER_COLOR_STATUS_YELLOW;
        case CHARACTERIZATION_STATUS_RED:
        default:
            return HOTSPOTTER_COLOR_STATUS_RED;
    }
}

static const char *status_text( const characterization_ap_view_t *a_ap )
{
    if( a_ap->characterization_pending )
        return "CHECKING...";
    if( a_ap->characterization_queued )
        return "QUEUED";
    if( !a_ap->characterized )
        return a_ap->eligible ? "UNCHARACTERIZED" : "NO CREDENTIALS";
    switch( a_ap->status )
    {
        case CHARACTERIZATION_STATUS_GREEN:
            return "AVAILABLE";
        case CHARACTERIZATION_STATUS_YELLOW:
            return a_ap->captive_portal ? "CAPTIVE PORTAL" : "LIMITED";
        case CHARACTERIZATION_STATUS_RED:
        default:
            return "UNAVAILABLE";
    }
}

static uint16_t battery_status_color( const battery_status_t *a_battery )
{
    if( NULL == a_battery || !a_battery->available || !a_battery->fresh )
        return HOTSPOTTER_COLOR_MUTED;
    if( a_battery->percentage <= 15U )
        return HOTSPOTTER_COLOR_STATUS_RED;
    if( a_battery->percentage <= 30U )
        return HOTSPOTTER_COLOR_STATUS_YELLOW;
    return HOTSPOTTER_COLOR_TEXT;
}

static void draw_status_bar( void )
{
    if( input_locked() )
        ui_draw_text( 138, 10, "LOCK", HOTSPOTTER_COLOR_STATUS_YELLOW, 1U );

    gps_snapshot_t gps;
    char text[ 16 ];
    if( gps_snapshot_get( &gps ) && gps.available )
    {
        if( gps.location_valid )
        {
            snprintf( text, sizeof( text ), "GPS%u", gps.satellites );
            ui_draw_text( 176, 10, text, HOTSPOTTER_COLOR_STATUS_GREEN, 1U );
        }
        else
            ui_draw_text( 176, 10, "GPS--", HOTSPOTTER_COLOR_STATUS_YELLOW, 1U );
    }
    else
        ui_draw_text( 176, 10, "GPS X", HOTSPOTTER_COLOR_MUTED, 1U );

    ui_draw_text( 222,
                  10,
                  storage_is_available() ? "SD" : "SD X",
                  storage_is_available() ? HOTSPOTTER_COLOR_STATUS_GREEN : HOTSPOTTER_COLOR_MUTED,
                  1U );

    battery_status_t battery = { 0 };
    if( battery_get_status( &battery ) && battery.available )
        snprintf( text, sizeof( text ), "%u%%", battery.percentage );
    else
        snprintf( text, sizeof( text ), "BAT--" );
    ui_draw_text( 270, 10, text, battery_status_color( &battery ), 1U );
}

static void draw_header( const char *a_title )
{
    display_fill_rect( 0, 0, DISPLAY_WIDTH, HEADER_HEIGHT, HOTSPOTTER_COLOR_HEADER );
    display_fill_rect( 0, HEADER_HEIGHT - 1, DISPLAY_WIDTH, 1, HOTSPOTTER_COLOR_BORDER );
    ui_draw_text( 8, 10, a_title, HOTSPOTTER_COLOR_BRAND_GREEN, 1U );
    draw_status_bar();
}

static bool better_wifi_representative( const characterization_ap_view_t *a_candidate,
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

static int compare_wifi_rows( const void *a_left, const void *a_right )
{
    const wifi_list_row_t *left = a_left;
    const wifi_list_row_t *right = a_right;
    const characterization_ap_view_t *left_ap =
        characterization_service_known_access_point_find( left->representative_bssid );
    const characterization_ap_view_t *right_ap =
        characterization_service_known_access_point_find( right->representative_bssid );

    if( NULL == left_ap || NULL == right_ap )
    {
        if( NULL != left_ap )
            return -1;
        if( NULL != right_ap )
            return 1;
        return memcmp( left->representative_bssid,
                       right->representative_bssid,
                       sizeof( left->representative_bssid ) );
    }

    if( left_ap->status != right_ap->status )
        return left_ap->status > right_ap->status ? -1 : 1;
    if( left_ap->rssi_dbm != right_ap->rssi_dbm )
        return left_ap->rssi_dbm > right_ap->rssi_dbm ? -1 : 1;

    const int ssid_order = strcmp( left_ap->ssid, right_ap->ssid );
    if( 0 != ssid_order )
        return ssid_order;
    if( left_ap->auth_mode != right_ap->auth_mode )
        return left_ap->auth_mode < right_ap->auth_mode ? -1 : 1;
    return memcmp( left_ap->bssid, right_ap->bssid, sizeof( left_ap->bssid ) );
}

static bool ensure_wifi_row_capacity( size_t a_required )
{
    if( a_required <= wifi_row_capacity )
        return true;

    size_t capacity = 16U;
    if( 0U < wifi_row_capacity )
        capacity = wifi_row_capacity;
    while( capacity < a_required )
    {
        if( capacity > SIZE_MAX / 2U )
            return false;
        capacity *= 2U;
    }

    wifi_list_row_t *resized =
        memory_resize( MEMORY_OWNER_UI, wifi_rows, capacity, sizeof( *wifi_rows ) );
    if( NULL == resized )
        return false;

    wifi_rows = resized;
    wifi_row_capacity = capacity;
    return true;
}

static bool ensure_wifi_assignment_capacity( size_t a_required )
{
    size_t capacity = 0U;
    if( a_required <= wifi_assignment_capacity )
        return true;
    if( !grown_capacity( wifi_assignment_capacity, a_required, 16U, &capacity ) )
        return false;

    const characterization_ap_view_t **aps =
        memory_resize( MEMORY_OWNER_UI, wifi_group_aps, capacity, sizeof( *wifi_group_aps ) );
    if( NULL == aps )
        return false;
    wifi_group_aps = aps;

    wifi_network_assignment_t *assignments =
        memory_resize( MEMORY_OWNER_UI, wifi_assignments, capacity, sizeof( *wifi_assignments ) );
    if( NULL == assignments )
        return false;
    wifi_assignments = assignments;

    wifi_assignment_capacity = capacity;
    return true;
}

static int compare_wifi_group_aps( const void *a_left, const void *a_right )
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

static int compare_wifi_assignments( const void *a_left, const void *a_right )
{
    const wifi_network_assignment_t *left = a_left;
    const wifi_network_assignment_t *right = a_right;
    return memcmp( left->bssid, right->bssid, sizeof( left->bssid ) );
}

static const wifi_network_assignment_t *wifi_network_assignment( const uint8_t a_bssid[ 6 ] )
{
    if( NULL == a_bssid || 0U == wifi_assignment_count )
        return NULL;

    wifi_network_assignment_t key;
    memcpy( key.bssid, a_bssid, sizeof( key.bssid ) );
    return bsearch( &key,
                    wifi_assignments,
                    wifi_assignment_count,
                    sizeof( *wifi_assignments ),
                    compare_wifi_assignments );
}

static uint16_t wifi_network_cluster( const characterization_ap_view_t *a_ap )
{
    const wifi_network_assignment_t *assignment =
        NULL != a_ap ? wifi_network_assignment( a_ap->bssid ) : NULL;
    return NULL != assignment ? assignment->cluster : NETWORK_CLUSTER_NONE;
}

/** True when a candidate is listed in the same evidence-based network as a reference AP. */
static bool wifi_same_network( const characterization_ap_view_t *a_candidate,
                               const characterization_ap_view_t *a_reference,
                               uint16_t a_cluster )
{
    return NULL != a_candidate && NULL != a_reference && wifi_view_retained( a_candidate ) &&
           a_candidate->auth_mode == a_reference->auth_mode &&
           0 == strcmp( a_candidate->ssid, a_reference->ssid ) &&
           wifi_network_cluster( a_candidate ) == a_cluster;
}

/*
 * Group retained named APs by SSID/security, then split each group into networks only
 * where characterization evidence conflicts (characterization_grouping).
 * Cost is O(n log n + n * k) for n retained APs and k networks per SSID/security.
 */
static void refresh_wifi_count( void )
{
    wifi_count = 0U;
    wifi_assignment_count = 0U;

    const size_t ap_count = characterization_service_known_access_point_count();
    const size_t required = 0U < ap_count ? ap_count : 1U;
    if( !ensure_wifi_row_capacity( required ) || !ensure_wifi_assignment_capacity( required ) ||
        !ensure_grouping_capacity( required ) )
        return;

    size_t listed = 0U;
    for( size_t index = 0U; index < ap_count; ++index )
    {
        const characterization_ap_view_t *ap =
            characterization_service_known_access_point_at( index );
        if( NULL == ap || !wifi_view_retained( ap ) || '\0' == ap->ssid[ 0 ] )
            continue;
        wifi_group_aps[ listed++ ] = ap;
    }
    if( listed > 1U )
        qsort( wifi_group_aps, listed, sizeof( *wifi_group_aps ), compare_wifi_group_aps );

    size_t run_start = 0U;
    while( run_start < listed )
    {
        const characterization_ap_view_t *first = wifi_group_aps[ run_start ];
        size_t run_end = run_start + 1U;
        while( run_end < listed && wifi_group_aps[ run_end ]->auth_mode == first->auth_mode &&
               0 == strcmp( wifi_group_aps[ run_end ]->ssid, first->ssid ) )
            ++run_end;

        const size_t run_length = run_end - run_start;
        for( size_t member = 0U; member < run_length; ++member )
        {
            const characterization_ap_view_t *ap = wifi_group_aps[ run_start + member ];
            grouping_members[ member ] = ( characterization_group_member_t ){
                .evidence = ap->network_evidence,
                .location_valid = ap->last_observed_location_valid,
                .latitude_deg = ap->last_observed_latitude_deg,
                .longitude_deg = ap->last_observed_longitude_deg,
            };
        }

        const size_t clusters = partition_group_run( run_length );
        for( size_t cluster = 0U; cluster < clusters; ++cluster )
        {
            wifi_list_row_t *row = &wifi_rows[ wifi_count++ ];
            const characterization_ap_view_t *representative = NULL;
            memset( row, 0, sizeof( *row ) );
            row->cluster = (uint16_t)cluster;
            row->cluster_count = (uint16_t)clusters;

            for( size_t member = 0U; member < run_length; ++member )
            {
                if( cluster != grouping_members[ member ].cluster )
                    continue;

                const characterization_ap_view_t *ap = wifi_group_aps[ run_start + member ];
                ++row->visible_bssid_count;
                if( better_wifi_representative( ap, representative ) )
                    representative = ap;

                wifi_network_assignment_t *assignment =
                    &wifi_assignments[ wifi_assignment_count++ ];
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

    if( wifi_assignment_count > 1U )
        qsort( wifi_assignments,
               wifi_assignment_count,
               sizeof( *wifi_assignments ),
               compare_wifi_assignments );
    if( wifi_count > 1U )
        qsort( wifi_rows, wifi_count, sizeof( *wifi_rows ), compare_wifi_rows );

    if( selected_bssid_valid )
    {
        const wifi_network_assignment_t *selected = wifi_network_assignment( selected_bssid );
        if( NULL != selected )
        {
            selected_cluster = selected->cluster;
            selected_cluster_count = selected->cluster_count;
        }
    }

    const size_t max_offset = wifi_count > VISIBLE_ROWS ? wifi_count - VISIBLE_ROWS : 0U;
    if( wifi_scroll_offset > max_offset )
        wifi_scroll_offset = max_offset;
}

static void select_bssid( const uint8_t a_bssid[ 6 ] )
{
    if( NULL == a_bssid )
        return;

    memcpy( selected_bssid, a_bssid, sizeof( selected_bssid ) );
    selected_bssid_valid = true;
}

static void select_network( const characterization_ap_view_t *a_ap )
{
    if( NULL == a_ap )
        return;

    select_bssid( a_ap->bssid );
    snprintf( selected_ssid, sizeof( selected_ssid ), "%s", a_ap->ssid );
    selected_auth_mode = a_ap->auth_mode;

    const wifi_network_assignment_t *assignment = wifi_network_assignment( a_ap->bssid );
    selected_cluster = NULL != assignment ? assignment->cluster : 0U;
    selected_cluster_count = NULL != assignment ? assignment->cluster_count : 1U;
}

static const characterization_ap_view_t *selected_access_point( void )
{
    if( !selected_bssid_valid || '\0' == selected_ssid[ 0 ] )
        return NULL;

    /*
     * Prefer the selected network; if regrouping left it empty, fall back to the best AP
     * with the same SSID/security rather than closing the view.
     */
    const characterization_ap_view_t *selected = NULL;
    const characterization_ap_view_t *fallback = NULL;
    for( size_t index = 0U; index < characterization_service_known_access_point_count(); ++index )
    {
        const characterization_ap_view_t *ap =
            characterization_service_known_access_point_at( index );
        if( NULL == ap || !wifi_view_retained( ap ) || ap->auth_mode != selected_auth_mode ||
            0 != strcmp( ap->ssid, selected_ssid ) )
            continue;

        if( wifi_network_cluster( ap ) == selected_cluster )
        {
            if( better_wifi_representative( ap, selected ) )
                selected = ap;
        }
        else if( better_wifi_representative( ap, fallback ) )
            fallback = ap;
    }

    if( NULL == selected && NULL != fallback )
    {
        const wifi_network_assignment_t *assignment = wifi_network_assignment( fallback->bssid );
        selected = fallback;
        selected_cluster = NULL != assignment ? assignment->cluster : NETWORK_CLUSTER_NONE;
        selected_cluster_count = NULL != assignment ? assignment->cluster_count : 1U;
    }

    if( NULL != selected )
        select_bssid( selected->bssid );
    return selected;
}

static void close_stale_wifi_views( void )
{
    if( bssid_detail_open && !bssid_detail_historical )
    {
        const characterization_ap_view_t *ap =
            characterization_service_known_access_point_find( bssid_detail_bssid );
        if( NULL == ap || !wifi_view_retained( ap ) )
        {
            bssid_detail_open = false;
            bssid_detail_scroll_offset = 0U;
        }
    }

    if( !( detail_open || credential_view_open ) )
        return;

    if( NULL != selected_access_point() )
        return;

    detail_open = false;
    credential_view_open = false;
    bssid_detail_open = false;
    bssid_detail_historical = false;
    memset( bssid_detail_ssid, 0, sizeof( bssid_detail_ssid ) );
    bssid_detail_auth_mode = WIFI_AUTH_OPEN;
    bssid_detail_scroll_offset = 0U;
    selected_bssid_valid = false;
    memset( selected_bssid, 0, sizeof( selected_bssid ) );
    memset( selected_ssid, 0, sizeof( selected_ssid ) );
}

static void scroll_wifi_list( int a_rows )
{
    if( 0 == a_rows || wifi_count <= VISIBLE_ROWS )
        return;

    const size_t max_offset = wifi_count - VISIBLE_ROWS;
    if( a_rows < 0 )
    {
        const size_t amount = (size_t)( -a_rows );
        wifi_scroll_offset = amount > wifi_scroll_offset ? 0U : wifi_scroll_offset - amount;
    }
    else
    {
        const size_t amount = (size_t)a_rows;
        wifi_scroll_offset =
            amount > max_offset - wifi_scroll_offset ? max_offset : wifi_scroll_offset + amount;
    }
}

static void draw_status_indicator( int a_x, int a_y, characterization_status_t a_status )
{
    const uint16_t color = status_color( a_status );

    if( CHARACTERIZATION_STATUS_RED == a_status )
    {
        display_fill_rect( a_x, a_y, 2, 2, color );
        display_fill_rect( a_x + 2, a_y + 2, 2, 2, color );
        display_fill_rect( a_x + 4, a_y + 4, 2, 2, color );
        display_fill_rect( a_x + 6, a_y + 6, 2, 2, color );
        display_fill_rect( a_x + 6, a_y, 2, 2, color );
        display_fill_rect( a_x + 4, a_y + 2, 2, 2, color );
        display_fill_rect( a_x + 2, a_y + 4, 2, 2, color );
        display_fill_rect( a_x, a_y + 6, 2, 2, color );
        return;
    }

    display_fill_rect( a_x, a_y + 4, 2, 2, color );
    display_fill_rect( a_x + 2, a_y + 6, 2, 2, color );
    display_fill_rect( a_x + 4, a_y + 4, 2, 2, color );
    display_fill_rect( a_x + 6, a_y + 2, 2, 2, color );
}

static unsigned characterization_activity_priority( characterization_activity_t a_activity )
{
    switch( a_activity )
    {
        case CHARACTERIZATION_ACTIVITY_HTTPS:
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

static const characterization_ap_view_t *
wifi_group_characterization_view( const characterization_ap_view_t *a_representative )
{
    if( NULL == a_representative )
        return NULL;

    const characterization_ap_view_t *selected = a_representative;
    unsigned selected_priority =
        characterization_activity_priority( selected->characterization_activity );
    const uint16_t cluster = wifi_network_cluster( a_representative );

    for( size_t index = 0U; index < characterization_service_known_access_point_count(); ++index )
    {
        const characterization_ap_view_t *candidate =
            characterization_service_known_access_point_at( index );
        if( !wifi_same_network( candidate, a_representative, cluster ) )
            continue;

        const unsigned priority =
            characterization_activity_priority( candidate->characterization_activity );
        if( priority > selected_priority )
        {
            selected = candidate;
            selected_priority = priority;
        }
    }

    return selected;
}

static void format_characterization_activity( const characterization_ap_view_t *a_ap,
                                              char a_text[ 8 ] )
{
    if( NULL == a_text )
        return;

    a_text[ 0 ] = '\0';
    if( NULL == a_ap )
        return;

    switch( a_ap->characterization_activity )
    {
        case CHARACTERIZATION_ACTIVITY_SIGNAL_GATE:
            snprintf( a_text, 8, "< %d", a_ap->characterization_threshold_dbm );
            break;
        case CHARACTERIZATION_ACTIVITY_QUEUED:
            snprintf( a_text, 8, "Q" );
            break;
        case CHARACTERIZATION_ACTIVITY_JOIN:
            snprintf( a_text, 8, "JOIN" );
            break;
        case CHARACTERIZATION_ACTIVITY_HTTPS:
            snprintf( a_text, 8, "HTTPS" );
            break;
        case CHARACTERIZATION_ACTIVITY_PREEMPTED:
            snprintf( a_text, 8, "PRE" );
            break;
        case CHARACTERIZATION_ACTIVITY_NONE:
        default:
            break;
    }
}

static void draw_wifi_column_headers( void )
{
    ui_draw_text( 22, 39, "NETWORK", HOTSPOTTER_COLOR_MUTED, 1U );
    ui_draw_text( 165, 39, "SIGNAL", HOTSPOTTER_COLOR_MUTED, 1U );
    ui_draw_text( 220, 39, "SEC", HOTSPOTTER_COLOR_MUTED, 1U );
    ui_draw_text( 264, 39, "CHAR", HOTSPOTTER_COLOR_MUTED, 1U );
    display_fill_rect( 0, LIST_HEADER_DIVIDER_Y, SCROLLBAR_X - 2, 1, HOTSPOTTER_COLOR_BORDER );
}

static void draw_hotspot_column_headers( void )
{
    ui_draw_text( 12, 39, "NETWORK", HOTSPOTTER_COLOR_MUTED, 1U );
    ui_draw_text( 158, 39, "SEC", HOTSPOTTER_COLOR_MUTED, 1U );
    ui_draw_text( 206, 39, "DISTANCE", HOTSPOTTER_COLOR_MUTED, 1U );
    ui_draw_text( 270, 39, "APS", HOTSPOTTER_COLOR_MUTED, 1U );
    display_fill_rect( 0, LIST_HEADER_DIVIDER_Y, SCROLLBAR_X - 2, 1, HOTSPOTTER_COLOR_BORDER );
}

static void draw_vertical_scrollbar(
    size_t a_total, size_t a_visible, size_t a_offset, int a_top, int a_bottom )
{
    if( 0U == a_visible || a_bottom <= a_top )
        return;

    ui_draw_text( SCROLLBAR_X + 7, a_top + 8, "^", HOTSPOTTER_COLOR_MUTED, 1U );
    ui_draw_text(
        SCROLLBAR_X + 7, a_bottom - SCROLLBAR_BUTTON_HEIGHT + 8, "v", HOTSPOTTER_COLOR_MUTED, 1U );

    const int track_top = a_top + SCROLLBAR_BUTTON_HEIGHT + 2;
    const int track_bottom = a_bottom - SCROLLBAR_BUTTON_HEIGHT - 2;
    const int track_height = track_bottom - track_top;
    if( track_height <= 0 )
        return;

    const int track_x = SCROLLBAR_X + SCROLLBAR_TRACK_X_OFFSET;
    display_fill_rect(
        track_x, track_top, SCROLLBAR_TRACK_WIDTH, track_height, HOTSPOTTER_COLOR_BORDER );

    const bool scrollable = a_total > a_visible;
    int thumb_height = track_height;
    if( scrollable )
    {
        thumb_height = (int)( (size_t)track_height * a_visible / a_total );
        if( thumb_height < SCROLLBAR_MIN_THUMB_HEIGHT )
            thumb_height = SCROLLBAR_MIN_THUMB_HEIGHT;
        if( thumb_height > track_height )
            thumb_height = track_height;
    }

    const size_t max_offset = scrollable ? a_total - a_visible : 0U;
    const int travel = track_height - thumb_height;
    const int thumb_y =
        track_top + ( 0U == max_offset ? 0 : (int)( (size_t)travel * a_offset / max_offset ) );

    display_fill_rect(
        track_x, thumb_y, SCROLLBAR_TRACK_WIDTH, thumb_height, HOTSPOTTER_COLOR_MUTED );
}

static int vertical_scrollbar_hit(
    size_t a_total, size_t a_visible, int a_top, int a_bottom, uint16_t a_x, uint16_t a_y )
{
    if( a_total <= a_visible || 0U == a_visible )
        return 0;

    const ui_button_t up = {
        SCROLLBAR_X, a_top, SCROLLBAR_WIDTH, SCROLLBAR_BUTTON_HEIGHT, "^", true };
    const ui_button_t down = { SCROLLBAR_X,
                               a_bottom - SCROLLBAR_BUTTON_HEIGHT,
                               SCROLLBAR_WIDTH,
                               SCROLLBAR_BUTTON_HEIGHT,
                               "v",
                               true };

    if( ui_button_hit( &up, a_x, a_y ) )
        return -1;
    if( ui_button_hit( &down, a_x, a_y ) )
        return 1;
    return 0;
}

static bool vertical_scrollbar_contains( size_t a_total, size_t a_visible, uint16_t a_x )
{
    return a_total > a_visible && a_x >= SCROLLBAR_X && a_x < SCROLLBAR_X + SCROLLBAR_WIDTH;
}

static void draw_wifi_list( void )
{
    draw_header( "HOTSPOTTER" );
    draw_wifi_column_headers();
    ui_tabs_draw( tab_labels, UI_TAB_COUNT, active_tab );

    size_t visible = wifi_count < VISIBLE_ROWS ? wifi_count : VISIBLE_ROWS;
    for( size_t row = 0U; row < visible; ++row )
    {
        const size_t index = wifi_scroll_offset + row;
        int y = LIST_TOP + (int)( row * ROW_HEIGHT );

        const wifi_list_row_t *list_row = &wifi_rows[ index ];
        const characterization_ap_view_t *ap =
            characterization_service_known_access_point_find( list_row->representative_bssid );
        if( NULL == ap )
            continue;

        draw_status_indicator( 8, y + 9, ap->status );

        char name[ 32 ];
        const unsigned network = (unsigned)list_row->cluster + 1U;
        if( list_row->cluster_count > 1U && list_row->visible_bssid_count > 1U )
            snprintf( name,
                      sizeof( name ),
                      "%.12s #%u x%u",
                      ap->ssid,
                      network,
                      (unsigned)list_row->visible_bssid_count );
        else if( list_row->cluster_count > 1U )
            snprintf( name, sizeof( name ), "%.16s #%u", ap->ssid, network );
        else if( list_row->visible_bssid_count > 1U )
            snprintf( name,
                      sizeof( name ),
                      "%.17s x%u",
                      ap->ssid,
                      (unsigned)list_row->visible_bssid_count );
        else
            snprintf( name, sizeof( name ), "%.20s", ap->ssid );
        ui_draw_text( 22, y + 8, name, HOTSPOTTER_COLOR_TEXT, 1U );

        char rssi[ 15 ];
        if( ap->currently_observed )
            snprintf( rssi, sizeof( rssi ), "%d dBm", ap->rssi_dbm );
        else
            snprintf( rssi, sizeof( rssi ), "RECENT" );
        ui_draw_text( 165, y + 8, rssi, HOTSPOTTER_COLOR_MUTED, 1U );

        ui_draw_text( 220,
                      y + 8,
                      ap->security_label,
                      ap->eligible ? HOTSPOTTER_COLOR_BRAND_YELLOW : HOTSPOTTER_COLOR_MUTED,
                      1U );

        const characterization_ap_view_t *activity = wifi_group_characterization_view( ap );
        char activity_text[ 8 ];
        format_characterization_activity( activity, activity_text );
        ui_draw_text( 264, y + 8, activity_text, HOTSPOTTER_COLOR_MUTED, 1U );
    }

    if( 0U == wifi_count )
        ui_draw_text( 64, 112, "LOOKING FOR ACCESS POINTS", HOTSPOTTER_COLOR_MUTED, 1U );

    draw_vertical_scrollbar( wifi_count, VISIBLE_ROWS, wifi_scroll_offset, LIST_TOP, LIST_BOTTOM );
}

static void begin_credential_editor( const characterization_ap_view_t *a_ap )
{
    if( NULL == a_ap )
        return;

    snprintf( credential_ssid, sizeof( credential_ssid ), "%s", a_ap->ssid );
    memcpy( credential_bssid, a_ap->bssid, sizeof( credential_bssid ) );
    credential_auth_mode = a_ap->auth_mode;
    snprintf( credential_security_label,
              sizeof( credential_security_label ),
              "%s",
              a_ap->security_label );
    memset( credential_password, 0, sizeof( credential_password ) );
    const hotspotter_network_profile_t *profile = NULL;
    if( '\0' != a_ap->profile_id[ 0 ] )
        profile = profile_service_get( a_ap->profile_id );
    credential_edit_existing = NULL != profile;
    if( NULL != profile )
        snprintf( credential_password, sizeof( credential_password ), "%s", profile->password );
    credential_password_length =
        strnlen( credential_password, HOTSPOTTER_PROFILE_PASSWORD_MAX_LENGTH );
    credential_result = ESP_OK;
    credential_editor_open = true;
}

static void close_credential_editor( void )
{
    memset( credential_password, 0, sizeof( credential_password ) );
    credential_password_length = 0U;
    credential_edit_existing = false;
    credential_editor_open = false;
}

static void credential_backspace( void )
{
    if( 0U == credential_password_length )
        return;

    --credential_password_length;
    credential_password[ credential_password_length ] = '\0';
}

/* An empty password on an existing profile is a request to forget that profile. */
static bool credential_remove_requested( void )
{
    return credential_edit_existing && 0U == credential_password_length;
}

static bool credential_save_enabled( void )
{
    return 0U < credential_password_length || credential_edit_existing;
}

static void remove_credentials( void )
{
    const hotspotter_network_profile_t *profile =
        profile_service_find( credential_ssid, credential_auth_mode );
    if( NULL != profile )
    {
        credential_result = profile_service_remove( profile->id );
        if( ESP_OK != credential_result )
            return;
    }

    /* No recheck: without credentials a secured AP is no longer eligible. */
    characterization_service_profiles_changed();
    refresh_wifi_count();
    close_credential_editor();
}

static void save_credentials( void )
{
    if( !credential_save_enabled() )
        return;

    if( 0U == credential_password_length )
    {
        remove_credentials();
        return;
    }

    credential_result =
        profile_service_save( credential_ssid, credential_auth_mode, credential_password, NULL );
    if( ESP_OK != credential_result )
        return;

    characterization_service_profiles_changed();
    refresh_wifi_count();
    close_credential_editor();

    const characterization_ap_view_t *ap = selected_access_point();
    if( NULL != ap )
        (void)characterization_service_request( ap->bssid );
    else
    {
        detail_open = false;
        selected_bssid_valid = false;
        memset( selected_bssid, 0, sizeof( selected_bssid ) );
        memset( selected_ssid, 0, sizeof( selected_ssid ) );
    }
}

static void draw_credential_editor( void )
{
    display_clear( HOTSPOTTER_COLOR_BACKGROUND );
    draw_header( credential_edit_existing ? "EDIT NETWORK" : "ADD NETWORK" );

    char line[ 64 ];
    snprintf( line, sizeof( line ), "SSID: %.44s", credential_ssid );
    ui_draw_text( 12, 52, line, HOTSPOTTER_COLOR_TEXT, 1U );

    snprintf( line, sizeof( line ), "SECURITY: %s", credential_security_label );
    ui_draw_text( 12, 74, line, HOTSPOTTER_COLOR_BRAND_YELLOW, 1U );

    ui_draw_text( 12, 104, "PASSWORD", HOTSPOTTER_COLOR_MUTED, 1U );
    display_fill_rect( 12, 120, 296, 36, HOTSPOTTER_COLOR_SURFACE_ALT );

    const char *visible_password = credential_password;
    if( credential_password_length > PASSWORD_VISIBLE_MAX )
        visible_password += credential_password_length - PASSWORD_VISIBLE_MAX;
    ui_draw_text( 20, 133, visible_password, HOTSPOTTER_COLOR_TEXT, 1U );

    const bool removing = credential_remove_requested();
    if( ESP_OK != credential_result )
    {
        snprintf( line,
                  sizeof( line ),
                  "%s FAILED: %s",
                  removing ? "REMOVE" : "SAVE",
                  esp_err_to_name( credential_result ) );
        ui_draw_text( 12, 164, line, HOTSPOTTER_COLOR_STATUS_RED, 1U );
    }
    else if( removing )
        ui_draw_text( 12, 164, "Empty password removes credentials", HOTSPOTTER_COLOR_MUTED, 1U );
    else if( credential_edit_existing )
        ui_draw_text( 12, 164, "Clear password to remove credentials", HOTSPOTTER_COLOR_MUTED, 1U );
    else
        ui_draw_text( 12, 164, "Type on the T-Deck keyboard", HOTSPOTTER_COLOR_MUTED, 1U );

    const ui_button_t cancel = { 10, 190, 86, 36, "CANCEL", true };
    const ui_button_t erase = { 105, 190, 100, 36, "BACKSPACE", 0U < credential_password_length };
    const ui_button_t save = {
        214, 190, 96, 36, removing ? "REMOVE" : "SAVE", credential_save_enabled() };
    ui_button_draw( &cancel );
    ui_button_draw( &erase );
    ui_button_draw( &save );
}

static void close_credential_view( void )
{
    credential_view_open = false;
}

static void draw_credential_view( void )
{
    display_clear( HOTSPOTTER_COLOR_BACKGROUND );
    draw_header( "NETWORK CREDENTIALS" );

    if( !selected_bssid_valid )
        return;

    const characterization_ap_view_t *ap =
        characterization_service_known_access_point_find( selected_bssid );
    if( NULL == ap || '\0' == ap->profile_id[ 0 ] )
        return;

    const hotspotter_network_profile_t *profile = profile_service_get( ap->profile_id );
    if( NULL == profile )
        return;

    char line[ 80 ];
    snprintf( line, sizeof( line ), "SSID: %.44s", profile->ssid );
    ui_draw_text( 12, 56, line, HOTSPOTTER_COLOR_TEXT, 1U );

    snprintf( line, sizeof( line ), "SECURITY: %s", ap->security_label );
    ui_draw_text( 12, 80, line, HOTSPOTTER_COLOR_BRAND_YELLOW, 1U );

    ui_draw_text( 12, 112, "PASSWORD", HOTSPOTTER_COLOR_MUTED, 1U );
    display_fill_rect( 12, 128, 296, 34, HOTSPOTTER_COLOR_SURFACE_ALT );
    ui_draw_text( 20,
                  140,
                  '\0' != profile->password[ 0 ] ? profile->password : "<none>",
                  HOTSPOTTER_COLOR_TEXT,
                  1U );

    ui_draw_text( 12, 172, "Stored in internal LittleFS", HOTSPOTTER_COLOR_MUTED, 1U );

    const ui_button_t close = { 42, 194, 104, 34, "CLOSE", true };
    const ui_button_t edit = { 174, 194, 104, 34, "EDIT", true };
    ui_button_draw( &close );
    ui_button_draw( &edit );
}

static size_t wifi_detail_bssid_count( const characterization_ap_view_t *a_ap )
{
    if( NULL == a_ap )
        return 0U;

    size_t count = 0U;
    const uint16_t cluster = wifi_network_cluster( a_ap );
    for( size_t index = 0U; index < characterization_service_known_access_point_count(); ++index )
    {
        if( wifi_same_network(
                characterization_service_known_access_point_at( index ), a_ap, cluster ) )
            ++count;
    }
    return count;
}

static const characterization_ap_view_t *
wifi_detail_bssid_at( const characterization_ap_view_t *a_ap, size_t a_group_index )
{
    if( NULL == a_ap )
        return NULL;

    size_t group_index = 0U;
    const uint16_t cluster = wifi_network_cluster( a_ap );
    for( size_t index = 0U; index < characterization_service_known_access_point_count(); ++index )
    {
        const characterization_ap_view_t *candidate =
            characterization_service_known_access_point_at( index );
        if( !wifi_same_network( candidate, a_ap, cluster ) )
            continue;
        if( group_index++ == a_group_index )
            return candidate;
    }
    return NULL;
}

static void format_bssid_activity( const characterization_ap_view_t *a_ap, char a_text[ 8 ] )
{
    format_characterization_activity( a_ap, a_text );
    if( NULL == a_ap || '\0' != a_text[ 0 ] )
        return;

    if( a_ap->characterized && ( CHARACTERIZATION_STATUS_GREEN == a_ap->status ||
                                 CHARACTERIZATION_STATUS_YELLOW == a_ap->status ) )
        snprintf( a_text, 8, "DONE" );
    else
        snprintf( a_text, 8, "-" );
}

static void format_ipv4( uint32_t a_address, char a_text[ 16 ] )
{
    const uint8_t *bytes = (const uint8_t *)&a_address;
    snprintf( a_text, 16, "%u.%u.%u.%u", bytes[ 0 ], bytes[ 1 ], bytes[ 2 ], bytes[ 3 ] );
}

static size_t bssid_detail_line_count( const characterization_ap_view_t *a_ap )
{
    if( !bssid_detail_historical && NULL == a_ap )
        return 0U;

    const char *detail_ssid = bssid_detail_historical ? bssid_detail_ssid : a_ap->ssid;
    const wifi_auth_mode_t detail_auth_mode =
        bssid_detail_historical ? bssid_detail_auth_mode : a_ap->auth_mode;

    characterization_history_entry_t history = { 0 };
    characterization_network_config_t network = { 0 };
    const bool have_history =
        ESP_OK == characterization_history_detail(
                      bssid_detail_bssid, detail_ssid, detail_auth_mode, &history, &network );

    size_t count = 6U;
    if( have_history )
    {
        count += 10U;
        if( history.location_valid )
            ++count;
        if( network.gateway_mac_valid )
            ++count;
    }
    else
        ++count;
    return count;
}

static size_t bssid_detail_max_offset( const characterization_ap_view_t *a_ap )
{
    const size_t count = bssid_detail_line_count( a_ap );
    return count > BSSID_DETAIL_VISIBLE_LINES ? count - BSSID_DETAIL_VISIBLE_LINES : 0U;
}

static void draw_bssid_detail( void )
{
    display_clear( HOTSPOTTER_COLOR_BACKGROUND );
    draw_header( "BSSID DETAIL" );

    const characterization_ap_view_t *ap =
        characterization_service_known_access_point_find( bssid_detail_bssid );
    if( !bssid_detail_historical && ( NULL == ap || !wifi_view_retained( ap ) ) )
    {
        bssid_detail_open = false;
        return;
    }

    const char *detail_ssid = bssid_detail_historical ? bssid_detail_ssid : ap->ssid;
    const wifi_auth_mode_t detail_auth_mode =
        bssid_detail_historical ? bssid_detail_auth_mode : ap->auth_mode;

    characterization_history_entry_t history = { 0 };
    characterization_network_config_t network = { 0 };
    const bool have_history =
        ESP_OK == characterization_history_detail(
                      bssid_detail_bssid, detail_ssid, detail_auth_mode, &history, &network );
    if( bssid_detail_historical && !have_history )
    {
        bssid_detail_open = false;
        return;
    }

    /* Static: 1.1 KB is too large for the main-task stack alongside float formatting. */
    static char lines[ 18 ][ 64 ];
    size_t count = 0U;
    snprintf( lines[ count++ ],
              sizeof( lines[ 0 ] ),
              "%02X:%02X:%02X:%02X:%02X:%02X",
              bssid_detail_bssid[ 0 ],
              bssid_detail_bssid[ 1 ],
              bssid_detail_bssid[ 2 ],
              bssid_detail_bssid[ 3 ],
              bssid_detail_bssid[ 4 ],
              bssid_detail_bssid[ 5 ] );
    snprintf( lines[ count++ ], sizeof( lines[ 0 ] ), "SSID: %.32s", detail_ssid );
    snprintf( lines[ count++ ],
              sizeof( lines[ 0 ] ),
              "SECURITY: %s",
              bssid_detail_historical ? auth_mode_label( detail_auth_mode ) : ap->security_label );

    const char *vendor = oui_database_lookup( bssid_detail_bssid );
    if( NULL != vendor )
        snprintf( lines[ count++ ], sizeof( lines[ 0 ] ), "VENDOR: %.42s", vendor );
    else if( 0U != ( bssid_detail_bssid[ 0 ] & 0x02U ) )
        snprintf( lines[ count++ ], sizeof( lines[ 0 ] ), "VENDOR: LOCAL/RANDOMIZED MAC" );
    else
        snprintf( lines[ count++ ], sizeof( lines[ 0 ] ), "VENDOR: UNKNOWN" );

    if( bssid_detail_historical )
    {
        snprintf( lines[ count++ ], sizeof( lines[ 0 ] ), "LAST RSSI: %d dBm", history.rssi_last );
        snprintf( lines[ count++ ],
                  sizeof( lines[ 0 ] ),
                  "STATUS: %s",
                  CHARACTERIZATION_STATUS_GREEN == history.status ? "GREEN" : "YELLOW" );
    }
    else
    {
        snprintf( lines[ count++ ],
                  sizeof( lines[ 0 ] ),
                  "%s: %d dBm   CHANNEL: %u",
                  ap->currently_observed ? "SIGNAL" : "LAST SIGNAL",
                  ap->rssi_dbm,
                  ap->channel );

        char activity[ 8 ];
        format_bssid_activity( ap, activity );
        snprintf( lines[ count++ ], sizeof( lines[ 0 ] ), "STATE: %s", activity );
    }

    if( have_history )
    {
        char ip[ 16 ];
        format_ipv4( network.client_ip, ip );
        snprintf( lines[ count++ ], sizeof( lines[ 0 ] ), "CLIENT IP: %s", ip );
        format_ipv4( network.netmask, ip );
        snprintf( lines[ count++ ], sizeof( lines[ 0 ] ), "NETMASK: %s", ip );
        format_ipv4( network.gateway, ip );
        snprintf( lines[ count++ ], sizeof( lines[ 0 ] ), "GATEWAY: %s", ip );
        if( network.gateway_mac_valid )
            snprintf( lines[ count++ ],
                      sizeof( lines[ 0 ] ),
                      "GATEWAY MAC: %02X:%02X:%02X:%02X:%02X:%02X",
                      network.gateway_mac[ 0 ],
                      network.gateway_mac[ 1 ],
                      network.gateway_mac[ 2 ],
                      network.gateway_mac[ 3 ],
                      network.gateway_mac[ 4 ],
                      network.gateway_mac[ 5 ] );
        format_ipv4( network.dns_main, ip );
        snprintf( lines[ count++ ], sizeof( lines[ 0 ] ), "DNS 1: %s", ip );
        format_ipv4( network.dns_backup, ip );
        snprintf( lines[ count++ ], sizeof( lines[ 0 ] ), "DNS 2: %s", ip );
        format_ipv4( network.dns_fallback, ip );
        snprintf( lines[ count++ ], sizeof( lines[ 0 ] ), "DNS FALLBACK: %s", ip );
        snprintf( lines[ count++ ],
                  sizeof( lines[ 0 ] ),
                  "PUBLIC IP: %s",
                  '\0' != network.public_ip[ 0 ] ? network.public_ip : "-" );
        snprintf( lines[ count++ ],
                  sizeof( lines[ 0 ] ),
                  "CLOUDFLARE COLO: %s",
                  '\0' != network.cloudflare_colo[ 0 ] ? network.cloudflare_colo : "-" );
        char timestamp[ 32 ];
        if( 0 < history.validated_at &&
            time_service_format_iso8601_utc(
                (time_t)history.validated_at, timestamp, sizeof( timestamp ) ) )
            snprintf( lines[ count++ ], sizeof( lines[ 0 ] ), "VALIDATED: %.24s", timestamp );
        else
            snprintf( lines[ count++ ], sizeof( lines[ 0 ] ), "VALIDATED: unknown" );
        snprintf( lines[ count++ ],
                  sizeof( lines[ 0 ] ),
                  "SUCCESSES: %lu",
                  (unsigned long)history.success_count );
        if( history.location_valid )
            snprintf( lines[ count++ ],
                      sizeof( lines[ 0 ] ),
                      "LOCATION CENTER: %.5f, %.5f",
                      history.centroid_latitude_deg,
                      history.centroid_longitude_deg );
    }
    else
        snprintf( lines[ count++ ], sizeof( lines[ 0 ] ), "NO DURABLE CHARACTERIZATION DETAIL" );

    const size_t max_offset =
        count > BSSID_DETAIL_VISIBLE_LINES ? count - BSSID_DETAIL_VISIBLE_LINES : 0U;
    if( bssid_detail_scroll_offset > max_offset )
        bssid_detail_scroll_offset = max_offset;
    const size_t visible = count - bssid_detail_scroll_offset < BSSID_DETAIL_VISIBLE_LINES
                               ? count - bssid_detail_scroll_offset
                               : BSSID_DETAIL_VISIBLE_LINES;
    for( size_t row = 0U; row < visible; ++row )
        ui_draw_text( 12,
                      BSSID_DETAIL_LIST_TOP + (int)( row * BSSID_DETAIL_LINE_HEIGHT ),
                      lines[ bssid_detail_scroll_offset + row ],
                      0U == row && 0U == bssid_detail_scroll_offset
                          ? status_color( bssid_detail_historical
                                              ? (characterization_status_t)history.status
                                              : ap->status )
                          : HOTSPOTTER_COLOR_TEXT,
                      1U );

    draw_vertical_scrollbar( count,
                             BSSID_DETAIL_VISIBLE_LINES,
                             bssid_detail_scroll_offset,
                             BSSID_DETAIL_LIST_TOP,
                             BSSID_DETAIL_LIST_BOTTOM );

    const ui_button_t back = { 10, 204, 96, 28, "BACK", true };
    ui_button_draw( &back );
    if( !bssid_detail_historical )
    {
        const ui_button_t recheck = {
            204,
            204,
            106,
            28,
            NULL != ap && ap->characterization_pending ? "CHECKING" : "RECHECK",
            NULL != ap && !ap->characterization_pending && ap->eligible && ap->currently_observed,
        };
        ui_button_draw( &recheck );
    }
}

static void draw_wifi_detail( void )
{
    display_clear( HOTSPOTTER_COLOR_BACKGROUND );
    draw_header( "NETWORK" );

    if( !selected_bssid_valid )
        return;

    const characterization_ap_view_t *ap = selected_access_point();
    if( NULL == ap )
        return;

    char line[ 64 ];
    draw_status_indicator( 10, 43, ap->status );
    ui_draw_text( 26, 42, status_text( ap ), status_color( ap->status ), 1U );

    if( selected_cluster_count > 1U && NETWORK_CLUSTER_NONE != selected_cluster )
        snprintf( line,
                  sizeof( line ),
                  "SSID: %.38s #%u",
                  '\0' != ap->ssid[ 0 ] ? ap->ssid : "<hidden>",
                  (unsigned)selected_cluster + 1U );
    else
        snprintf(
            line, sizeof( line ), "SSID: %.44s", '\0' != ap->ssid[ 0 ] ? ap->ssid : "<hidden>" );
    ui_draw_text( 10, 60, line, HOTSPOTTER_COLOR_TEXT, 1U );

    const size_t bssid_count = wifi_detail_bssid_count( ap );
    snprintf( line,
              sizeof( line ),
              "%s  %u BSSID%s",
              ap->security_label,
              (unsigned)bssid_count,
              1U == bssid_count ? "" : "s" );
    ui_draw_text( 10, 78, line, HOTSPOTTER_COLOR_BRAND_YELLOW, 1U );

    ui_draw_text( 20, 94, "BSSID", HOTSPOTTER_COLOR_MUTED, 1U );
    ui_draw_text( 132, 94, "RSSI", HOTSPOTTER_COLOR_MUTED, 1U );
    ui_draw_text( 180, 94, "CH", HOTSPOTTER_COLOR_MUTED, 1U );
    ui_draw_text( 216, 94, "STATE", HOTSPOTTER_COLOR_MUTED, 1U );

    const size_t max_offset =
        bssid_count > WIFI_DETAIL_VISIBLE_ROWS ? bssid_count - WIFI_DETAIL_VISIBLE_ROWS : 0U;
    if( wifi_detail_scroll_offset > max_offset )
        wifi_detail_scroll_offset = max_offset;

    const size_t visible = bssid_count - wifi_detail_scroll_offset < WIFI_DETAIL_VISIBLE_ROWS
                               ? bssid_count - wifi_detail_scroll_offset
                               : WIFI_DETAIL_VISIBLE_ROWS;
    for( size_t row = 0U; row < visible; ++row )
    {
        const characterization_ap_view_t *member =
            wifi_detail_bssid_at( ap, wifi_detail_scroll_offset + row );
        if( NULL == member )
            continue;

        const int y = WIFI_DETAIL_LIST_TOP + (int)( row * WIFI_DETAIL_ROW_HEIGHT );
        draw_status_indicator( 8, y + 4, member->status );

        snprintf( line,
                  sizeof( line ),
                  "%02X:%02X:%02X:%02X:%02X:%02X",
                  member->bssid[ 0 ],
                  member->bssid[ 1 ],
                  member->bssid[ 2 ],
                  member->bssid[ 3 ],
                  member->bssid[ 4 ],
                  member->bssid[ 5 ] );
        ui_draw_text( 20, y + 3, line, HOTSPOTTER_COLOR_TEXT, 1U );

        if( member->currently_observed )
            snprintf( line, sizeof( line ), "%d", member->rssi_dbm );
        else
            snprintf( line, sizeof( line ), "REC" );
        ui_draw_text( 132, y + 3, line, HOTSPOTTER_COLOR_MUTED, 1U );

        snprintf( line, sizeof( line ), "%u", member->channel );
        ui_draw_text( 184, y + 3, line, HOTSPOTTER_COLOR_MUTED, 1U );

        char activity[ 8 ];
        format_bssid_activity( member, activity );
        ui_draw_text( 216, y + 3, activity, HOTSPOTTER_COLOR_MUTED, 1U );

        const char *vendor = oui_database_lookup( member->bssid );
        if( NULL != vendor )
            snprintf( line, sizeof( line ), "%.42s", vendor );
        else if( 0U != ( member->bssid[ 0 ] & 0x02U ) )
            snprintf( line, sizeof( line ), "LOCAL/RANDOMIZED MAC" );
        else
            snprintf( line, sizeof( line ), "UNKNOWN MANUFACTURER" );
        ui_draw_text( 20, y + 15, line, HOTSPOTTER_COLOR_MUTED, 1U );
    }

    draw_vertical_scrollbar( bssid_count,
                             WIFI_DETAIL_VISIBLE_ROWS,
                             wifi_detail_scroll_offset,
                             WIFI_DETAIL_LIST_TOP,
                             WIFI_DETAIL_LIST_BOTTOM );

    const ui_button_t back = { 10, 204, 76, 28, "BACK", true };
    const bool has_credentials = '\0' != ap->profile_id[ 0 ];
    const bool can_add_credentials =
        !ap->eligible && WIFI_AUTH_OPEN != ap->auth_mode && '\0' != ap->ssid[ 0 ];
    const ui_button_t credentials = {
        94,
        204,
        102,
        28,
        has_credentials ? "CREDENTIALS" : "ADD CREDS",
        has_credentials || can_add_credentials,
    };
    ui_button_draw( &back );
    ui_button_draw( &credentials );
}

static bool hotspot_distance_and_direction( const gps_snapshot_t *a_gps,
                                            const characterization_history_entry_t *a_entry,
                                            double *a_distance_m,
                                            const char **a_direction )
{
    static const char *const directions[] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };

    if( NULL == a_gps || NULL == a_entry || NULL == a_distance_m || NULL == a_direction ||
        !a_gps->location_valid || !a_entry->location_valid )
        return false;

    const double latitude1 = a_gps->latitude_deg * DEG_TO_RAD;
    const double latitude2 = a_entry->centroid_latitude_deg * DEG_TO_RAD;
    const double delta_latitude =
        ( a_entry->centroid_latitude_deg - a_gps->latitude_deg ) * DEG_TO_RAD;
    const double delta_longitude =
        ( a_entry->centroid_longitude_deg - a_gps->longitude_deg ) * DEG_TO_RAD;

    const double sin_half_latitude = sin( delta_latitude * 0.5 );
    const double sin_half_longitude = sin( delta_longitude * 0.5 );
    const double haversine =
        sin_half_latitude * sin_half_latitude +
        cos( latitude1 ) * cos( latitude2 ) * sin_half_longitude * sin_half_longitude;
    const double arc = 2.0 * atan2( sqrt( haversine ), sqrt( 1.0 - haversine ) );
    *a_distance_m = EARTH_RADIUS_M * arc;

    double bearing = atan2( sin( delta_longitude ) * cos( latitude2 ),
                            cos( latitude1 ) * sin( latitude2 ) -
                                sin( latitude1 ) * cos( latitude2 ) * cos( delta_longitude ) ) *
                     RAD_TO_DEG;
    if( bearing < 0.0 )
        bearing += 360.0;

    const unsigned direction_index = (unsigned)( ( bearing + 22.5 ) / 45.0 ) % 8U;
    *a_direction = directions[ direction_index ];
    return true;
}

static const characterization_history_entry_t *
hotspot_group_entry_at( const hotspot_group_t *a_group, size_t a_group_index )
{
    if( NULL == a_group )
        return NULL;

    size_t group_index = 0U;
    for( size_t index = 0U; index < hotspot_count; ++index )
    {
        if( !hotspot_row_in_group( index, a_group ) )
            continue;
        if( group_index++ == a_group_index )
            return &hotspot_rows[ index ];
    }
    return NULL;
}

static void format_hotspot_distance( char *a_buffer,
                                     size_t a_capacity,
                                     double a_distance_m,
                                     const char *a_direction )
{
    if( NULL == a_buffer || 0U == a_capacity || NULL == a_direction )
        return;

    if( a_distance_m < 1000.0 )
        snprintf( a_buffer, a_capacity, "%.0fm %s", a_distance_m, a_direction );
    else if( a_distance_m < 10000.0 )
        snprintf( a_buffer, a_capacity, "%.1fkm %s", a_distance_m / 1000.0, a_direction );
    else
        snprintf( a_buffer, a_capacity, "%.0fkm %s", a_distance_m / 1000.0, a_direction );
}

static const characterization_history_entry_t *
hotspot_group_nearest_entry( const hotspot_group_t *a_group,
                             const gps_snapshot_t *a_gps,
                             double *a_distance_m,
                             const char **a_direction )
{
    if( NULL == a_group )
        return NULL;

    const characterization_history_entry_t *nearest =
        &hotspot_rows[ a_group->representative_index ];
    if( NULL == a_gps || !a_gps->location_valid )
        return nearest;

    double nearest_distance = 0.0;
    const char *nearest_direction = NULL;
    bool have_distance = false;
    for( size_t index = 0U; index < hotspot_count; ++index )
    {
        if( !hotspot_row_in_group( index, a_group ) )
            continue;

        const characterization_history_entry_t *entry = &hotspot_rows[ index ];
        double distance = 0.0;
        const char *direction = NULL;
        if( !hotspot_distance_and_direction( a_gps, entry, &distance, &direction ) )
            continue;
        if( !have_distance || distance < nearest_distance )
        {
            nearest = entry;
            nearest_distance = distance;
            nearest_direction = direction;
            have_distance = true;
        }
    }

    if( have_distance )
    {
        if( NULL != a_distance_m )
            *a_distance_m = nearest_distance;
        if( NULL != a_direction )
            *a_direction = nearest_direction;
    }
    return nearest;
}

static int compare_hotspot_groups( const void *a_left, const void *a_right )
{
    const hotspot_group_t *left = a_left;
    const hotspot_group_t *right = a_right;

    if( left->distance_valid != right->distance_valid )
        return left->distance_valid ? -1 : 1;
    if( left->distance_valid && left->distance_m != right->distance_m )
        return left->distance_m < right->distance_m ? -1 : 1;

    const int ssid_order = strcmp( left->ssid, right->ssid );
    if( 0 != ssid_order )
        return ssid_order;
    if( left->auth_mode != right->auth_mode )
        return left->auth_mode < right->auth_mode ? -1 : 1;
    return (int)left->cluster - (int)right->cluster;
}

/* Nearest-member distance is computed once per row (O(n)), then groups are sorted. */
static void sort_hotspot_groups_by_distance( void )
{
    if( hotspot_group_count < 2U )
        return;

    for( size_t index = 0U; index < hotspot_group_count; ++index )
        hotspot_groups[ index ].distance_valid = false;

    gps_snapshot_t gps = { 0 };
    if( gps_snapshot_get( &gps ) && gps.location_valid )
    {
        for( size_t row = 0U; row < hotspot_count; ++row )
        {
            double distance = 0.0;
            const char *direction = NULL;
            if( !hotspot_distance_and_direction(
                    &gps, &hotspot_rows[ row ], &distance, &direction ) )
                continue;

            hotspot_group_t *group = &hotspot_groups[ hotspot_row_group[ row ] ];
            if( !group->distance_valid || distance < group->distance_m )
            {
                group->distance_valid = true;
                group->distance_m = distance;
            }
        }
    }

    qsort( hotspot_groups, hotspot_group_count, sizeof( *hotspot_groups ), compare_hotspot_groups );
}

static void draw_hotspots( void )
{
    draw_header( "HOTSPOTTER" );
    draw_hotspot_column_headers();
    ui_tabs_draw( tab_labels, UI_TAB_COUNT, active_tab );

    draw_vertical_scrollbar(
        hotspot_group_count, HOTSPOT_VISIBLE_ROWS, hotspot_scroll_offset, LIST_TOP, LIST_BOTTOM );

    if( !characterization_history_is_available() )
    {
        ui_draw_text( 66, 118, "SD HISTORY UNAVAILABLE", HOTSPOTTER_COLOR_MUTED, 1U );
        return;
    }

    if( 0U == hotspot_group_count )
    {
        ui_draw_text( 72, 118, "NO KNOWN HOTSPOTS", HOTSPOTTER_COLOR_MUTED, 1U );
        return;
    }

    gps_snapshot_t gps = { 0 };
    const bool current_location_valid = gps_snapshot_get( &gps ) && gps.location_valid;

    const size_t visible = hotspot_group_count - hotspot_scroll_offset < HOTSPOT_VISIBLE_ROWS
                               ? hotspot_group_count - hotspot_scroll_offset
                               : HOTSPOT_VISIBLE_ROWS;
    for( size_t row = 0U; row < visible; ++row )
    {
        const size_t index = hotspot_scroll_offset + row;
        const hotspot_group_t *group = &hotspot_groups[ index ];
        const characterization_history_entry_t *entry =
            &hotspot_rows[ group->representative_index ];
        const int y = LIST_TOP + (int)( row * HOTSPOT_ROW_HEIGHT );

        char line[ 34 ];
        if( group->cluster_count > 1U )
            snprintf(
                line, sizeof( line ), "%.17s #%u", entry->ssid, (unsigned)group->cluster + 1U );
        else
            snprintf( line, sizeof( line ), "%.21s", entry->ssid );
        ui_draw_text( 12, y + 8, line, HOTSPOTTER_COLOR_TEXT, 1U );

        ui_draw_text( 158, y + 8, auth_mode_label( group->auth_mode ), HOTSPOTTER_COLOR_MUTED, 1U );

        double distance_m = 0.0;
        const char *direction = NULL;
        if( current_location_valid )
        {
            (void)hotspot_group_nearest_entry( group, &gps, &distance_m, &direction );
            if( NULL != direction )
            {
                format_hotspot_distance( line, sizeof( line ), distance_m, direction );
                ui_draw_text( 206, y + 8, line, HOTSPOTTER_COLOR_BRAND_YELLOW, 1U );
            }
        }

        snprintf( line, sizeof( line ), "%u", (unsigned)group->bssid_count );
        ui_draw_text( 276, y + 8, line, HOTSPOTTER_COLOR_MUTED, 1U );
    }
}

static void draw_hotspot_detail( void )
{
    display_clear( HOTSPOTTER_COLOR_BACKGROUND );
    draw_header( "HOTSPOT" );

    if( hotspot_selected_index >= hotspot_group_count )
    {
        hotspot_detail_open = false;
        return;
    }

    const hotspot_group_t *group = &hotspot_groups[ hotspot_selected_index ];
    char line[ 80 ];

    if( group->cluster_count > 1U )
        snprintf(
            line, sizeof( line ), "SSID: %.32s #%u", group->ssid, (unsigned)group->cluster + 1U );
    else
        snprintf( line, sizeof( line ), "SSID: %.32s", group->ssid );
    ui_draw_text( 12, 38, line, HOTSPOTTER_COLOR_TEXT, 1U );

    const characterization_history_entry_t *representative =
        &hotspot_rows[ group->representative_index ];
    snprintf( line,
              sizeof( line ),
              "%s  %u AP%s",
              auth_mode_label( representative->auth_mode ),
              (unsigned)group->bssid_count,
              1U == group->bssid_count ? "" : "s" );
    ui_draw_text( 12, 56, line, HOTSPOTTER_COLOR_BRAND_YELLOW, 1U );

    gps_snapshot_t gps = { 0 };
    const bool have_gps = gps_snapshot_get( &gps ) && gps.location_valid;

    const size_t max_offset = group->bssid_count > HOTSPOT_DETAIL_VISIBLE_ROWS
                                  ? group->bssid_count - HOTSPOT_DETAIL_VISIBLE_ROWS
                                  : 0U;
    if( hotspot_detail_scroll_offset > max_offset )
        hotspot_detail_scroll_offset = max_offset;

    const size_t visible =
        group->bssid_count - hotspot_detail_scroll_offset < HOTSPOT_DETAIL_VISIBLE_ROWS
            ? group->bssid_count - hotspot_detail_scroll_offset
            : HOTSPOT_DETAIL_VISIBLE_ROWS;
    for( size_t row = 0U; row < visible; ++row )
    {
        const characterization_history_entry_t *entry =
            hotspot_group_entry_at( group, hotspot_detail_scroll_offset + row );
        if( NULL == entry )
            continue;

        const int y = HOTSPOT_DETAIL_LIST_TOP + (int)( row * HOTSPOT_DETAIL_ROW_HEIGHT );
        draw_status_indicator( 8, y + 4, (characterization_status_t)entry->status );

        snprintf( line,
                  sizeof( line ),
                  "%02X:%02X:%02X:%02X:%02X:%02X",
                  entry->bssid[ 0 ],
                  entry->bssid[ 1 ],
                  entry->bssid[ 2 ],
                  entry->bssid[ 3 ],
                  entry->bssid[ 4 ],
                  entry->bssid[ 5 ] );
        ui_draw_text( 20, y + 3, line, HOTSPOTTER_COLOR_TEXT, 1U );

        double distance_m = 0.0;
        const char *direction = NULL;
        if( have_gps && hotspot_distance_and_direction( &gps, entry, &distance_m, &direction ) )
        {
            char distance[ 20 ];
            format_hotspot_distance( distance, sizeof( distance ), distance_m, direction );
            ui_draw_text( 180, y + 3, distance, HOTSPOTTER_COLOR_BRAND_YELLOW, 1U );
        }

        snprintf( line,
                  sizeof( line ),
                  "%s  %.37s",
                  CHARACTERIZATION_STATUS_GREEN == entry->status ? "GREEN" : "YELLOW",
                  '\0' != entry->public_ip[ 0 ] ? entry->public_ip : "-" );
        ui_draw_text( 20, y + 17, line, HOTSPOTTER_COLOR_MUTED, 1U );
    }

    draw_vertical_scrollbar( group->bssid_count,
                             HOTSPOT_DETAIL_VISIBLE_ROWS,
                             hotspot_detail_scroll_offset,
                             HOTSPOT_DETAIL_LIST_TOP,
                             HOTSPOT_DETAIL_LIST_BOTTOM );

    const ui_button_t back = { 18, 204, 116, 28, "BACK", true };
    ui_button_draw( &back );
}

static const char *update_state_text( update_state_t a_state )
{
    switch( a_state )
    {
        case UPDATE_STATE_WAITING_FOR_NETWORK:
            return "WAITING FOR NETWORK";
        case UPDATE_STATE_CHECKING:
            return "CHECKING";
        case UPDATE_STATE_CURRENT:
            return "UP TO DATE";
        case UPDATE_STATE_AVAILABLE:
            return "UPDATE AVAILABLE";
        case UPDATE_STATE_DOWNLOADING:
            return "DOWNLOADING";
        case UPDATE_STATE_VERIFYING:
            return "VERIFYING";
        case UPDATE_STATE_VALIDATED:
            return "UPDATE VALIDATED";
        case UPDATE_STATE_REBOOTING:
            return "REBOOTING";
        case UPDATE_STATE_FAILED:
            return "UPDATE FAILED";
        case UPDATE_STATE_IDLE:
        default:
            return "IDLE";
    }
}

static bool update_active( update_state_t a_state )
{
    return UPDATE_STATE_WAITING_FOR_NETWORK == a_state || UPDATE_STATE_CHECKING == a_state ||
           UPDATE_STATE_DOWNLOADING == a_state || UPDATE_STATE_VERIFYING == a_state ||
           UPDATE_STATE_VALIDATED == a_state || UPDATE_STATE_REBOOTING == a_state;
}

static const char *
update_build_source( const update_build_info_t *a_build, char *a_buffer, size_t a_capacity )
{
    if( NULL == a_build || NULL == a_buffer || 0U == a_capacity )
        return "";

    if( UPDATE_BUILD_MAIN == a_build->kind )
        snprintf( a_buffer, a_capacity, "MAIN" );
    else if( UPDATE_BUILD_PULL_REQUEST == a_build->kind )
        snprintf( a_buffer, a_capacity, "PR #%ld", (long)a_build->pull_request );
    else if( a_build->draft )
        snprintf( a_buffer, a_capacity, "DRAFT" );
    else if( a_build->prerelease )
        snprintf( a_buffer, a_capacity, "PRERELEASE" );
    else
        snprintf( a_buffer, a_capacity, "RELEASE" );
    return a_buffer;
}

static void draw_updates( void )
{
    draw_header( "HOTSPOTTER" );
    ui_tabs_draw( tab_labels, UI_TAB_COUNT, active_tab );

    update_status_t update;
    update_service_status( &update );
    const bool active = update_active( update.state );

    char line[ 72 ];
    snprintf( line, sizeof( line ), "CURRENT: %.30s", update.current_version );
    ui_draw_text( 18, 76, line, HOTSPOTTER_COLOR_TEXT, 1U );

    ui_draw_text( 18,
                  98,
                  update_state_text( update.state ),
                  UPDATE_STATE_AVAILABLE == update.state ? HOTSPOTTER_COLOR_BRAND_YELLOW
                                                         : HOTSPOTTER_COLOR_BRAND_GREEN,
                  1U );

    if( UPDATE_STATE_AVAILABLE == update.state )
    {
        snprintf( line, sizeof( line ), "AVAILABLE: %.28s", update.available_version );
        ui_draw_text( 18, 120, line, HOTSPOTTER_COLOR_TEXT, 1U );
    }
    else if( UPDATE_STATE_WAITING_FOR_NETWORK == update.state )
        ui_draw_text( 18, 120, "Selecting best network", HOTSPOTTER_COLOR_MUTED, 1U );
    else if( UPDATE_STATE_DOWNLOADING == update.state && 0U < update.expected_bytes )
    {
        const unsigned percent =
            (unsigned)( (uint64_t)update.bytes_downloaded * 100U / update.expected_bytes );
        snprintf( line,
                  sizeof( line ),
                  "%u%%  %lu / %lu KB",
                  percent,
                  (unsigned long)( update.bytes_downloaded / 1024U ),
                  (unsigned long)( update.expected_bytes / 1024U ) );
        ui_draw_text( 18, 120, line, HOTSPOTTER_COLOR_TEXT, 1U );
    }
    else if( UPDATE_STATE_VALIDATED == update.state )
        ui_draw_text(
            18, 120, "Flash verified - rebooting shortly", HOTSPOTTER_COLOR_STATUS_GREEN, 1U );
    else if( UPDATE_STATE_REBOOTING == update.state )
        ui_draw_text( 18, 120, "Starting validated update", HOTSPOTTER_COLOR_MUTED, 1U );
    else if( UPDATE_STATE_FAILED == update.state )
    {
        snprintf( line, sizeof( line ), "%s", esp_err_to_name( update.error ) );
        ui_draw_text( 18, 120, line, HOTSPOTTER_COLOR_STATUS_RED, 1U );
    }

    if( UPDATE_STATE_AVAILABLE == update.state && !active )
    {
        const ui_button_t check = { 10, 168, 92, 36, "CHECK", true };
        const ui_button_t builds = { 112, 168, 92, 36, "BUILDS", update.catalog_ready };
        const ui_button_t install = { 214, 168, 96, 36, "INSTALL", true };
        ui_button_draw( &check );
        ui_button_draw( &builds );
        ui_button_draw( &install );
    }
    else
    {
        const ui_button_t check = { 18, 168, 136, 36, "CHECK", !active };
        const ui_button_t builds = { 166, 168, 136, 36, "BUILDS", !active };
        ui_button_draw( &check );
        ui_button_draw( &builds );
    }
}

static void draw_update_builds( void )
{
    display_clear( HOTSPOTTER_COLOR_BACKGROUND );
    draw_header( "OTA BUILDS" );

    update_status_t update;
    update_service_status( &update );
    char line[ 72 ];
    snprintf( line, sizeof( line ), "CURRENT: %.30s", update.current_version );
    ui_draw_text( 12, 38, line, HOTSPOTTER_COLOR_MUTED, 1U );

    const size_t count = update_service_build_count();
    const size_t max_offset = count > UPDATE_VISIBLE_ROWS ? count - UPDATE_VISIBLE_ROWS : 0U;
    if( update_build_scroll_offset > max_offset )
        update_build_scroll_offset = max_offset;

    const size_t visible = count - update_build_scroll_offset < UPDATE_VISIBLE_ROWS
                               ? count - update_build_scroll_offset
                               : UPDATE_VISIBLE_ROWS;
    for( size_t row = 0U; row < visible; ++row )
    {
        const size_t index = update_build_scroll_offset + row;
        update_build_info_t build;
        if( !update_service_build_at( index, &build ) )
            continue;

        const int y = 54 + (int)( row * UPDATE_ROW_HEIGHT );
        char source[ 18 ];
        update_build_source( &build, source, sizeof( source ) );
        ui_draw_text( 14, y + 8, source, HOTSPOTTER_COLOR_BRAND_YELLOW, 1U );
        snprintf( line, sizeof( line ), "%.24s", build.version );
        ui_draw_text( 92, y + 8, line, HOTSPOTTER_COLOR_TEXT, 1U );
    }

    if( 0U == count )
        ui_draw_text( 68, 110, "NO COMPATIBLE BUILDS", HOTSPOTTER_COLOR_MUTED, 1U );

    const ui_button_t back = { 12, 204, 82, 28, "BACK", true };
    ui_button_draw( &back );

    draw_vertical_scrollbar( count, UPDATE_VISIBLE_ROWS, update_build_scroll_offset, 54, 198 );
}

static void draw_update_build_detail( void )
{
    display_clear( HOTSPOTTER_COLOR_BACKGROUND );
    draw_header( "OTA BUILD" );

    update_build_info_t build;
    if( !update_service_build_at( update_selected_build, &build ) )
    {
        update_build_detail_open = false;
        update_builds_open = true;
        return;
    }

    char line[ 96 ];
    char source[ 18 ];
    update_build_source( &build, source, sizeof( source ) );
    snprintf( line, sizeof( line ), "SOURCE: %s", source );
    ui_draw_text( 12, 52, line, HOTSPOTTER_COLOR_BRAND_YELLOW, 1U );

    snprintf( line, sizeof( line ), "VERSION: %.30s", build.version );
    ui_draw_text( 12, 76, line, HOTSPOTTER_COLOR_TEXT, 1U );

    snprintf( line, sizeof( line ), "LABEL: %.42s", build.label );
    ui_draw_text( 12, 100, line, HOTSPOTTER_COLOR_TEXT, 1U );

    snprintf( line, sizeof( line ), "COMMIT: %.12s", build.commit );
    ui_draw_text( 12, 124, line, HOTSPOTTER_COLOR_MUTED, 1U );

    const ui_button_t back = { 18, 184, 116, 40, "BACK", true };
    const ui_button_t install = { 166, 184, 136, 40, "INSTALL", true };
    ui_button_draw( &back );
    ui_button_draw( &install );
}

static void draw_setting_row( int a_y, const char *a_label, const char *a_value )
{
    ui_draw_text( 14, a_y + 8, a_label, HOTSPOTTER_COLOR_TEXT, 1U );
    ui_draw_text( 132, a_y + 8, a_value, HOTSPOTTER_COLOR_BRAND_YELLOW, 1U );
    const ui_button_t minus = { 226, a_y, 36, 26, "-", true };
    const ui_button_t plus = { 272, a_y, 36, 26, "+", true };
    ui_button_draw( &minus );
    ui_button_draw( &plus );
}

static bool touch_recalibration_allowed( void )
{
    if( !touch_available() || characterization_service_busy() )
        return false;

    connectivity_status_t connectivity = { 0 };
    connectivity_service_status( &connectivity );
    return CONNECTIVITY_IDLE == connectivity.state ||
           CONNECTIVITY_UNAVAILABLE == connectivity.state ||
           CONNECTIVITY_FAILED == connectivity.state;
}

static void draw_settings( void )
{
    draw_header( "SETTINGS" );

    display_idle_policy_t display_policy;
    display_idle_get_policy( &display_policy );

    char value[ 20 ];
    snprintf( value, sizeof( value ), "%u%%", display_policy.brightness_percent );
    draw_setting_row( 40, "BRIGHTNESS", value );

    if( 0U == display_policy.dim_timeout_seconds )
        snprintf( value, sizeof( value ), "OFF" );
    else
        snprintf( value, sizeof( value ), "%us", display_policy.dim_timeout_seconds );
    draw_setting_row( 70, "DIM AFTER", value );

    if( 0U == display_policy.off_timeout_seconds )
        snprintf( value, sizeof( value ), "OFF" );
    else
        snprintf( value, sizeof( value ), "%us", display_policy.off_timeout_seconds );
    draw_setting_row( 100, "SCREEN OFF", value );

    snprintf( value, sizeof( value ), "%us", wifi_settings.retention_seconds );
    draw_setting_row( 130, "LIST AGE", value );

    snprintf( value, sizeof( value ), "%um", wifi_settings.retention_distance_m );
    draw_setting_row( 160, "LIST DIST", value );

    const ui_button_t back = { 14, 202, 82, 30, "BACK", true };
    const ui_button_t calibrate = {
        106, 202, 202, 30, "CALIBRATE TOUCH", touch_recalibration_allowed() };
    ui_button_draw( &back );
    ui_button_draw( &calibrate );
}

static bool setting_button_hit( int a_y, bool a_plus, uint16_t a_x, uint16_t a_touch_y )
{
    const ui_button_t button = { a_plus ? 272 : 226, a_y, 36, 26, a_plus ? "+" : "-", true };
    return ui_button_hit( &button, a_x, a_touch_y );
}

static void adjust_display_setting( size_t a_row, int a_direction )
{
    static const uint16_t dim_options[] = { 0U, 15U, 30U, 60U, 120U, 300U };
    static const uint16_t off_options[] = { 0U, 30U, 60U, 120U, 300U, 600U };

    display_idle_policy_t policy;
    display_idle_get_policy( &policy );

    if( 0U == a_row )
    {
        int brightness = (int)policy.brightness_percent + a_direction * 10;
        if( brightness < 10 )
            brightness = 10;
        if( brightness > 100 )
            brightness = 100;
        policy.brightness_percent = (uint8_t)brightness;
    }
    else if( 1U == a_row )
    {
        uint16_t candidate = policy.dim_timeout_seconds;
        for( size_t attempt = 0U; attempt < sizeof( dim_options ) / sizeof( dim_options[ 0 ] );
             ++attempt )
        {
            candidate = step_setting( candidate,
                                      dim_options,
                                      sizeof( dim_options ) / sizeof( dim_options[ 0 ] ),
                                      a_direction );
            if( 0U == candidate || 0U == policy.off_timeout_seconds ||
                candidate < policy.off_timeout_seconds )
                break;
        }
        if( 0U == candidate || 0U == policy.off_timeout_seconds ||
            candidate < policy.off_timeout_seconds )
            policy.dim_timeout_seconds = candidate;
    }
    else if( 2U == a_row )
    {
        uint16_t candidate = policy.off_timeout_seconds;
        for( size_t attempt = 0U; attempt < sizeof( off_options ) / sizeof( off_options[ 0 ] );
             ++attempt )
        {
            candidate = step_setting( candidate,
                                      off_options,
                                      sizeof( off_options ) / sizeof( off_options[ 0 ] ),
                                      a_direction );
            if( 0U == candidate || 0U == policy.dim_timeout_seconds ||
                policy.dim_timeout_seconds < candidate )
                break;
        }
        if( 0U == candidate || 0U == policy.dim_timeout_seconds ||
            policy.dim_timeout_seconds < candidate )
            policy.off_timeout_seconds = candidate;
    }

    (void)display_idle_set_policy( &policy );
}

static void adjust_wifi_setting( size_t a_row, int a_direction )
{
    static const uint16_t age_options[] = { 30U, 60U, 90U, 120U, 300U, 600U };
    static const uint16_t distance_options[] = { 50U, 100U, 150U, 250U, 500U, 1000U };

    if( 3U == a_row )
        wifi_settings.retention_seconds =
            step_setting( wifi_settings.retention_seconds,
                          age_options,
                          sizeof( age_options ) / sizeof( age_options[ 0 ] ),
                          a_direction );
    else if( 4U == a_row )
        wifi_settings.retention_distance_m =
            step_setting( wifi_settings.retention_distance_m,
                          distance_options,
                          sizeof( distance_options ) / sizeof( distance_options[ 0 ] ),
                          a_direction );
    else
        return;

    save_wifi_settings();
    refresh_wifi_count();
    close_stale_wifi_views();
}

static void handle_settings_tap( uint16_t a_x, uint16_t a_y )
{
    const ui_button_t back = { 14, 202, 82, 30, "BACK", true };
    const ui_button_t calibrate = {
        106, 202, 202, 30, "CALIBRATE TOUCH", touch_recalibration_allowed() };
    if( ui_button_hit( &back, a_x, a_y ) )
    {
        settings_open = false;
        return;
    }
    if( ui_button_hit( &calibrate, a_x, a_y ) )
    {
        (void)touch_recalibrate();
        gesture_discard_pending();
        return;
    }

    static const int row_y[] = { 40, 70, 100, 130, 160 };
    for( size_t row = 0U; row < sizeof( row_y ) / sizeof( row_y[ 0 ] ); ++row )
    {
        if( setting_button_hit( row_y[ row ], false, a_x, a_y ) )
        {
            if( row < 3U )
                adjust_display_setting( row, -1 );
            else
                adjust_wifi_setting( row, -1 );
            return;
        }
        if( setting_button_hit( row_y[ row ], true, a_x, a_y ) )
        {
            if( row < 3U )
                adjust_display_setting( row, 1 );
            else
                adjust_wifi_setting( row, 1 );
            return;
        }
    }
}

static void draw_system( void )
{
    draw_header( "HOTSPOTTER" );
    ui_tabs_draw( tab_labels, UI_TAB_COUNT, active_tab );

    battery_status_t battery;
    char line[ 64 ];
    if( battery_get_status( &battery ) )
    {
        snprintf(
            line, sizeof( line ), "BATTERY  %u%%  %u mV", battery.percentage, battery.voltage_mv );
        ui_draw_text( 18, 82, line, HOTSPOTTER_COLOR_TEXT, 1U );
    }

    gps_snapshot_t gps;
    if( gps_snapshot_get( &gps ) && gps.location_valid )
    {
        snprintf( line, sizeof( line ), "GPS  %.5f, %.5f", gps.latitude_deg, gps.longitude_deg );
        ui_draw_text( 18, 106, line, HOTSPOTTER_COLOR_TEXT, 1U );
    }
    else
        ui_draw_text( 18, 106, "GPS  no current fix", HOTSPOTTER_COLOR_MUTED, 1U );

    ui_draw_text( 18,
                  130,
                  storage_is_available() ? "SD  mounted" : "SD  unavailable",
                  storage_is_available() ? HOTSPOTTER_COLOR_STATUS_GREEN
                                         : HOTSPOTTER_COLOR_STATUS_YELLOW,
                  1U );

    const ui_button_t settings = { 18, 168, 284, 36, "SETTINGS", true };
    ui_button_draw( &settings );
}

static void render( void )
{
    display_clear( HOTSPOTTER_COLOR_BACKGROUND );
    if( bssid_detail_open )
        draw_bssid_detail();
    else if( hotspot_detail_open )
        draw_hotspot_detail();
    else if( update_build_detail_open )
        draw_update_build_detail();
    else if( update_builds_open )
        draw_update_builds();
    else if( settings_open )
        draw_settings();
    else if( credential_editor_open )
        draw_credential_editor();
    else if( credential_view_open )
        draw_credential_view();
    else if( detail_open )
        draw_wifi_detail();
    else if( UI_TAB_WIFI == active_tab )
        draw_wifi_list();
    else if( UI_TAB_HOTSPOTS == active_tab )
        draw_hotspots();
    else if( UI_TAB_UPDATES == active_tab )
        draw_updates();
    else
        draw_system();

    (void)display_present();
}

static void handle_credential_tap( uint16_t a_x, uint16_t a_y )
{
    const ui_button_t cancel = { 10, 190, 86, 36, "CANCEL", true };
    const ui_button_t erase = { 105, 190, 100, 36, "BACKSPACE", 0U < credential_password_length };
    const ui_button_t save = { 214, 190, 96, 36, "SAVE", credential_save_enabled() };

    if( ui_button_hit( &cancel, a_x, a_y ) )
        close_credential_editor();
    else if( ui_button_hit( &erase, a_x, a_y ) )
        credential_backspace();
    else if( ui_button_hit( &save, a_x, a_y ) )
        save_credentials();
}

static void handle_tap( uint16_t a_x, uint16_t a_y )
{
    if( bssid_detail_open )
    {
        const characterization_ap_view_t *ap =
            characterization_service_known_access_point_find( bssid_detail_bssid );
        const ui_button_t back = { 10, 204, 96, 28, "BACK", true };
        const ui_button_t recheck = {
            204,
            204,
            106,
            28,
            NULL != ap && ap->characterization_pending ? "CHECKING" : "RECHECK",
            !bssid_detail_historical && NULL != ap && !ap->characterization_pending &&
                ap->eligible && ap->currently_observed,
        };
        if( ui_button_hit( &back, a_x, a_y ) )
        {
            bssid_detail_open = false;
            bssid_detail_scroll_offset = 0U;
        }
        else if( !bssid_detail_historical && NULL != ap && ui_button_hit( &recheck, a_x, a_y ) )
            (void)characterization_service_request( ap->bssid );
        else
        {
            const size_t count = bssid_detail_line_count( ap );
            const size_t max_offset = bssid_detail_max_offset( ap );
            const int scroll = vertical_scrollbar_hit( count,
                                                       BSSID_DETAIL_VISIBLE_LINES,
                                                       BSSID_DETAIL_LIST_TOP,
                                                       BSSID_DETAIL_LIST_BOTTOM,
                                                       a_x,
                                                       a_y );
            if( scroll < 0 && bssid_detail_scroll_offset > 0U )
                --bssid_detail_scroll_offset;
            else if( scroll > 0 && bssid_detail_scroll_offset < max_offset )
                ++bssid_detail_scroll_offset;
        }
        return;
    }

    if( hotspot_detail_open )
    {
        const hotspot_group_t *group = hotspot_selected_index < hotspot_group_count
                                           ? &hotspot_groups[ hotspot_selected_index ]
                                           : NULL;
        const ui_button_t back = { 18, 204, 116, 28, "BACK", true };
        if( ui_button_hit( &back, a_x, a_y ) )
        {
            hotspot_detail_open = false;
            hotspot_detail_scroll_offset = 0U;
            hotspot_selection_valid = false;
        }
        else if( NULL != group )
        {
            const int scroll = vertical_scrollbar_hit( group->bssid_count,
                                                       HOTSPOT_DETAIL_VISIBLE_ROWS,
                                                       HOTSPOT_DETAIL_LIST_TOP,
                                                       HOTSPOT_DETAIL_LIST_BOTTOM,
                                                       a_x,
                                                       a_y );
            const size_t max_offset = group->bssid_count > HOTSPOT_DETAIL_VISIBLE_ROWS
                                          ? group->bssid_count - HOTSPOT_DETAIL_VISIBLE_ROWS
                                          : 0U;
            if( scroll < 0 && hotspot_detail_scroll_offset > 0U )
                --hotspot_detail_scroll_offset;
            else if( scroll > 0 && hotspot_detail_scroll_offset < max_offset )
                ++hotspot_detail_scroll_offset;
            else if( vertical_scrollbar_contains(
                         group->bssid_count, HOTSPOT_DETAIL_VISIBLE_ROWS, a_x ) )
                return;
            else if( 0 == scroll && a_y >= HOTSPOT_DETAIL_LIST_TOP &&
                     a_y < HOTSPOT_DETAIL_LIST_BOTTOM )
            {
                const size_t row = ( a_y - HOTSPOT_DETAIL_LIST_TOP ) / HOTSPOT_DETAIL_ROW_HEIGHT;
                const characterization_history_entry_t *entry =
                    hotspot_group_entry_at( group, hotspot_detail_scroll_offset + row );
                if( NULL != entry )
                {
                    memcpy( bssid_detail_bssid, entry->bssid, sizeof( bssid_detail_bssid ) );
                    snprintf( bssid_detail_ssid, sizeof( bssid_detail_ssid ), "%s", entry->ssid );
                    bssid_detail_auth_mode = entry->auth_mode;
                    bssid_detail_historical = true;
                    bssid_detail_scroll_offset = 0U;
                    bssid_detail_open = true;
                }
            }
        }
        return;
    }

    if( update_build_detail_open )
    {
        const ui_button_t back = { 18, 184, 116, 40, "BACK", true };
        const ui_button_t install = { 166, 184, 136, 40, "INSTALL", true };
        if( ui_button_hit( &back, a_x, a_y ) )
        {
            update_build_detail_open = false;
            update_builds_open = true;
        }
        else if( ui_button_hit( &install, a_x, a_y ) )
        {
            if( ESP_OK == update_service_install_build( update_selected_build ) )
            {
                update_build_detail_open = false;
                update_builds_open = false;
            }
        }
        return;
    }

    if( update_builds_open )
    {
        const ui_button_t back = { 12, 204, 82, 28, "BACK", true };
        if( ui_button_hit( &back, a_x, a_y ) )
        {
            update_builds_open = false;
            return;
        }

        const size_t count = update_service_build_count();
        const int scroll = vertical_scrollbar_hit( count, UPDATE_VISIBLE_ROWS, 54, 198, a_x, a_y );
        if( 0 != scroll )
        {
            const size_t max_offset =
                count > UPDATE_VISIBLE_ROWS ? count - UPDATE_VISIBLE_ROWS : 0U;
            if( scroll < 0 && update_build_scroll_offset > 0U )
                --update_build_scroll_offset;
            else if( scroll > 0 && update_build_scroll_offset < max_offset )
                ++update_build_scroll_offset;
            return;
        }
        if( vertical_scrollbar_contains( count, UPDATE_VISIBLE_ROWS, a_x ) )
            return;

        if( a_y >= 54 && a_y < 54 + UPDATE_VISIBLE_ROWS * UPDATE_ROW_HEIGHT )
        {
            const size_t row = ( a_y - 54 ) / UPDATE_ROW_HEIGHT;
            const size_t index = update_build_scroll_offset + row;
            if( index < update_service_build_count() )
            {
                update_selected_build = index;
                update_builds_open = false;
                update_build_detail_open = true;
            }
        }
        return;
    }

    if( settings_open )
    {
        handle_settings_tap( a_x, a_y );
        return;
    }

    if( credential_view_open )
    {
        const ui_button_t close = { 42, 194, 104, 34, "CLOSE", true };
        const ui_button_t edit = { 174, 194, 104, 34, "EDIT", true };
        if( ui_button_hit( &close, a_x, a_y ) )
            close_credential_view();
        else if( ui_button_hit( &edit, a_x, a_y ) )
        {
            const characterization_ap_view_t *ap = selected_access_point();
            close_credential_view();
            begin_credential_editor( ap );
        }
        return;
    }

    if( credential_editor_open )
    {
        handle_credential_tap( a_x, a_y );
        return;
    }

    if( detail_open )
    {
        const characterization_ap_view_t *ap = selected_access_point();
        const size_t bssid_count = wifi_detail_bssid_count( ap );
        const int scroll = vertical_scrollbar_hit( bssid_count,
                                                   WIFI_DETAIL_VISIBLE_ROWS,
                                                   WIFI_DETAIL_LIST_TOP,
                                                   WIFI_DETAIL_LIST_BOTTOM,
                                                   a_x,
                                                   a_y );
        if( 0 != scroll )
        {
            const size_t max_offset = bssid_count > WIFI_DETAIL_VISIBLE_ROWS
                                          ? bssid_count - WIFI_DETAIL_VISIBLE_ROWS
                                          : 0U;
            if( scroll < 0 && wifi_detail_scroll_offset > 0U )
                --wifi_detail_scroll_offset;
            else if( scroll > 0 && wifi_detail_scroll_offset < max_offset )
                ++wifi_detail_scroll_offset;
            return;
        }
        if( vertical_scrollbar_contains( bssid_count, WIFI_DETAIL_VISIBLE_ROWS, a_x ) )
            return;

        const ui_button_t back = { 10, 204, 76, 28, "BACK", true };
        const bool has_credentials = NULL != ap && '\0' != ap->profile_id[ 0 ];
        const bool can_add_credentials =
            NULL != ap && !ap->eligible && WIFI_AUTH_OPEN != ap->auth_mode && '\0' != ap->ssid[ 0 ];
        const ui_button_t credentials = {
            94,
            204,
            102,
            28,
            has_credentials ? "CREDENTIALS" : "ADD CREDS",
            has_credentials || can_add_credentials,
        };
        if( ui_button_hit( &back, a_x, a_y ) )
        {
            detail_open = false;
            wifi_detail_scroll_offset = 0U;
        }
        else if( NULL != ap && ui_button_hit( &credentials, a_x, a_y ) )
        {
            if( has_credentials )
                credential_view_open = true;
            else
                begin_credential_editor( ap );
        }
        else if( NULL != ap && a_y >= WIFI_DETAIL_LIST_TOP && a_y < WIFI_DETAIL_LIST_BOTTOM )
        {
            const size_t row = ( a_y - WIFI_DETAIL_LIST_TOP ) / WIFI_DETAIL_ROW_HEIGHT;
            const characterization_ap_view_t *member =
                wifi_detail_bssid_at( ap, wifi_detail_scroll_offset + row );
            if( NULL != member )
            {
                memcpy( bssid_detail_bssid, member->bssid, sizeof( bssid_detail_bssid ) );
                bssid_detail_historical = false;
                bssid_detail_scroll_offset = 0U;
                bssid_detail_open = true;
            }
        }
        return;
    }

    size_t tab = ui_tabs_hit( UI_TAB_COUNT, a_x, a_y );
    if( tab < UI_TAB_COUNT )
    {
        const ui_tab_t previous = active_tab;
        active_tab = (ui_tab_t)tab;
        if( UI_TAB_UPDATES == previous && UI_TAB_UPDATES != active_tab )
        {
            (void)update_service_cancel();
            update_builds_open = false;
            update_build_detail_open = false;
            update_open_builds_after_check = false;
        }
        connectivity_service_set_visible( CONNECTIVITY_CLIENT_CHARACTERIZATION,
                                          UI_TAB_WIFI == active_tab );
        connectivity_service_set_visible( CONNECTIVITY_CLIENT_UPDATE,
                                          UI_TAB_UPDATES == active_tab );
        if( UI_TAB_HOTSPOTS == active_tab )
            refresh_hotspots( true );
        return;
    }

    if( UI_TAB_WIFI == active_tab && a_y >= LIST_TOP && a_y < LIST_BOTTOM )
    {
        const int scroll =
            vertical_scrollbar_hit( wifi_count, VISIBLE_ROWS, LIST_TOP, LIST_BOTTOM, a_x, a_y );
        if( 0 != scroll )
        {
            scroll_wifi_list( scroll );
            return;
        }
        if( vertical_scrollbar_contains( wifi_count, VISIBLE_ROWS, a_x ) )
            return;

        size_t row = ( a_y - LIST_TOP ) / ROW_HEIGHT;
        if( row < VISIBLE_ROWS && wifi_scroll_offset + row < wifi_count )
        {
            const wifi_list_row_t *list_row = &wifi_rows[ wifi_scroll_offset + row ];
            const characterization_ap_view_t *ap =
                characterization_service_known_access_point_find( list_row->representative_bssid );
            if( NULL == ap )
                return;

            select_network( ap );
            wifi_detail_scroll_offset = 0U;
            detail_open = true;
        }
    }
    else if( UI_TAB_HOTSPOTS == active_tab && a_y >= LIST_TOP && a_y < LIST_BOTTOM )
    {
        const int scroll = vertical_scrollbar_hit(
            hotspot_group_count, HOTSPOT_VISIBLE_ROWS, LIST_TOP, LIST_BOTTOM, a_x, a_y );
        if( 0 != scroll )
        {
            scroll_hotspots( scroll );
            return;
        }
        if( vertical_scrollbar_contains( hotspot_group_count, HOTSPOT_VISIBLE_ROWS, a_x ) )
            return;

        const size_t row = ( a_y - LIST_TOP ) / HOTSPOT_ROW_HEIGHT;
        const size_t index = hotspot_scroll_offset + row;
        if( row < HOTSPOT_VISIBLE_ROWS && index < hotspot_group_count )
        {
            const hotspot_group_t *group = &hotspot_groups[ index ];
            hotspot_selected_index = index;
            snprintf( hotspot_selected_ssid, sizeof( hotspot_selected_ssid ), "%s", group->ssid );
            hotspot_selected_auth_mode = group->auth_mode;
            memcpy( hotspot_selected_bssid,
                    hotspot_rows[ group->representative_index ].bssid,
                    sizeof( hotspot_selected_bssid ) );
            hotspot_selection_valid = true;
            hotspot_detail_scroll_offset = 0U;
            hotspot_detail_open = true;
        }
    }
    else if( UI_TAB_UPDATES == active_tab )
    {
        update_status_t update;
        update_service_status( &update );
        if( update_active( update.state ) )
            return;

        if( UPDATE_STATE_AVAILABLE == update.state )
        {
            const ui_button_t check = { 10, 168, 92, 36, "CHECK", true };
            const ui_button_t builds = { 112, 168, 92, 36, "BUILDS", update.catalog_ready };
            const ui_button_t install = { 214, 168, 96, 36, "INSTALL", true };
            if( ui_button_hit( &check, a_x, a_y ) )
                (void)update_service_check();
            else if( ui_button_hit( &builds, a_x, a_y ) )
            {
                if( update.catalog_ready )
                    update_builds_open = true;
                else if( ESP_OK == update_service_check() )
                    update_open_builds_after_check = true;
            }
            else if( ui_button_hit( &install, a_x, a_y ) )
                (void)update_service_install_available();
        }
        else
        {
            const ui_button_t check = { 18, 168, 136, 36, "CHECK", true };
            const ui_button_t builds = { 166, 168, 136, 36, "BUILDS", true };
            if( ui_button_hit( &check, a_x, a_y ) )
                (void)update_service_check();
            else if( ui_button_hit( &builds, a_x, a_y ) )
            {
                if( update.catalog_ready )
                    update_builds_open = true;
                else if( ESP_OK == update_service_check() )
                    update_open_builds_after_check = true;
            }
        }
    }
    else if( UI_TAB_SYSTEM == active_tab )
    {
        const ui_button_t settings = { 18, 168, 284, 36, "SETTINGS", true };
        if( ui_button_hit( &settings, a_x, a_y ) )
            settings_open = true;
    }
}

static void handle_input_event( const input_event_t *a_event )
{
    if( NULL == a_event )
        return;

    if( bssid_detail_open )
    {
        const characterization_ap_view_t *ap =
            characterization_service_known_access_point_find( bssid_detail_bssid );
        const size_t max_offset = bssid_detail_max_offset( ap );
        if( INPUT_BACK == a_event->type )
        {
            bssid_detail_open = false;
            bssid_detail_scroll_offset = 0U;
        }
        else if( INPUT_UP == a_event->type && bssid_detail_scroll_offset > 0U )
            --bssid_detail_scroll_offset;
        else if( INPUT_DOWN == a_event->type && bssid_detail_scroll_offset < max_offset )
            ++bssid_detail_scroll_offset;
        return;
    }

    if( hotspot_detail_open )
    {
        const hotspot_group_t *group = hotspot_selected_index < hotspot_group_count
                                           ? &hotspot_groups[ hotspot_selected_index ]
                                           : NULL;
        const size_t max_offset = NULL != group && group->bssid_count > HOTSPOT_DETAIL_VISIBLE_ROWS
                                      ? group->bssid_count - HOTSPOT_DETAIL_VISIBLE_ROWS
                                      : 0U;
        if( INPUT_BACK == a_event->type )
        {
            hotspot_detail_open = false;
            hotspot_detail_scroll_offset = 0U;
            hotspot_selection_valid = false;
        }
        else if( INPUT_UP == a_event->type && hotspot_detail_scroll_offset > 0U )
            --hotspot_detail_scroll_offset;
        else if( INPUT_DOWN == a_event->type && hotspot_detail_scroll_offset < max_offset )
            ++hotspot_detail_scroll_offset;
        return;
    }

    if( update_build_detail_open )
    {
        if( INPUT_BACK == a_event->type )
        {
            update_build_detail_open = false;
            update_builds_open = true;
        }
        return;
    }

    if( update_builds_open )
    {
        const size_t count = update_service_build_count();
        const size_t max_offset = count > UPDATE_VISIBLE_ROWS ? count - UPDATE_VISIBLE_ROWS : 0U;
        if( INPUT_BACK == a_event->type )
            update_builds_open = false;
        else if( INPUT_UP == a_event->type && update_build_scroll_offset > 0U )
            --update_build_scroll_offset;
        else if( INPUT_DOWN == a_event->type && update_build_scroll_offset < max_offset )
            ++update_build_scroll_offset;
        return;
    }

    if( settings_open )
    {
        if( INPUT_BACK == a_event->type )
            settings_open = false;
        return;
    }

    if( !credential_editor_open )
    {
        if( credential_view_open )
        {
            if( INPUT_BACK == a_event->type )
                close_credential_view();
        }
        else if( detail_open )
        {
            const characterization_ap_view_t *ap = selected_access_point();
            const size_t count = wifi_detail_bssid_count( ap );
            const size_t max_offset =
                count > WIFI_DETAIL_VISIBLE_ROWS ? count - WIFI_DETAIL_VISIBLE_ROWS : 0U;
            if( INPUT_BACK == a_event->type )
            {
                detail_open = false;
                wifi_detail_scroll_offset = 0U;
            }
            else if( INPUT_UP == a_event->type && wifi_detail_scroll_offset > 0U )
                --wifi_detail_scroll_offset;
            else if( INPUT_DOWN == a_event->type && wifi_detail_scroll_offset < max_offset )
                ++wifi_detail_scroll_offset;
        }
        else if( !credential_view_open && UI_TAB_WIFI == active_tab )
        {
            if( INPUT_UP == a_event->type )
                scroll_wifi_list( -1 );
            else if( INPUT_DOWN == a_event->type )
                scroll_wifi_list( 1 );
        }
        else if( UI_TAB_HOTSPOTS == active_tab )
        {
            if( INPUT_UP == a_event->type )
                scroll_hotspots( -1 );
            else if( INPUT_DOWN == a_event->type )
                scroll_hotspots( 1 );
        }
        return;
    }

    if( INPUT_BACK == a_event->type )
    {
        close_credential_editor();
        return;
    }

    if( INPUT_CHARACTER != a_event->type )
        return;

    const int32_t value = a_event->value;
    if( 8 == value || 127 == value )
    {
        credential_backspace();
        return;
    }
    if( 10 == value || 13 == value )
    {
        save_credentials();
        return;
    }
    if( 27 == value )
    {
        close_credential_editor();
        return;
    }
    if( value < 32 || value > 126 ||
        credential_password_length >= HOTSPOTTER_PROFILE_PASSWORD_MAX_LENGTH )
        return;

    credential_password[ credential_password_length++ ] = (char)value;
    credential_password[ credential_password_length ] = '\0';
}

esp_err_t hotspotter_ui_init( void )
{
    active_tab = UI_TAB_WIFI;
    connectivity_service_set_visible( CONNECTIVITY_CLIENT_CHARACTERIZATION, true );
    connectivity_service_set_visible( CONNECTIVITY_CLIENT_UPDATE, false );
    detail_open = false;
    hotspot_detail_open = false;
    hotspot_detail_scroll_offset = 0U;
    hotspot_rows = NULL;
    hotspot_row_capacity = 0U;
    hotspot_groups = NULL;
    hotspot_group_capacity = 0U;
    hotspot_row_cluster = NULL;
    hotspot_row_group = NULL;
    hotspot_order = NULL;
    hotspot_index_capacity = 0U;
    grouping_members = NULL;
    grouping_clusters = NULL;
    grouping_capacity = 0U;
    hotspot_group_count = 0U;
    hotspot_selected_index = 0U;
    memset( hotspot_selected_ssid, 0, sizeof( hotspot_selected_ssid ) );
    memset( hotspot_selected_bssid, 0, sizeof( hotspot_selected_bssid ) );
    hotspot_selected_auth_mode = WIFI_AUTH_OPEN;
    hotspot_selection_valid = false;
    hotspot_scroll_offset = 0U;
    hotspot_count = 0U;
    hotspot_last_refresh_us = 0LL;
    update_builds_open = false;
    update_build_detail_open = false;
    update_selected_build = 0U;
    update_build_scroll_offset = 0U;
    update_open_builds_after_check = false;
    settings_open = false;
    credential_editor_open = false;
    credential_edit_existing = false;
    credential_view_open = false;
    memset( selected_bssid, 0, sizeof( selected_bssid ) );
    selected_bssid_valid = false;
    memset( selected_ssid, 0, sizeof( selected_ssid ) );
    selected_auth_mode = WIFI_AUTH_OPEN;
    selected_cluster = 0U;
    selected_cluster_count = 0U;
    wifi_rows = NULL;
    wifi_row_capacity = 0U;
    wifi_count = 0U;
    wifi_group_aps = NULL;
    wifi_assignments = NULL;
    wifi_assignment_capacity = 0U;
    wifi_assignment_count = 0U;
    wifi_scroll_offset = 0U;
    wifi_detail_scroll_offset = 0U;
    bssid_detail_open = false;
    bssid_detail_scroll_offset = 0U;
    input_set_trackball_enabled( true );
    input_primary_select_suspend();
    load_wifi_settings();
    refresh_wifi_count();
    refresh_hotspots( true );
    render();
    return ESP_OK;
}

void hotspotter_ui_poll( void )
{
    /*
     * Rebuilding the grouped LIVE list walks every retained AP, so only do it when the
     * characterization model changed (new scan, finished request, profile change) or
     * once per interval so time/distance-based retention still ages entries out.
     */
    static bool wifi_list_built;
    static uint32_t wifi_list_generation;
    static int64_t wifi_list_refreshed_us;
    const uint32_t model_generation = characterization_service_generation();
    const int64_t poll_us = esp_timer_get_time();
    if( !wifi_list_built || model_generation != wifi_list_generation ||
        poll_us - wifi_list_refreshed_us >= WIFI_LIST_REFRESH_INTERVAL_US )
    {
        wifi_list_built = true;
        wifi_list_generation = model_generation;
        wifi_list_refreshed_us = poll_us;
        refresh_wifi_count();
        close_stale_wifi_views();
    }
    if( UI_TAB_HOTSPOTS == active_tab )
        refresh_hotspots( false );

    if( update_open_builds_after_check )
    {
        update_status_t update;
        update_service_status( &update );
        if( update.catalog_ready && !update_active( update.state ) )
        {
            update_open_builds_after_check = false;
            update_build_scroll_offset = 0U;
            update_builds_open = true;
        }
        else if( UPDATE_STATE_FAILED == update.state )
            update_open_builds_after_check = false;
    }

    input_event_t input_event;
    while( input_get( &input_event ) )
        if( !input_locked() )
            handle_input_event( &input_event );

    gesture_t gesture;
    while( gesture_get( &gesture ) )
    {
        if( input_locked() )
            continue;
        if( GESTURE_TAP == gesture.type )
            handle_tap( gesture.end_x, gesture.end_y );
        else if( update_builds_open )
        {
            const size_t count = update_service_build_count();
            const size_t max_offset =
                count > UPDATE_VISIBLE_ROWS ? count - UPDATE_VISIBLE_ROWS : 0U;
            if( GESTURE_SWIPE_UP == gesture.type && update_build_scroll_offset < max_offset )
                ++update_build_scroll_offset;
            else if( GESTURE_SWIPE_DOWN == gesture.type && update_build_scroll_offset > 0U )
                --update_build_scroll_offset;
        }
        else if( bssid_detail_open )
        {
            const characterization_ap_view_t *ap =
                characterization_service_known_access_point_find( bssid_detail_bssid );
            const size_t max_offset = bssid_detail_max_offset( ap );
            if( GESTURE_SWIPE_UP == gesture.type && bssid_detail_scroll_offset < max_offset )
                ++bssid_detail_scroll_offset;
            else if( GESTURE_SWIPE_DOWN == gesture.type && bssid_detail_scroll_offset > 0U )
                --bssid_detail_scroll_offset;
        }
        else if( hotspot_detail_open )
        {
            const hotspot_group_t *group = hotspot_selected_index < hotspot_group_count
                                               ? &hotspot_groups[ hotspot_selected_index ]
                                               : NULL;
            const size_t max_offset =
                NULL != group && group->bssid_count > HOTSPOT_DETAIL_VISIBLE_ROWS
                    ? group->bssid_count - HOTSPOT_DETAIL_VISIBLE_ROWS
                    : 0U;
            if( GESTURE_SWIPE_UP == gesture.type && hotspot_detail_scroll_offset < max_offset )
                ++hotspot_detail_scroll_offset;
            else if( GESTURE_SWIPE_DOWN == gesture.type && hotspot_detail_scroll_offset > 0U )
                --hotspot_detail_scroll_offset;
        }
        else if( UI_TAB_HOTSPOTS == active_tab )
        {
            if( GESTURE_SWIPE_UP == gesture.type )
                scroll_hotspots( 1 );
            else if( GESTURE_SWIPE_DOWN == gesture.type )
                scroll_hotspots( -1 );
        }
        else if( detail_open )
        {
            const characterization_ap_view_t *ap = selected_access_point();
            const size_t count = wifi_detail_bssid_count( ap );
            const size_t max_offset =
                count > WIFI_DETAIL_VISIBLE_ROWS ? count - WIFI_DETAIL_VISIBLE_ROWS : 0U;
            if( GESTURE_SWIPE_UP == gesture.type && wifi_detail_scroll_offset < max_offset )
                ++wifi_detail_scroll_offset;
            else if( GESTURE_SWIPE_DOWN == gesture.type && wifi_detail_scroll_offset > 0U )
                --wifi_detail_scroll_offset;
        }
        else if( !settings_open && !credential_editor_open && !credential_view_open &&
                 UI_TAB_WIFI == active_tab )
        {
            if( GESTURE_SWIPE_UP == gesture.type )
                scroll_wifi_list( 1 );
            else if( GESTURE_SWIPE_DOWN == gesture.type )
                scroll_wifi_list( -1 );
        }
    }

    static int64_t last_render_us;
    int64_t now = esp_timer_get_time();
    if( now - last_render_us >= 250000LL )
    {
        render();
        last_render_us = now;
    }
}
