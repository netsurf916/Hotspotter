/**
    view_sync.c : RFScoutWeb sync and Home networks view
    Description: Enrollment, token fingerprint, upload progress and history, Home networks with
                 automatic upload on arrival, and the choice of what to send.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "ui_model.h"
#include "ui_theme.h"
#include "ui_views.h"

#include "services/home/home_service.h"
#include "services/time/time_service.h"
#include "services/upload/upload_service.h"

#include <stdio.h>
#include <string.h>

static lv_obj_t *server_host;
static lv_obj_t *enrollment_pill;
static lv_obj_t *fingerprint_label;
static lv_obj_t *upload_message;
static lv_obj_t *upload_bar;
static lv_obj_t *upload_counts;
static lv_obj_t *upload_button;
static lv_obj_t *last_label;
static lv_obj_t *home_summary;
static lv_obj_t *home_list;
static lv_obj_t *auto_switch;
static lv_obj_t *floor_stepper;
static size_t shown_home_count = SIZE_MAX;
static int shown_home_present = -2;

static lv_color_t enrollment_color( upload_enrollment_t a_enrollment )
{
    switch( a_enrollment )
    {
        case UPLOAD_ENROLLMENT_APPROVED:
            return UI_COLOR_GREEN;
        case UPLOAD_ENROLLMENT_PENDING:
        case UPLOAD_ENROLLMENT_BUSY:
            return UI_COLOR_YELLOW;
        case UPLOAD_ENROLLMENT_REVOKED:
        case UPLOAD_ENROLLMENT_CONFLICT:
            return UI_COLOR_RED;
        case UPLOAD_ENROLLMENT_UNKNOWN:
        default:
            return UI_COLOR_MUTED;
    }
}

static void upload_clicked( lv_event_t *a_event )
{
    (void)a_event;
    if( upload_service_active() )
    {
        upload_service_stop();
        ui_toast( "Upload stopped", UI_COLOR_MUTED );
        return;
    }
    const esp_err_t result = upload_service_start( false, NULL );
    if( ESP_OK != result )
        ui_toast( "Upload could not start", UI_COLOR_RED );
}

static void endpoint_saved( const char *a_text, void *a_context )
{
    (void)a_context;
    const esp_err_t result = upload_service_set_endpoint( a_text );
    const char *message = "Server saved";
    if( ESP_ERR_INVALID_ARG == result )
        message = "Use an https:// address";
    else if( ESP_OK != result && upload_service_active() )
        message = "Stop the upload before changing the server";
    else if( ESP_OK != result )
        message = "Could not save the server";
    ui_toast( message, ESP_OK == result ? UI_COLOR_GREEN : UI_COLOR_RED );
}

static void server_clicked( lv_event_t *a_event )
{
    (void)a_event;
    char endpoint[ UPLOAD_ENDPOINT_MAX + 1U ];
    upload_service_endpoint( endpoint, sizeof( endpoint ) );
    ui_open_text_page(
        "RFScoutWeb server",
        "The https:// address RFScoutWeb answers on, for example https://example.net/rfscout/. "
        "Each server keeps its own upload progress.",
        endpoint,
        false,
        UPLOAD_ENDPOINT_MAX,
        endpoint_saved,
        NULL );
}

static void source_changed( lv_event_t *a_event )
{
    const upload_source_t source = (upload_source_t)(intptr_t)lv_event_get_user_data( a_event );
    const bool on = lv_obj_has_state( lv_event_get_target_obj( a_event ), LV_STATE_CHECKED );
    (void)upload_service_set_source_enabled( source, on );
}

static void sources_clicked( lv_event_t *a_event )
{
    (void)a_event;
    lv_obj_t *body = ui_page_push( "What to send", NULL, NULL );
    if( NULL == body )
        return;
    static const char *const details[ UPLOAD_SOURCE_COUNT ] = {
        [UPLOAD_SOURCE_HISTORY] = "Verified networks: gateway, DNS, egress and location",
        [UPLOAD_SOURCE_SIGHTINGS] = "Where eligible access points were heard",
        [UPLOAD_SOURCE_TRACK] = "GPS breadcrumbs, one file per day",
        [UPLOAD_SOURCE_CAPTURES] = "PCAPNG segments, sent whole once closed",
        [UPLOAD_SOURCE_PROBES] = "Gateway camera-hint reports (headers kept as received)",
        [UPLOAD_SOURCE_LOGS] = "This device's own JSON logs (largest, sent last)",
        [UPLOAD_SOURCE_LORA] = "LoRa packets heard, from the LoRa journal",
    };
    lv_obj_t *card = ui_card( body );
    for( int source = 0; source < (int)UPLOAD_SOURCE_COUNT; ++source )
    {
        lv_obj_t *control = ui_switch_row( card,
                                           upload_service_source_name( (upload_source_t)source ),
                                           details[ source ],
                                           source_changed,
                                           (void *)(intptr_t)source );
        ui_switch_set( control, upload_service_source_enabled( (upload_source_t)source ) );
    }
    lv_obj_t *note =
        ui_label( body,
                  UI_FONT_SMALL,
                  UI_COLOR_MUTED,
                  "Saved passwords never leave the device. A source turned off keeps its "
                  "progress and sends only what is new when turned back on." );
    lv_label_set_long_mode( note, LV_LABEL_LONG_WRAP );
    lv_obj_set_width( note, LV_PCT( 100 ) );
}

static void home_remove_clicked( lv_event_t *a_event )
{
    const size_t index = (size_t)(uintptr_t)lv_event_get_user_data( a_event );
    if( ESP_OK == home_service_remove( index ) )
        ui_toast( "Home removed", UI_COLOR_MUTED );
    ui_page_pop();
}

static void home_clicked( lv_event_t *a_event )
{
    const size_t index = (size_t)(uintptr_t)lv_event_get_user_data( a_event );
    const home_network_t *home = home_service_at( index );
    if( NULL == home )
        return;
    lv_obj_t *body = ui_page_push( home->ssid, NULL, NULL );
    if( NULL == body )
        return;
    lv_obj_t *card = ui_card( body );
    ui_focusable( card );
    char text[ 40 ];
    ui_label_set( ui_kv_row( card, "Security" ), ui_auth_label( home->auth_mode ) );
    ui_label_setf( ui_kv_row( card, "Access points" ), "%u", (unsigned)home->bssid_count );
    if( home->subnet_valid )
    {
        ui_format_ipv4( home->gateway, text, sizeof( text ) );
        ui_label_set( ui_kv_row( card, "Gateway" ), text );
    }
    if( home->gateway_mac_valid )
    {
        ui_format_mac( home->gateway_mac, text, sizeof( text ) );
        ui_label_set( ui_kv_row( card, "Gateway MAC" ), text );
    }
    if( home->location_valid )
        ui_label_setf(
            ui_kv_row( card, "Location" ), "%.4f, %.4f", home->latitude_deg, home->longitude_deg );
    for( size_t bssid = 0U; bssid < home->bssid_count; ++bssid )
    {
        ui_format_mac( home->bssids[ bssid ], text, sizeof( text ) );
        ui_label( card, UI_FONT_SMALL, UI_COLOR_MUTED, text );
    }
    lv_obj_t *note =
        ui_label( body,
                  UI_FONT_SMALL,
                  UI_COLOR_MUTED,
                  "Uploads start when one of these access points is heard and the gateway "
                  "matches. New access points with the same gateway are learned." );
    lv_label_set_long_mode( note, LV_LABEL_LONG_WRAP );
    lv_obj_set_width( note, LV_PCT( 100 ) );
    lv_obj_t *remove = ui_button( body,
                                  LV_SYMBOL_TRASH,
                                  "Remove Home",
                                  UI_BUTTON_DANGER,
                                  home_remove_clicked,
                                  (void *)(uintptr_t)index );
    lv_obj_set_width( remove, LV_PCT( 100 ) );
}

static void auto_changed( lv_event_t *a_event )
{
    home_settings_t settings;
    home_service_settings( &settings );
    settings.auto_upload = lv_obj_has_state( lv_event_get_target_obj( a_event ), LV_STATE_CHECKED );
    (void)home_service_set_settings( &settings );
}

static void floor_step( lv_obj_t *a_stepper, int a_direction, void *a_context )
{
    (void)a_stepper;
    (void)a_context;
    home_settings_t settings;
    home_service_settings( &settings );
    int floor = (int)settings.battery_floor + a_direction * 10;
    if( floor < 0 )
        floor = 0;
    if( floor > 90 )
        floor = 90;
    settings.battery_floor = (uint8_t)floor;
    (void)home_service_set_settings( &settings );
}

static void rebuild_homes( void )
{
    lv_obj_clean( home_list );
    home_status_t status;
    home_service_status( &status );
    for( size_t index = 0U; index < home_service_count(); ++index )
    {
        const home_network_t *home = home_service_at( index );
        lv_obj_t *row = lv_obj_create( home_list );
        lv_obj_remove_style_all( row );
        lv_obj_set_size( row, LV_PCT( 100 ), 30 );
        lv_obj_set_style_bg_color( row, UI_COLOR_SURFACE_HI, 0 );
        lv_obj_set_style_bg_opa( row, LV_OPA_COVER, 0 );
        lv_obj_set_style_radius( row, 6, 0 );
        lv_obj_add_flag( row, LV_OBJ_FLAG_CLICKABLE );
        lv_obj_remove_flag( row, LV_OBJ_FLAG_SCROLLABLE );
        lv_obj_add_event_cb( row, home_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)index );
        ui_focusable( row );
        const bool present = status.present && status.index == (int)index;
        lv_obj_t *icon =
            ui_label( row, UI_FONT_BODY, present ? UI_COLOR_PURPLE : UI_COLOR_DIM, LV_SYMBOL_HOME );
        lv_obj_align( icon, LV_ALIGN_LEFT_MID, 8, 0 );
        lv_obj_t *name = ui_label( row, UI_FONT_BODY, UI_COLOR_TEXT, home->ssid );
        ui_label_one_line( name );
        lv_obj_set_width( name, 170 );
        lv_obj_align( name, LV_ALIGN_LEFT_MID, 30, 0 );
        lv_obj_t *state = ui_label(
            row, UI_FONT_SMALL, present ? UI_COLOR_PURPLE : UI_COLOR_MUTED, present ? "here" : "" );
        if( !present )
            ui_label_setf(
                state, "%u AP%s", (unsigned)home->bssid_count, 1U == home->bssid_count ? "" : "s" );
        lv_obj_align( state, LV_ALIGN_RIGHT_MID, -8, 0 );
    }
    if( 0U == home_service_count() )
    {
        lv_obj_t *hint = ui_label( home_list,
                                   UI_FONT_SMALL,
                                   UI_COLOR_MUTED,
                                   "No Home yet. Open a network in Nearby and tap " LV_SYMBOL_HOME
                                   " Set Home." );
        lv_label_set_long_mode( hint, LV_LABEL_LONG_WRAP );
        lv_obj_set_width( hint, LV_PCT( 100 ) );
    }
    shown_home_count = home_service_count();
    shown_home_present = status.present ? status.index : -1;
}

static void sync_create( lv_obj_t *a_parent )
{
    lv_obj_t *column = ui_scroll_column( a_parent );

    lv_obj_t *server = ui_card( column );
    lv_obj_t *top = lv_obj_create( server );
    lv_obj_remove_style_all( top );
    lv_obj_set_size( top, LV_PCT( 100 ), 22 );
    lv_obj_remove_flag( top, LV_OBJ_FLAG_SCROLLABLE );
    lv_obj_t *name = ui_label( top, UI_FONT_TITLE, UI_COLOR_TEXT, "RFScoutWeb" );
    lv_obj_align( name, LV_ALIGN_LEFT_MID, 0, 0 );
    enrollment_pill = ui_pill( top, "", UI_COLOR_MUTED );
    lv_obj_align( enrollment_pill, LV_ALIGN_RIGHT_MID, 0, 0 );
    server_host = ui_label( server, UI_FONT_SMALL, UI_COLOR_BLUE, "" );
    ui_label_one_line( server_host );
    lv_obj_set_width( server_host, LV_PCT( 100 ) );
    fingerprint_label = ui_label( server, UI_FONT_SMALL, UI_COLOR_MUTED, "" );

    upload_message = ui_label( server, UI_FONT_BODY, UI_COLOR_TEXT, "" );
    lv_label_set_long_mode( upload_message, LV_LABEL_LONG_WRAP );
    lv_obj_set_width( upload_message, LV_PCT( 100 ) );
    upload_bar = lv_bar_create( server );
    lv_obj_set_size( upload_bar, LV_PCT( 100 ), 6 );
    lv_obj_set_style_bg_color( upload_bar, UI_COLOR_SURFACE_HI, 0 );
    lv_obj_set_style_bg_color( upload_bar, UI_COLOR_BLUE, LV_PART_INDICATOR );
    lv_bar_set_range( upload_bar, 0, 100 );
    upload_counts = ui_label( server, UI_FONT_SMALL, UI_COLOR_MUTED, "" );
    last_label = ui_label( server, UI_FONT_SMALL, UI_COLOR_MUTED, "" );

    upload_button = ui_button(
        column, LV_SYMBOL_UPLOAD, "Upload now", UI_BUTTON_PRIMARY, upload_clicked, NULL );
    lv_obj_set_width( upload_button, LV_PCT( 100 ) );

    lv_obj_t *homes = ui_card( column );
    lv_obj_t *home_top = lv_obj_create( homes );
    lv_obj_remove_style_all( home_top );
    lv_obj_set_size( home_top, LV_PCT( 100 ), 20 );
    lv_obj_remove_flag( home_top, LV_OBJ_FLAG_SCROLLABLE );
    lv_obj_t *home_title =
        ui_label( home_top, UI_FONT_TITLE, UI_COLOR_TEXT, LV_SYMBOL_HOME " Home" );
    lv_obj_align( home_title, LV_ALIGN_LEFT_MID, 0, 0 );
    home_summary = ui_label( home_top, UI_FONT_SMALL, UI_COLOR_MUTED, "" );
    lv_obj_align( home_summary, LV_ALIGN_RIGHT_MID, 0, 0 );
    home_list = lv_obj_create( homes );
    lv_obj_remove_style_all( home_list );
    lv_obj_set_size( home_list, LV_PCT( 100 ), LV_SIZE_CONTENT );
    lv_obj_set_flex_flow( home_list, LV_FLEX_FLOW_COLUMN );
    lv_obj_set_style_pad_row( home_list, 4, 0 );
    lv_obj_remove_flag( home_list, LV_OBJ_FLAG_SCROLLABLE );
    auto_switch = ui_switch_row(
        homes, "Upload at Home", "Join and sync when a Home is in range", auto_changed, NULL );
    floor_stepper = ui_stepper( homes, "Battery floor", floor_step, NULL );
    ui_focusable( floor_stepper );

    lv_obj_t *buttons = lv_obj_create( column );
    lv_obj_remove_style_all( buttons );
    lv_obj_set_size( buttons, LV_PCT( 100 ), LV_SIZE_CONTENT );
    lv_obj_set_flex_flow( buttons, LV_FLEX_FLOW_ROW );
    lv_obj_set_style_pad_column( buttons, 6, 0 );
    lv_obj_remove_flag( buttons, LV_OBJ_FLAG_SCROLLABLE );
    lv_obj_t *sources = ui_button(
        buttons, LV_SYMBOL_LIST, "What to send", UI_BUTTON_SECONDARY, sources_clicked, NULL );
    lv_obj_set_flex_grow( sources, 1 );
    lv_obj_t *server_button =
        ui_button( buttons, LV_SYMBOL_EDIT, "Server", UI_BUTTON_SECONDARY, server_clicked, NULL );
    lv_obj_set_flex_grow( server_button, 1 );
}

static void sync_refresh( void )
{
    upload_status_t status;
    upload_service_status( &status );
    char endpoint[ UPLOAD_ENDPOINT_MAX + 1U ];
    upload_service_endpoint( endpoint, sizeof( endpoint ) );
    const char *host = strstr( endpoint, "://" );
    ui_label_set( server_host, NULL != host ? host + 3 : endpoint );
    ui_pill_set( enrollment_pill,
                 upload_service_enrollment_text( status.enrollment ),
                 enrollment_color( status.enrollment ) );
    char fingerprint[ 24 ];
    upload_service_fingerprint( fingerprint, sizeof( fingerprint ) );
    ui_label_setf( fingerprint_label, "%s\nToken %s", upload_service_device_id(), fingerprint );

    ui_label_set( upload_message, status.message );
    ui_label_color( upload_message,
                    UPLOAD_STATE_FAILED == status.state       ? UI_COLOR_RED
                    : UPLOAD_STATE_RETRY_WAIT == status.state ? UI_COLOR_YELLOW
                    : UPLOAD_ENROLLMENT_APPROVED != status.enrollment &&
                            UPLOAD_STATE_DONE == status.state
                        ? UI_COLOR_YELLOW
                    : UPLOAD_STATE_DONE == status.state ? UI_COLOR_GREEN
                                                        : UI_COLOR_TEXT );
    const bool active = upload_service_active();
    if( active && UPLOAD_STATE_SENDING == status.state && 0U < status.files_pending )
    {
        lv_obj_remove_flag( upload_bar, LV_OBJ_FLAG_HIDDEN );
        const int32_t percent =
            (int32_t)( ( (uint64_t)status.files_sent * 100U + status.file_percent ) /
                       ( status.files_pending + status.files_sent > 0U
                             ? status.files_pending + status.files_sent
                             : 1U ) );
        lv_bar_set_value( upload_bar, percent, LV_ANIM_ON );
    }
    else if( active )
    {
        lv_obj_remove_flag( upload_bar, LV_OBJ_FLAG_HIDDEN );
        const int32_t sweep = (int32_t)( ( lv_tick_get() / 20U ) % 100U );
        lv_bar_set_value( upload_bar, sweep, LV_ANIM_OFF );
    }
    else
        lv_obj_add_flag( upload_bar, LV_OBJ_FLAG_HIDDEN );

    if( active || UPLOAD_STATE_DONE == status.state || UPLOAD_STATE_FAILED == status.state )
        ui_label_setf( upload_counts,
                       "%s%s%lu sent \xE2\x80\xA2 %lu new \xE2\x80\xA2 %lu/%lu captures",
                       '\0' != status.phase[ 0 ] ? status.phase : "",
                       '\0' != status.phase[ 0 ] ? " \xE2\x80\xA2 " : "",
                       (unsigned long)status.sent,
                       (unsigned long)status.accepted,
                       (unsigned long)status.files_sent,
                       (unsigned long)( status.files_sent + status.files_pending ) );
    else
        ui_label_set( upload_counts, "" );

    time_t now = 0;
    if( 0 < status.last_success_utc && time_service_get( &now ) && now >= status.last_success_utc )
    {
        char age[ 12 ];
        ui_format_age( (int64_t)( now - status.last_success_utc ), age, sizeof( age ) );
        ui_label_setf( last_label,
                       LV_SYMBOL_OK " Last sync %s ago \xE2\x80\xA2 %lu records",
                       age,
                       (unsigned long)status.last_sent );
    }
    else
        ui_label_set( last_label, "Never synced" );

    ui_button_set_text( upload_button,
                        active ? LV_SYMBOL_STOP : LV_SYMBOL_UPLOAD,
                        active ? "Stop upload" : "Upload now" );
    lv_obj_set_style_bg_color( upload_button, active ? UI_COLOR_SURFACE_HI : UI_COLOR_GREEN, 0 );
    lv_obj_set_style_text_color(
        upload_button, active ? UI_COLOR_TEXT : lv_color_hex( 0x06210F ), 0 );

    home_status_t home;
    home_service_status( &home );
    ui_label_set( home_summary, home.text );
    ui_label_color( home_summary, home.present ? UI_COLOR_PURPLE : UI_COLOR_MUTED );
    if( shown_home_count != home_service_count() ||
        shown_home_present != ( home.present ? home.index : -1 ) )
        rebuild_homes();
    home_settings_t settings;
    home_service_settings( &settings );
    ui_switch_set( auto_switch, settings.auto_upload );
    char floor[ 12 ];
    if( 0U == settings.battery_floor )
        snprintf( floor, sizeof( floor ), "Off" );
    else
        snprintf( floor, sizeof( floor ), "%u%%", (unsigned)settings.battery_floor );
    ui_stepper_set_value( floor_stepper, floor );
}

const ui_view_t ui_view_sync = {
    .name = "Sync",
    .symbol = LV_SYMBOL_UPLOAD,
    .create = sync_create,
    .refresh = sync_refresh,
};
