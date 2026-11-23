/**
    view_hotspots.c : Durable Hotspots view and access-point detail page
    Description: Validated green/yellow history from the SD card grouped into networks and
                 sorted by the nearest known access point. Typing on the keyboard filters the
                 list by name. The access-point page is shared with the Nearby view.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "ui_model.h"
#include "ui_theme.h"
#include "ui_views.h"

#include "services/characterization/characterization_history.h"
#include "services/characterization/characterization_service.h"
#include "services/home/home_service.h"
#include "services/profile/profile_service.h"
#include "services/time/time_service.h"

#include "esp_timer.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#define HOTSPOT_ROW_MAX 80U
#define HOTSPOT_MEMBER_MAX 32U

typedef struct
{
    lv_obj_t *root;
    lv_obj_t *dot;
    lv_obj_t *title;
    lv_obj_t *subtitle;
    lv_obj_t *distance;
    size_t group_index;
} hotspot_row_t;

static lv_obj_t *search;
static lv_obj_t *summary;
static lv_obj_t *list;
static lv_obj_t *empty_state;
static lv_obj_t *empty_title;
static lv_obj_t *empty_detail;
static hotspot_row_t rows[ HOTSPOT_ROW_MAX ];
static size_t row_count;
static uint32_t shown_generation = UINT32_MAX;
static char shown_filter[ 33 ];

static bool contains_ignore_case( const char *a_text, const char *a_needle )
{
    if( '\0' == a_needle[ 0 ] )
        return true;
    const size_t needle_length = strlen( a_needle );
    for( const char *start = a_text; '\0' != *start; ++start )
    {
        size_t index = 0U;
        while( index < needle_length && '\0' != start[ index ] &&
               tolower( (unsigned char)start[ index ] ) ==
                   tolower( (unsigned char)a_needle[ index ] ) )
            ++index;
        if( index == needle_length )
            return true;
    }
    return false;
}

static void row_clicked( lv_event_t *a_event );

static hotspot_row_t *create_row( size_t a_index )
{
    hotspot_row_t *row = &rows[ a_index ];
    row->root = lv_obj_create( list );
    lv_obj_remove_style_all( row->root );
    lv_obj_set_size( row->root, LV_PCT( 100 ), 40 );
    lv_obj_set_style_bg_color( row->root, UI_COLOR_SURFACE, 0 );
    lv_obj_set_style_bg_opa( row->root, LV_OPA_COVER, 0 );
    lv_obj_set_style_bg_color( row->root, UI_COLOR_SURFACE_HI, LV_STATE_PRESSED );
    lv_obj_set_style_radius( row->root, 8, 0 );
    lv_obj_add_flag( row->root, LV_OBJ_FLAG_CLICKABLE );
    lv_obj_remove_flag( row->root, LV_OBJ_FLAG_SCROLLABLE );
    lv_obj_add_event_cb( row->root, row_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)a_index );
    ui_focusable( row->root );
    row->dot = ui_dot( row->root, 10, UI_COLOR_GREEN );
    lv_obj_align( row->dot, LV_ALIGN_LEFT_MID, 8, 0 );
    row->title = ui_label( row->root, UI_FONT_BODY, UI_COLOR_TEXT, "" );
    ui_label_one_line( row->title );
    lv_obj_set_width( row->title, 190 );
    lv_obj_align( row->title, LV_ALIGN_TOP_LEFT, 26, 4 );
    row->subtitle = ui_label( row->root, UI_FONT_SMALL, UI_COLOR_MUTED, "" );
    ui_label_one_line( row->subtitle );
    lv_obj_set_width( row->subtitle, 200 );
    lv_obj_align( row->subtitle, LV_ALIGN_BOTTOM_LEFT, 26, -4 );
    row->distance = ui_label( row->root, UI_FONT_SMALL, UI_COLOR_YELLOW, "" );
    lv_obj_align( row->distance, LV_ALIGN_RIGHT_MID, -8, 0 );
    return row;
}

static void open_group_page( size_t a_group_index );

static void row_clicked( lv_event_t *a_event )
{
    const size_t index = (size_t)(uintptr_t)lv_event_get_user_data( a_event );
    if( index < row_count )
        open_group_page( rows[ index ].group_index );
}

static void search_changed( lv_event_t *a_event )
{
    (void)a_event;
    ui_shell_request_refresh();
}

static void hotspots_create( lv_obj_t *a_parent )
{
    lv_obj_t *top = lv_obj_create( a_parent );
    lv_obj_remove_style_all( top );
    lv_obj_set_size( top, UI_SCREEN_WIDTH, 32 );
    lv_obj_set_style_pad_hor( top, 6, 0 );
    lv_obj_remove_flag( top, LV_OBJ_FLAG_SCROLLABLE );
    search = lv_textarea_create( top );
    lv_obj_set_size( search, 170, 28 );
    lv_obj_align( search, LV_ALIGN_LEFT_MID, 0, 0 );
    lv_textarea_set_one_line( search, true );
    lv_textarea_set_max_length( search, 32 );
    lv_textarea_set_placeholder_text( search, LV_SYMBOL_KEYBOARD " Filter" );
    lv_obj_set_style_text_font( search, UI_FONT_SMALL, 0 );
    lv_obj_set_style_pad_ver( search, 5, 0 );
    lv_obj_set_style_bg_color( search, UI_COLOR_SURFACE, 0 );
    lv_obj_set_style_border_width( search, 1, 0 );
    lv_obj_set_style_border_color( search, UI_COLOR_BORDER, 0 );
    lv_obj_add_event_cb( search, search_changed, LV_EVENT_VALUE_CHANGED, NULL );
    summary = ui_label( top, UI_FONT_SMALL, UI_COLOR_MUTED, "" );
    lv_obj_align( summary, LV_ALIGN_RIGHT_MID, -2, 0 );

    lv_obj_t *holder = lv_obj_create( a_parent );
    lv_obj_remove_style_all( holder );
    lv_obj_set_size( holder, UI_SCREEN_WIDTH, UI_CONTENT_HEIGHT - 32 );
    lv_obj_set_pos( holder, 0, 32 );
    lv_obj_remove_flag( holder, LV_OBJ_FLAG_SCROLLABLE );
    list = ui_scroll_column( holder );
    lv_obj_set_style_pad_top( list, 2, 0 );
    lv_obj_set_style_pad_row( list, 4, 0 );

    empty_state = lv_obj_create( holder );
    lv_obj_remove_style_all( empty_state );
    lv_obj_set_size( empty_state, LV_PCT( 100 ), LV_PCT( 100 ) );
    lv_obj_set_flex_flow( empty_state, LV_FLEX_FLOW_COLUMN );
    lv_obj_set_flex_align(
        empty_state, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER );
    lv_obj_remove_flag( empty_state, LV_OBJ_FLAG_CLICKABLE );
    ui_label( empty_state, UI_FONT_HERO, UI_COLOR_DIM, LV_SYMBOL_LIST );
    empty_title = ui_label( empty_state, UI_FONT_BODY, UI_COLOR_MUTED, "" );
    empty_detail = ui_label( empty_state, UI_FONT_SMALL, UI_COLOR_DIM, "" );
}

static void hotspots_refresh( void )
{
    hotspot_model_refresh( false );
    const char *filter = lv_textarea_get_text( search );
    /* Keep the loading percentage moving while history replays. */
    if( characterization_history_is_available() && !characterization_history_ready() )
        hotspot_model_refresh( true );
    const bool changed = shown_generation != hotspot_model_generation() ||
                         0 != strncmp( shown_filter, filter, sizeof( shown_filter ) );
    if( !changed && 0U != row_count )
        return;
    shown_generation = hotspot_model_generation();
    snprintf( shown_filter, sizeof( shown_filter ), "%s", filter );

    size_t shown = 0U;
    for( size_t index = 0U; index < hotspot_model_count() && shown < HOTSPOT_ROW_MAX; ++index )
    {
        const hotspot_group_t *group = hotspot_model_at( index );
        if( !contains_ignore_case( group->ssid, filter ) )
            continue;
        hotspot_row_t *row = shown < row_count ? &rows[ shown ] : create_row( row_count++ );
        row->group_index = index;
        if( group->cluster_count > 1U )
            ui_label_setf( row->title, "%s  #%u", group->ssid, (unsigned)group->cluster + 1U );
        else
            ui_label_set( row->title, group->ssid );
        char age[ 12 ] = "";
        time_t now = 0;
        if( time_service_get( &now ) && group->last_validated > 0 && now >= group->last_validated )
            ui_format_age( (int64_t)( now - group->last_validated ), age, sizeof( age ) );
        ui_label_setf( row->subtitle,
                       "%s%s \xE2\x80\xA2 %u AP%s \xE2\x80\xA2 %u check%s%s%s",
                       0U != group->camera_evidence ? "CAM \xE2\x80\xA2 " : "",
                       ui_auth_label( group->auth_mode ),
                       (unsigned)group->bssid_count,
                       1U == group->bssid_count ? "" : "s",
                       (unsigned)group->success_count,
                       1U == group->success_count ? "" : "s",
                       '\0' != age[ 0 ] ? " \xE2\x80\xA2 " : "",
                       age );
        lv_obj_set_style_bg_color(
            row->dot, ui_status_color( (characterization_status_t)group->best_status ), 0 );
        char distance[ 20 ] = "";
        if( group->distance_valid )
            ui_format_distance( group->distance_m, group->direction, distance, sizeof( distance ) );
        if( home_service_find( group->ssid, group->auth_mode ) >= 0 )
        {
            char with_home[ 32 ];
            snprintf( with_home, sizeof( with_home ), LV_SYMBOL_HOME " %s", distance );
            ui_label_set( row->distance, with_home );
            ui_label_color( row->distance, UI_COLOR_PURPLE );
        }
        else
        {
            ui_label_set( row->distance, distance );
            ui_label_color( row->distance, UI_COLOR_YELLOW );
        }
        ++shown;
    }
    while( row_count > shown )
    {
        --row_count;
        lv_obj_delete( rows[ row_count ].root );
        memset( &rows[ row_count ], 0, sizeof( rows[ row_count ] ) );
    }
    if( characterization_history_is_available() && !characterization_history_ready() )
        ui_label_setf(
            summary, "Loading %u%%", (unsigned)characterization_history_replay_percent() );
    else
        ui_label_setf( summary,
                       "%u nets \xE2\x80\xA2 %u APs%s%s",
                       (unsigned)hotspot_model_count(),
                       (unsigned)hotspot_model_bssid_total(),
                       0U != characterization_history_bad_lines() ? " \xE2\x80\xA2 BAD" : "",
                       characterization_history_write_pending() ? " \xE2\x80\xA2 SD!" : "" );
    ui_label_color( summary,
                    characterization_history_write_pending() ? UI_COLOR_ORANGE : UI_COLOR_MUTED );

    if( 0U == shown )
    {
        lv_obj_remove_flag( empty_state, LV_OBJ_FLAG_HIDDEN );
        if( characterization_history_is_available() && !characterization_history_ready() )
        {
            ui_label_set( empty_title, "Loading history" );
            ui_label_set( empty_detail, "Verified hotspots appear in a moment" );
        }
        else if( !characterization_history_is_available() )
        {
            ui_label_set( empty_title, "History unavailable" );
            ui_label_set( empty_detail, "Insert an SD card to keep verified hotspots" );
        }
        else if( '\0' != filter[ 0 ] )
        {
            ui_label_set( empty_title, "No match" );
            ui_label_set( empty_detail, "Clear the filter to see every network" );
        }
        else
        {
            ui_label_set( empty_title, "No verified hotspots yet" );
            ui_label_set( empty_detail, "Networks that pass a check are kept here" );
        }
    }
    else
        lv_obj_add_flag( empty_state, LV_OBJ_FLAG_HIDDEN );
}

/* Typing anywhere in the view starts filtering. */
static bool hotspots_typed( uint32_t a_character )
{
    if( a_character < 0x20U || a_character >= 0x7FU )
        return false;
    lv_group_focus_obj( search );
    lv_textarea_add_char( search, a_character );
    return true;
}

const ui_view_t ui_view_hotspots = {
    .name = "Hotspots",
    .symbol = LV_SYMBOL_LIST,
    .create = hotspots_create,
    .refresh = hotspots_refresh,
    .typed = hotspots_typed,
};

/* ---------- group page ---------- */

typedef struct
{
    char ssid[ 33 ];
    wifi_auth_mode_t auth_mode;
    uint8_t bssid[ 6 ];
} group_identity_t;

static group_identity_t group_identity;
static const characterization_history_entry_t *group_members[ HOTSPOT_MEMBER_MAX ];
static size_t group_member_count;
static uint8_t group_member_bssids[ HOTSPOT_MEMBER_MAX ][ 6 ];

static lv_obj_t *group_home_button;

static void group_home_clicked( lv_event_t *a_event )
{
    (void)a_event;
    const int existing = home_service_find( group_identity.ssid, group_identity.auth_mode );
    if( existing >= 0 )
    {
        (void)home_service_remove( (size_t)existing );
        ui_toast( "No longer a Home network", UI_COLOR_MUTED );
        ui_page_pop();
        return;
    }
    characterization_network_evidence_t evidence = { 0 };
    bool location_valid = false;
    double latitude = 0.0;
    double longitude = 0.0;
    for( size_t index = 0U; index < group_member_count; ++index )
    {
        const characterization_history_entry_t *entry = group_members[ index ];
        if( !evidence.subnet_valid && entry->evidence.subnet_valid )
        {
            evidence.subnet_valid = true;
            evidence.gateway = entry->evidence.gateway;
            evidence.netmask = entry->evidence.netmask;
        }
        if( !evidence.gateway_mac_valid && entry->evidence.gateway_mac_valid )
        {
            evidence.gateway_mac_valid = true;
            memcpy( evidence.gateway_mac, entry->evidence.gateway_mac, 6U );
        }
        if( !location_valid && entry->location_valid )
        {
            location_valid = true;
            latitude = entry->centroid_latitude_deg;
            longitude = entry->centroid_longitude_deg;
        }
    }
    const esp_err_t result = home_service_add_known( group_identity.ssid,
                                                     group_identity.auth_mode,
                                                     (const uint8_t( * )[ 6 ])group_member_bssids,
                                                     group_member_count,
                                                     &evidence,
                                                     location_valid,
                                                     latitude,
                                                     longitude );
    ui_toast( ESP_OK == result ? LV_SYMBOL_HOME " Home saved" : "Up to 4 Home networks",
              ESP_OK == result ? UI_COLOR_PURPLE : UI_COLOR_YELLOW );
    ui_page_pop();
}

static void group_member_clicked( lv_event_t *a_event )
{
    const size_t index = (size_t)(uintptr_t)lv_event_get_user_data( a_event );
    if( index < group_member_count )
        ui_open_bssid_page(
            group_member_bssids[ index ], group_identity.ssid, group_identity.auth_mode, true );
}

static void open_group_page( size_t a_group_index )
{
    const hotspot_group_t *group = hotspot_model_at( a_group_index );
    if( NULL == group )
        return;
    memset( &group_identity, 0, sizeof( group_identity ) );
    snprintf( group_identity.ssid, sizeof( group_identity.ssid ), "%s", group->ssid );
    group_identity.auth_mode = group->auth_mode;

    lv_obj_t *body = ui_page_push( group->ssid, NULL, NULL );
    if( NULL == body )
        return;
    lv_obj_t *hero = ui_card( body );
    lv_obj_t *pill =
        ui_pill( hero,
                 CHARACTERIZATION_STATUS_GREEN == group->best_status ? "Internet verified"
                                                                     : "Joined, limited",
                 ui_status_color( (characterization_status_t)group->best_status ) );
    (void)pill;
    lv_obj_t *title = ui_label( hero, UI_FONT_LARGE, UI_COLOR_TEXT, group->ssid );
    ui_label_one_line( title );
    lv_obj_set_width( title, LV_PCT( 100 ) );
    ui_label_setf( ui_label( hero, UI_FONT_SMALL, UI_COLOR_MUTED, "" ),
                   "%s \xE2\x80\xA2 %u access point%s \xE2\x80\xA2 %u successful check%s",
                   ui_auth_label( group->auth_mode ),
                   (unsigned)group->bssid_count,
                   1U == group->bssid_count ? "" : "s",
                   (unsigned)group->success_count,
                   1U == group->success_count ? "" : "s" );
    if( group->distance_valid )
    {
        char distance[ 24 ];
        ui_format_distance( group->distance_m, group->direction, distance, sizeof( distance ) );
        ui_label_setf( ui_label( hero, UI_FONT_BODY, UI_COLOR_YELLOW, "" ),
                       LV_SYMBOL_GPS " Nearest AP %s",
                       distance );
    }

    group_member_count = hotspot_model_members( group, group_members, HOTSPOT_MEMBER_MAX );
    bool joined_by_profile = false;
    for( size_t index = 0U; index < group_member_count; ++index )
        if( NULL != profile_service_for_bssid(
                        group_members[ index ]->bssid, group->ssid, group->auth_mode ) )
            joined_by_profile = true;
    const bool is_home = home_service_find( group->ssid, group->auth_mode ) >= 0;
    group_home_button =
        ui_button( body,
                   LV_SYMBOL_HOME,
                   is_home ? "Home: remove"
                           : ( joined_by_profile ? "Set as Home" : "Home needs a saved password" ),
                   is_home ? UI_BUTTON_DANGER : UI_BUTTON_SECONDARY,
                   group_home_clicked,
                   NULL );
    lv_obj_set_width( group_home_button, LV_PCT( 100 ) );
    ui_set_enabled( group_home_button, is_home || joined_by_profile );

    ui_section( body, "ACCESS POINTS" );
    gps_snapshot_t gps = { 0 };
    const bool have_fix = gps_snapshot_get( &gps ) && gps.location_valid;
    for( size_t index = 0U; index < group_member_count; ++index )
    {
        const characterization_history_entry_t *entry = group_members[ index ];
        memcpy( group_member_bssids[ index ], entry->bssid, 6U );
        lv_obj_t *row = lv_obj_create( body );
        lv_obj_remove_style_all( row );
        lv_obj_set_size( row, LV_PCT( 100 ), 40 );
        lv_obj_set_style_bg_color( row, UI_COLOR_SURFACE, 0 );
        lv_obj_set_style_bg_opa( row, LV_OPA_COVER, 0 );
        lv_obj_set_style_bg_color( row, UI_COLOR_SURFACE_HI, LV_STATE_PRESSED );
        lv_obj_set_style_radius( row, 8, 0 );
        lv_obj_add_flag( row, LV_OBJ_FLAG_CLICKABLE );
        lv_obj_remove_flag( row, LV_OBJ_FLAG_SCROLLABLE );
        lv_obj_add_event_cb(
            row, group_member_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)index );
        ui_focusable( row );
        lv_obj_t *dot =
            ui_dot( row, 8, ui_status_color( (characterization_status_t)entry->status ) );
        lv_obj_align( dot, LV_ALIGN_LEFT_MID, 8, 0 );
        char mac[ 20 ];
        ui_format_mac( entry->bssid, mac, sizeof( mac ) );
        lv_obj_t *mac_label = ui_label( row, UI_FONT_SMALL, UI_COLOR_TEXT, mac );
        lv_obj_align( mac_label, LV_ALIGN_TOP_LEFT, 24, 4 );
        lv_obj_t *detail = ui_label( row, UI_FONT_SMALL, UI_COLOR_MUTED, "" );
        ui_label_one_line( detail );
        lv_obj_set_width( detail, 200 );
        lv_obj_align( detail, LV_ALIGN_BOTTOM_LEFT, 24, -4 );
        ui_label_setf( detail,
                       "%s%s%s \xE2\x80\xA2 %d dBm",
                       '\0' != entry->public_ip[ 0 ] ? entry->public_ip : "no egress",
                       '\0' != entry->cloudflare_colo[ 0 ] ? " " : "",
                       entry->cloudflare_colo,
                       entry->rssi_last );
        double distance_m = 0.0;
        const char *direction = NULL;
        if( have_fix && entry->location_valid &&
            ui_distance( &gps,
                         entry->centroid_latitude_deg,
                         entry->centroid_longitude_deg,
                         &distance_m,
                         &direction ) )
        {
            char distance[ 20 ];
            ui_format_distance( distance_m, direction, distance, sizeof( distance ) );
            lv_obj_t *distance_label = ui_label( row, UI_FONT_SMALL, UI_COLOR_YELLOW, distance );
            lv_obj_align( distance_label, LV_ALIGN_RIGHT_MID, -8, 0 );
        }
    }
}

/* ---------- access point page ---------- */

typedef struct
{
    uint8_t bssid[ 6 ];
    char ssid[ 33 ];
    wifi_auth_mode_t auth_mode;
    bool historical;
} bssid_identity_t;

static bssid_identity_t bssid_identity;
static lv_obj_t *bssid_status;
static lv_obj_t *bssid_signal;
static lv_obj_t *bssid_state;
static lv_obj_t *bssid_recheck;

static void bssid_recheck_clicked( lv_event_t *a_event )
{
    (void)a_event;
    const esp_err_t result = characterization_service_request( bssid_identity.bssid );
    ui_toast( ESP_OK == result ? "Recheck queued" : "Recheck not possible now",
              ESP_OK == result ? UI_COLOR_BLUE : UI_COLOR_YELLOW );
}

static void bssid_refresh( void *a_context )
{
    (void)a_context;
    if( bssid_identity.historical )
        return;
    const characterization_ap_view_t *ap =
        characterization_service_known_access_point_find( bssid_identity.bssid );
    if( NULL == ap )
    {
        ui_pill_set( bssid_status, "Not heard", UI_COLOR_DIM );
        ui_set_enabled( bssid_recheck, false );
        return;
    }
    ui_pill_set( bssid_status, ui_ap_status_text( ap ), ui_ap_status_color( ap ) );
    if( ap->currently_observed )
        ui_label_setf( bssid_signal, "%d dBm \xE2\x80\xA2 channel %u", ap->rssi_dbm, ap->channel );
    else
        ui_label_setf(
            bssid_signal, "last %d dBm \xE2\x80\xA2 channel %u", ap->rssi_dbm, ap->channel );
    char activity[ 24 ];
    ui_activity_text( ap, activity, sizeof( activity ) );
    if( '\0' != activity[ 0 ] )
        ui_label_set( bssid_state, activity );
    else if( ATTEMPT_NONE != ap->last_attempt )
    {
        char age[ 12 ];
        ui_format_age(
            ( esp_timer_get_time() - ap->last_attempt_us ) / 1000000LL, age, sizeof( age ) );
        if( 0 != ap->last_attempt_reason )
            ui_label_setf( bssid_state,
                           "%s \xE2\x80\xA2 last: %s (reason %ld), %s ago",
                           characterization_credential_label( ap->credential ),
                           characterization_attempt_label( ap->last_attempt ),
                           (long)ap->last_attempt_reason,
                           age );
        else
            ui_label_setf( bssid_state,
                           "%s \xE2\x80\xA2 last: %s, %s ago",
                           characterization_credential_label( ap->credential ),
                           characterization_attempt_label( ap->last_attempt ),
                           age );
    }
    else
        ui_label_set( bssid_state, characterization_credential_label( ap->credential ) );
    ui_set_enabled( bssid_recheck,
                    ap->eligible && ap->currently_observed && !ap->characterization_pending );
}

void ui_open_bssid_page( const uint8_t a_bssid[ 6 ],
                         const char *a_ssid,
                         wifi_auth_mode_t a_auth_mode,
                         bool a_historical )
{
    memset( &bssid_identity, 0, sizeof( bssid_identity ) );
    memcpy( bssid_identity.bssid, a_bssid, 6U );
    snprintf( bssid_identity.ssid, sizeof( bssid_identity.ssid ), "%s", a_ssid );
    bssid_identity.auth_mode = a_auth_mode;
    bssid_identity.historical = a_historical;

    char mac[ 20 ];
    ui_format_mac( a_bssid, mac, sizeof( mac ) );
    lv_obj_t *body = ui_page_push( mac, bssid_refresh, NULL );
    if( NULL == body )
        return;

    characterization_history_entry_t history = { 0 };
    characterization_network_config_t network = { 0 };
    const bool have_history = ESP_OK == characterization_history_detail(
                                            a_bssid, a_ssid, a_auth_mode, &history, &network );

    lv_obj_t *hero = ui_card( body );
    bssid_status = ui_pill( hero, "", UI_COLOR_DIM );
    if( a_historical )
        ui_pill_set( bssid_status,
                     CHARACTERIZATION_STATUS_GREEN == history.status ? "Internet verified"
                                                                     : "Joined, limited",
                     ui_status_color( (characterization_status_t)history.status ) );
    lv_obj_t *title = ui_label( hero, UI_FONT_TITLE, UI_COLOR_TEXT, a_ssid );
    ui_label_one_line( title );
    lv_obj_set_width( title, LV_PCT( 100 ) );
    ui_label( hero, UI_FONT_SMALL, UI_COLOR_MUTED, ui_vendor( a_bssid ) );
    bssid_signal = ui_label( hero, UI_FONT_SMALL, UI_COLOR_TEXT, "" );
    bssid_state = ui_label( hero, UI_FONT_SMALL, UI_COLOR_BLUE, "" );
    if( a_historical )
        ui_label_setf( bssid_signal, "Last check at %d dBm", history.rssi_last );

    if( !a_historical )
    {
        bssid_recheck = ui_button( body,
                                   LV_SYMBOL_REFRESH,
                                   "Recheck this access point",
                                   UI_BUTTON_PRIMARY,
                                   bssid_recheck_clicked,
                                   NULL );
        lv_obj_set_width( bssid_recheck, LV_PCT( 100 ) );
    }

    lv_obj_t *card = ui_card( body );
    ui_section( card, "LAST VERIFIED NETWORK" );
    if( have_history )
    {
        char text[ 48 ];
        ui_label_set( ui_kv_row( card, "Security" ), ui_auth_label( a_auth_mode ) );
        /* Client addresses are not kept in history (as in RFScout); older records may have one. */
        if( 0U != network.client_ip )
        {
            ui_format_ipv4( network.client_ip, text, sizeof( text ) );
            ui_label_set( ui_kv_row( card, "Client IP" ), text );
        }
        ui_format_ipv4( network.netmask, text, sizeof( text ) );
        ui_label_set( ui_kv_row( card, "Netmask" ), text );
        ui_format_ipv4( network.gateway, text, sizeof( text ) );
        ui_label_set( ui_kv_row( card, "Gateway" ), text );
        if( network.gateway_mac_valid )
        {
            ui_format_mac( network.gateway_mac, text, sizeof( text ) );
            ui_label_set( ui_kv_row( card, "Gateway MAC" ), text );
        }
        ui_format_ipv4( network.dns_main, text, sizeof( text ) );
        ui_label_set( ui_kv_row( card, "DNS" ), text );
        if( 0U != network.dns_backup )
        {
            ui_format_ipv4( network.dns_backup, text, sizeof( text ) );
            ui_label_set( ui_kv_row( card, "DNS 2" ), text );
        }
        ui_label_set( ui_kv_row( card, "Public IP" ),
                      '\0' != network.public_ip[ 0 ] ? network.public_ip : "-" );
        ui_label_set( ui_kv_row( card, "Cloudflare colo" ),
                      '\0' != network.cloudflare_colo[ 0 ] ? network.cloudflare_colo : "-" );
        if( 0 < history.validated_at &&
            time_service_format_iso8601_utc( (time_t)history.validated_at, text, sizeof( text ) ) )
            ui_label_set( ui_kv_row( card, "Validated" ), text );
        ui_label_setf(
            ui_kv_row( card, "Successful checks" ), "%lu", (unsigned long)history.success_count );
        if( history.location_valid )
            ui_label_setf( ui_kv_row( card, "Location" ),
                           "%.5f, %.5f (%lu pts)",
                           history.centroid_latitude_deg,
                           history.centroid_longitude_deg,
                           (unsigned long)history.location_samples );
        if( network.ntp_valid && network.ntp_delta_valid )
            ui_label_setf(
                ui_kv_row( card, "Network time" ), "%+ld s from local", (long)network.ntp_delta_s );
        else if( network.ntp_valid )
            ui_label_set( ui_kv_row( card, "Network time" ), "answered (unscored)" );
        if( 0U != history.camera_evidence )
            ui_label_set( ui_kv_row( card, "Gateway hint" ), "camera-like banner (tentative)" );
        ui_label_setf( ui_kv_row( card, "Identity" ), "#%lu", (unsigned long)history.identity_id );
    }
    else
        ui_label( card,
                  UI_FONT_SMALL,
                  UI_COLOR_MUTED,
                  "No verified characterization on the SD card yet." );
    bssid_refresh( NULL );
}
