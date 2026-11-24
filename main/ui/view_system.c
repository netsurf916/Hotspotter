/**
    view_system.c : System view, updates and settings pages
    Description: Device, power, GPS and encrypted storage status; display and Nearby-list
                 settings; firmware updates (stable check, build browser and install); touch
                 calibration.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "lvgl_port.h"
#include "ui_model.h"
#include "ui_theme.h"
#include "ui_views.h"

#include "firmware_identity.h"
#include "services/characterization/characterization_service.h"
#include "services/connectivity/connectivity_service.h"
#include "services/display/display_idle.h"
#include "services/gps/gps.h"
#include "services/input/gesture.h"
#include "services/input/touch.h"
#include "services/power/battery.h"
#include "services/storage/storage.h"
#include "services/time/time_service.h"
#include "services/update/update_service.h"
#include "services/characterization/characterization_history.h"
#include "services/profile/profile_service.h"

#include "services/storage/log_writer.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"

#include <stdio.h>
#include <string.h>

static lv_obj_t *device_version;
static lv_obj_t *device_uptime;
static lv_obj_t *battery_value;
static lv_obj_t *battery_bar;
static lv_obj_t *gps_value;
static lv_obj_t *gps_detail;
static lv_obj_t *time_value;
static lv_obj_t *sd_pill;
static lv_obj_t *sd_detail;
static lv_obj_t *sd_bar;
static lv_obj_t *update_value;
static int64_t storage_checked_us;

static void open_updates( lv_event_t *a_event );
static void open_display( lv_event_t *a_event );
static void open_saved( lv_event_t *a_event );
static void open_checking( lv_event_t *a_event );
static void open_erase( lv_event_t *a_event );

static void calibrate_clicked( lv_event_t *a_event )
{
    (void)a_event;
    if( characterization_service_busy() )
    {
        ui_toast( "Wait for the current check to finish", UI_COLOR_YELLOW );
        return;
    }
    /* Calibration waits for taps on this task; keep the loop watchdog out of it. */
    (void)esp_task_wdt_delete( NULL );
    (void)touch_recalibrate();
    (void)esp_task_wdt_add( NULL );
    gesture_discard_pending();
    lvgl_port_invalidate();
}

static lv_obj_t *
card_header( lv_obj_t *a_card, const char *a_symbol, const char *a_title, lv_obj_t **a_value )
{
    lv_obj_t *top = lv_obj_create( a_card );
    lv_obj_remove_style_all( top );
    lv_obj_set_size( top, LV_PCT( 100 ), 20 );
    lv_obj_remove_flag( top, LV_OBJ_FLAG_SCROLLABLE );
    lv_obj_t *title = ui_label( top, UI_FONT_BODY, UI_COLOR_TEXT, "" );
    ui_label_setf( title, "%s  %s", a_symbol, a_title );
    lv_obj_align( title, LV_ALIGN_LEFT_MID, 0, 0 );
    if( NULL != a_value )
    {
        *a_value = ui_label( top, UI_FONT_BODY, UI_COLOR_TEXT, "" );
        lv_obj_align( *a_value, LV_ALIGN_RIGHT_MID, 0, 0 );
    }
    return top;
}

static void system_create( lv_obj_t *a_parent )
{
    lv_obj_t *column = ui_scroll_column( a_parent );

    lv_obj_t *device = ui_card( column );
    lv_obj_t *top = lv_obj_create( device );
    lv_obj_remove_style_all( top );
    lv_obj_set_size( top, LV_PCT( 100 ), 26 );
    lv_obj_remove_flag( top, LV_OBJ_FLAG_SCROLLABLE );
    lv_obj_t *name = ui_label( top, UI_FONT_LARGE, UI_COLOR_GREEN, "Hotspotter" );
    lv_obj_align( name, LV_ALIGN_LEFT_MID, 0, 0 );
    device_version = ui_label( top, UI_FONT_SMALL, UI_COLOR_MUTED, firmware_identity()->version );
    lv_obj_align( device_version, LV_ALIGN_RIGHT_MID, 0, 0 );
    device_uptime = ui_label( device, UI_FONT_SMALL, UI_COLOR_MUTED, "" );

    lv_obj_t *power = ui_card( column );
    card_header( power, LV_SYMBOL_CHARGE, "Battery", &battery_value );
    battery_bar = lv_bar_create( power );
    lv_obj_set_size( battery_bar, LV_PCT( 100 ), 6 );
    lv_bar_set_range( battery_bar, 0, 100 );
    lv_obj_set_style_bg_color( battery_bar, UI_COLOR_SURFACE_HI, 0 );

    lv_obj_t *gps = ui_card( column );
    card_header( gps, LV_SYMBOL_GPS, "GPS", &gps_value );
    gps_detail = ui_label( gps, UI_FONT_SMALL, UI_COLOR_MUTED, "" );
    time_value = ui_label( gps, UI_FONT_SMALL, UI_COLOR_MUTED, "" );

    lv_obj_t *storage = ui_card( column );
    lv_obj_t *storage_top = card_header( storage, LV_SYMBOL_SD_CARD, "SD card", NULL );
    sd_pill = ui_pill( storage_top, "", UI_COLOR_DIM );
    lv_obj_align( sd_pill, LV_ALIGN_RIGHT_MID, 0, 0 );
    sd_bar = lv_bar_create( storage );
    lv_obj_set_size( sd_bar, LV_PCT( 100 ), 6 );
    lv_bar_set_range( sd_bar, 0, 1000 );
    lv_obj_set_style_bg_color( sd_bar, UI_COLOR_SURFACE_HI, 0 );
    lv_obj_set_style_bg_color( sd_bar, UI_COLOR_BLUE, LV_PART_INDICATOR );
    sd_detail = ui_label( storage, UI_FONT_SMALL, UI_COLOR_MUTED, "" );
    lv_label_set_long_mode( sd_detail, LV_LABEL_LONG_WRAP );
    lv_obj_set_width( sd_detail, LV_PCT( 100 ) );

    lv_obj_t *updates = ui_button(
        column, LV_SYMBOL_DOWNLOAD, "Firmware updates", UI_BUTTON_SECONDARY, open_updates, NULL );
    lv_obj_set_width( updates, LV_PCT( 100 ) );
    update_value = ui_label( updates, UI_FONT_SMALL, UI_COLOR_YELLOW, "" );
    lv_obj_align( update_value, LV_ALIGN_RIGHT_MID, 0, 0 );
    lv_obj_t *saved = ui_button(
        column, LV_SYMBOL_EDIT, "Saved passwords", UI_BUTTON_SECONDARY, open_saved, NULL );
    lv_obj_set_width( saved, LV_PCT( 100 ) );
    lv_obj_t *checking = ui_button(
        column, LV_SYMBOL_REFRESH, "Checking & history", UI_BUTTON_SECONDARY, open_checking, NULL );
    lv_obj_set_width( checking, LV_PCT( 100 ) );
    lv_obj_t *display = ui_button(
        column, LV_SYMBOL_IMAGE, "Display & lists", UI_BUTTON_SECONDARY, open_display, NULL );
    lv_obj_set_width( display, LV_PCT( 100 ) );
    lv_obj_t *calibrate = ui_button( column,
                                     LV_SYMBOL_SETTINGS,
                                     "Calibrate touch",
                                     UI_BUTTON_SECONDARY,
                                     calibrate_clicked,
                                     NULL );
    lv_obj_set_width( calibrate, LV_PCT( 100 ) );
    lv_obj_t *erase =
        ui_button( column, LV_SYMBOL_TRASH, "Erase SD card", UI_BUTTON_DANGER, open_erase, NULL );
    lv_obj_set_width( erase, LV_PCT( 100 ) );
    lv_obj_t *hint = ui_label( column,
                               UI_FONT_SMALL,
                               UI_COLOR_DIM,
                               "Hold the trackball 2 s to lock input. Keys 1-5 switch views; "
                               "trackball left/right too." );
    lv_label_set_long_mode( hint, LV_LABEL_LONG_WRAP );
    lv_obj_set_width( hint, LV_PCT( 100 ) );
}

static void system_refresh( void )
{
    const int64_t uptime_s = esp_timer_get_time() / 1000000LL;
    ui_label_setf( device_uptime,
                   "Up %lldh %02lldm \xE2\x80\xA2 RAM %u KB \xE2\x80\xA2 PSRAM %u KB free",
                   (long long)( uptime_s / 3600 ),
                   (long long)( ( uptime_s / 60 ) % 60 ),
                   (unsigned)( heap_caps_get_free_size( MALLOC_CAP_INTERNAL ) / 1024U ),
                   (unsigned)( heap_caps_get_free_size( MALLOC_CAP_SPIRAM ) / 1024U ) );

    battery_status_t battery = { 0 };
    if( battery_get_status( &battery ) && battery.available )
    {
        ui_label_setf( battery_value, "%u%%  %u mV", battery.percentage, battery.voltage_mv );
        lv_bar_set_value( battery_bar, battery.percentage, LV_ANIM_OFF );
        lv_obj_set_style_bg_color( battery_bar,
                                   battery.percentage <= 15U   ? UI_COLOR_RED
                                   : battery.percentage <= 30U ? UI_COLOR_YELLOW
                                                               : UI_COLOR_GREEN,
                                   LV_PART_INDICATOR );
    }
    else
        ui_label_set( battery_value, "-" );

    gps_snapshot_t gps = { 0 };
    if( gps_snapshot_get( &gps ) && gps.available )
    {
        if( gps.location_valid )
        {
            ui_label_setf( gps_value, "%u sats", gps.satellites );
            ui_label_color( gps_value, UI_COLOR_GREEN );
            ui_label_setf( gps_detail,
                           "%.6f, %.6f \xE2\x80\xA2 %.0f m \xE2\x80\xA2 %.1f km/h",
                           gps.latitude_deg,
                           gps.longitude_deg,
                           (double)gps.altitude_m,
                           (double)gps.speed_mps * 3.6 );
        }
        else
        {
            ui_label_setf( gps_value, "No fix (%u)", gps.satellites );
            ui_label_color( gps_value, UI_COLOR_YELLOW );
            ui_label_set( gps_detail, "Receiver present, waiting for a position" );
        }
    }
    else
    {
        ui_label_set( gps_value, "Absent" );
        ui_label_color( gps_value, UI_COLOR_DIM );
        ui_label_set( gps_detail, "No NMEA from the receiver" );
    }
    static const char *const sources[] = { "not set", "GPS", "network", "manual" };
    time_t now = 0;
    char iso[ 32 ] = "";
    if( time_service_get( &now ) )
        (void)time_service_format_iso8601_utc( now, iso, sizeof( iso ) );
    const time_source_t source = time_service_source();
    ui_label_setf( time_value,
                   "Clock %s (%s)",
                   '\0' != iso[ 0 ] ? iso : "unset",
                   (unsigned)source < 4U ? sources[ source ] : "?" );

    const int64_t now_us = esp_timer_get_time();
    if( now_us - storage_checked_us >= 3000000LL || 0 == storage_checked_us )
    {
        storage_checked_us = now_us;
        uint64_t total = 0U;
        uint64_t free = 0U;
        if( storage_is_available() && ESP_OK == storage_get_capacity( &total, &free ) &&
            0U < total )
        {
            ui_pill_set( sd_pill,
                         storage_is_encrypted() ? "AES-256 encrypted" : "Not encrypted",
                         storage_is_encrypted() ? UI_COLOR_GREEN : UI_COLOR_YELLOW );
            char used_text[ 16 ];
            char total_text[ 16 ];
            ui_format_bytes( total - free, used_text, sizeof( used_text ) );
            ui_format_bytes( total, total_text, sizeof( total_text ) );
            ui_label_setf( sd_detail,
                           "%s of %s used. Data is unreadable without this device's key.",
                           used_text,
                           total_text );
            lv_bar_set_value(
                sd_bar, (int32_t)( ( total - free ) * 1000ULL / total ), LV_ANIM_OFF );
            lv_obj_remove_flag( sd_bar, LV_OBJ_FLAG_HIDDEN );
        }
        else
        {
            ui_pill_set( sd_pill, "No card", UI_COLOR_DIM );
            ui_label_set( sd_detail, storage_status_text() );
            lv_obj_add_flag( sd_bar, LV_OBJ_FLAG_HIDDEN );
        }
    }

    update_status_t update;
    update_service_status( &update );
    ui_label_set( update_value,
                  UPDATE_STATE_AVAILABLE == update.state ? update.available_version : "" );
}

const ui_view_t ui_view_system = {
    .name = "System",
    .symbol = LV_SYMBOL_SETTINGS,
    .create = system_create,
    .refresh = system_refresh,
};

/* ---------- updates ---------- */

static lv_obj_t *update_state;
static lv_obj_t *update_detail;
static lv_obj_t *update_bar;
static lv_obj_t *check_button;
static lv_obj_t *install_button;
static lv_obj_t *builds_button;
static bool builds_after_check;

static const char *update_state_text( update_state_t a_state )
{
    switch( a_state )
    {
        case UPDATE_STATE_WAITING_FOR_NETWORK:
            return "Finding a network";
        case UPDATE_STATE_CHECKING:
            return "Checking";
        case UPDATE_STATE_CURRENT:
            return "Up to date";
        case UPDATE_STATE_AVAILABLE:
            return "Update available";
        case UPDATE_STATE_SIGNATURE:
            return "Checking signature";
        case UPDATE_STATE_DOWNLOADING:
            return "Downloading";
        case UPDATE_STATE_VERIFYING:
            return "Verifying";
        case UPDATE_STATE_VALIDATED:
            return "Verified - restarting";
        case UPDATE_STATE_REBOOTING:
            return "Restarting";
        case UPDATE_STATE_FAILED:
            return "Update failed";
        case UPDATE_STATE_IDLE:
        default:
            return "Not checked";
    }
}

static bool update_busy( update_state_t a_state )
{
    return UPDATE_STATE_WAITING_FOR_NETWORK == a_state || UPDATE_STATE_CHECKING == a_state ||
           UPDATE_STATE_SIGNATURE == a_state || UPDATE_STATE_DOWNLOADING == a_state ||
           UPDATE_STATE_VERIFYING == a_state || UPDATE_STATE_VALIDATED == a_state ||
           UPDATE_STATE_REBOOTING == a_state;
}

static void open_builds( void );

static void updates_refresh( void *a_context )
{
    (void)a_context;
    update_status_t update;
    update_service_status( &update );
    const bool busy = update_busy( update.state );
    ui_pill_set( update_state,
                 update_state_text( update.state ),
                 UPDATE_STATE_AVAILABLE == update.state ? UI_COLOR_YELLOW
                 : UPDATE_STATE_FAILED == update.state  ? UI_COLOR_RED
                 : busy                                 ? UI_COLOR_BLUE
                                                        : UI_COLOR_GREEN );
    if( UPDATE_STATE_AVAILABLE == update.state )
        ui_label_setf( update_detail,
                       update.available_signed ? "%s is ready to install"
                                               : "%s is not signed and cannot be installed",
                       update.available_version );
    else if( UPDATE_STATE_DOWNLOADING == update.state && 0U < update.expected_bytes )
        ui_label_setf( update_detail,
                       "%lu of %lu KB",
                       (unsigned long)( update.bytes_downloaded / 1024U ),
                       (unsigned long)( update.expected_bytes / 1024U ) );
    else if( UPDATE_STATE_SIGNATURE == update.state )
        ui_label_set( update_detail, "Verifying the build with the release key" );
    else if( UPDATE_STATE_FAILED == update.state && UPDATE_SIGNATURE_INVALID == update.signature )
        ui_label_set( update_detail, "Signature check failed" );
    else if( UPDATE_STATE_FAILED == update.state && UPDATE_SIGNATURE_MISMATCH == update.signature )
        ui_label_set( update_detail, "Signed data does not match" );
    else if( UPDATE_STATE_FAILED == update.state )
        ui_label_set( update_detail, esp_err_to_name( update.error ) );
    else if( UPDATE_STATE_WAITING_FOR_NETWORK == update.state )
        ui_label_set( update_detail, "Uses the best verified network in range" );
    else
        ui_label_setf( update_detail, "Running %s", update.current_version );

    if( UPDATE_STATE_DOWNLOADING == update.state && 0U < update.expected_bytes )
    {
        lv_obj_remove_flag( update_bar, LV_OBJ_FLAG_HIDDEN );
        lv_bar_set_value(
            update_bar,
            (int32_t)( (uint64_t)update.bytes_downloaded * 100U / update.expected_bytes ),
            LV_ANIM_ON );
    }
    else
        lv_obj_add_flag( update_bar, LV_OBJ_FLAG_HIDDEN );
    ui_set_enabled( check_button, !busy );
    ui_set_enabled( install_button,
                    !busy && UPDATE_STATE_AVAILABLE == update.state && update.available_signed );
    ui_set_enabled( builds_button, !busy );

    if( builds_after_check && update.catalog_ready && !busy )
    {
        builds_after_check = false;
        open_builds();
    }
    else if( builds_after_check && UPDATE_STATE_FAILED == update.state )
        builds_after_check = false;
}

static void check_clicked( lv_event_t *a_event )
{
    (void)a_event;
    builds_after_check = false;
    if( ESP_OK != update_service_check() )
        ui_toast( "Check could not start", UI_COLOR_RED );
}

static void install_clicked( lv_event_t *a_event )
{
    (void)a_event;
    const esp_err_t result = update_service_install_available();
    if( ESP_ERR_NOT_SUPPORTED == result )
        ui_toast( "Build is not signed", UI_COLOR_RED );
    else if( ESP_OK != result )
        ui_toast( "Install could not start", UI_COLOR_RED );
}

static void build_install_clicked( lv_event_t *a_event )
{
    const size_t index = (size_t)(uintptr_t)lv_event_get_user_data( a_event );
    const esp_err_t result = update_service_install_build( index );
    if( ESP_OK == result )
    {
        ui_page_pop();
        ui_toast( "Installing build", UI_COLOR_BLUE );
    }
    else if( ESP_ERR_NOT_SUPPORTED == result )
        ui_toast( "Build is not signed", UI_COLOR_RED );
    else
        ui_toast( "Install could not start", UI_COLOR_RED );
}

static void build_source( const update_build_info_t *a_build, char *a_out, size_t a_capacity )
{
    if( UPDATE_BUILD_MAIN == a_build->kind )
        snprintf( a_out, a_capacity, "main" );
    else if( UPDATE_BUILD_PULL_REQUEST == a_build->kind )
        snprintf( a_out, a_capacity, "PR #%ld", (long)a_build->pull_request );
    else if( a_build->draft )
        snprintf( a_out, a_capacity, "draft" );
    else if( a_build->prerelease )
        snprintf( a_out, a_capacity, "prerelease" );
    else
        snprintf( a_out, a_capacity, "release" );
}

static void build_clicked( lv_event_t *a_event )
{
    const size_t index = (size_t)(uintptr_t)lv_event_get_user_data( a_event );
    update_build_info_t build;
    if( !update_service_build_at( index, &build ) )
        return;
    lv_obj_t *body = ui_page_push( build.version, NULL, NULL );
    if( NULL == body )
        return;
    lv_obj_t *card = ui_card( body );
    char source[ 20 ];
    build_source( &build, source, sizeof( source ) );
    ui_label_set( ui_kv_row( card, "Source" ), source );
    ui_label_set( ui_kv_row( card, "Version" ), build.version );
    lv_obj_t *label = ui_label( card, UI_FONT_SMALL, UI_COLOR_TEXT, build.label );
    lv_label_set_long_mode( label, LV_LABEL_LONG_WRAP );
    lv_obj_set_width( label, LV_PCT( 100 ) );
    char commit[ 16 ];
    snprintf( commit, sizeof( commit ), "%.12s", build.commit );
    ui_label_set( ui_kv_row( card, "Commit" ), commit );
    lv_obj_t *signature = ui_kv_row( card, "Signature" );
    ui_label_set( signature, build.signed_build ? "Signed build" : "Not signed: cannot install" );
    lv_obj_set_style_text_color( signature, build.signed_build ? UI_COLOR_GREEN : UI_COLOR_RED, 0 );
    lv_obj_t *install = ui_button( body,
                                   LV_SYMBOL_DOWNLOAD,
                                   "Install this build",
                                   UI_BUTTON_PRIMARY,
                                   build_install_clicked,
                                   (void *)(uintptr_t)index );
    lv_obj_set_width( install, LV_PCT( 100 ) );
    ui_set_enabled( install, build.signed_build );
}

static void open_builds( void )
{
    lv_obj_t *body = ui_page_push( "Builds", NULL, NULL );
    if( NULL == body )
        return;
    const size_t count = update_service_build_count();
    for( size_t index = 0U; index < count; ++index )
    {
        update_build_info_t build;
        if( !update_service_build_at( index, &build ) )
            continue;
        char source[ 20 ];
        build_source( &build, source, sizeof( source ) );
        lv_obj_t *row = ui_button( body,
                                   NULL,
                                   build.version,
                                   UI_BUTTON_SECONDARY,
                                   build_clicked,
                                   (void *)(uintptr_t)index );
        lv_obj_set_width( row, LV_PCT( 100 ) );
        lv_obj_t *label = lv_obj_get_child( row, 0 );
        lv_obj_align( label, LV_ALIGN_LEFT_MID, 0, 0 );
        lv_obj_t *tag = ui_label( row, UI_FONT_SMALL, UI_COLOR_YELLOW, source );
        lv_obj_align( tag, LV_ALIGN_RIGHT_MID, 0, 0 );
    }
    if( 0U == count )
        ui_label( body, UI_FONT_BODY, UI_COLOR_MUTED, "No compatible builds in the catalog." );
}

static void builds_clicked( lv_event_t *a_event )
{
    (void)a_event;
    update_status_t update;
    update_service_status( &update );
    if( update.catalog_ready )
    {
        open_builds();
        return;
    }
    builds_after_check = true;
    if( ESP_OK != update_service_check() )
    {
        builds_after_check = false;
        ui_toast( "Catalog could not be fetched", UI_COLOR_RED );
    }
}

/* Leaving the page abandons a check still looking for a network; downloads keep going. */
static void updates_closed( void *a_context )
{
    (void)a_context;
    builds_after_check = false;
    update_status_t update;
    update_service_status( &update );
    if( UPDATE_STATE_WAITING_FOR_NETWORK == update.state || UPDATE_STATE_CHECKING == update.state )
        (void)update_service_cancel();
}

static void open_updates( lv_event_t *a_event )
{
    (void)a_event;
    builds_after_check = false;
    lv_obj_t *body = ui_page_push( "Firmware updates", updates_refresh, NULL );
    if( NULL == body )
        return;
    ui_page_on_close( updates_closed );
    lv_obj_t *card = ui_card( body );
    update_state = ui_pill( card, "", UI_COLOR_MUTED );
    update_detail = ui_label( card, UI_FONT_BODY, UI_COLOR_TEXT, "" );
    lv_label_set_long_mode( update_detail, LV_LABEL_LONG_WRAP );
    lv_obj_set_width( update_detail, LV_PCT( 100 ) );
    update_bar = lv_bar_create( card );
    lv_obj_set_size( update_bar, LV_PCT( 100 ), 6 );
    lv_bar_set_range( update_bar, 0, 100 );
    lv_obj_set_style_bg_color( update_bar, UI_COLOR_SURFACE_HI, 0 );
    lv_obj_set_style_bg_color( update_bar, UI_COLOR_BLUE, LV_PART_INDICATOR );
    check_button = ui_button(
        body, LV_SYMBOL_REFRESH, "Check for update", UI_BUTTON_SECONDARY, check_clicked, NULL );
    lv_obj_set_width( check_button, LV_PCT( 100 ) );
    install_button = ui_button(
        body, LV_SYMBOL_DOWNLOAD, "Install update", UI_BUTTON_PRIMARY, install_clicked, NULL );
    lv_obj_set_width( install_button, LV_PCT( 100 ) );
    builds_button = ui_button(
        body, LV_SYMBOL_LIST, "Browse builds", UI_BUTTON_SECONDARY, builds_clicked, NULL );
    lv_obj_set_width( builds_button, LV_PCT( 100 ) );
    lv_obj_t *note =
        ui_label( body,
                  UI_FONT_SMALL,
                  UI_COLOR_MUTED,
                  "Images are verified by size and SHA-256 and read back from flash before "
                  "the new slot boots; a failed start rolls back." );
    lv_label_set_long_mode( note, LV_LABEL_LONG_WRAP );
    lv_obj_set_width( note, LV_PCT( 100 ) );
    updates_refresh( NULL );
}

/* ---------- display & lists ---------- */

static lv_obj_t *brightness_stepper;
static lv_obj_t *dim_stepper;
static lv_obj_t *off_stepper;
static lv_obj_t *age_stepper;
static lv_obj_t *distance_stepper;

static uint16_t
step_option( uint16_t a_value, const uint16_t *a_options, size_t a_count, int a_direction )
{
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

static void format_timeout( uint16_t a_seconds, char *a_out, size_t a_capacity )
{
    if( 0U == a_seconds )
        snprintf( a_out, a_capacity, "Never" );
    else if( a_seconds < 60U || 0U != a_seconds % 60U )
        snprintf( a_out, a_capacity, "%us", a_seconds );
    else
        snprintf( a_out, a_capacity, "%um", a_seconds / 60U );
}

static void display_refresh( void *a_context )
{
    (void)a_context;
    display_idle_policy_t policy;
    display_idle_get_policy( &policy );
    char text[ 16 ];
    snprintf( text, sizeof( text ), "%u%%", policy.brightness_percent );
    ui_stepper_set_value( brightness_stepper, text );
    format_timeout( policy.dim_timeout_seconds, text, sizeof( text ) );
    ui_stepper_set_value( dim_stepper, text );
    format_timeout( policy.off_timeout_seconds, text, sizeof( text ) );
    ui_stepper_set_value( off_stepper, text );
    live_settings_t live;
    live_model_settings( &live );
    format_timeout( live.retention_seconds, text, sizeof( text ) );
    ui_stepper_set_value( age_stepper, text );
    snprintf( text, sizeof( text ), "%u m", live.retention_distance_m );
    ui_stepper_set_value( distance_stepper, text );
}

static void display_step( lv_obj_t *a_stepper, int a_direction, void *a_context )
{
    (void)a_context;
    static const uint16_t dim_options[] = { 0U, 15U, 30U, 60U, 120U, 300U };
    static const uint16_t off_options[] = { 0U, 30U, 60U, 120U, 300U, 600U };
    display_idle_policy_t policy;
    display_idle_get_policy( &policy );
    if( a_stepper == brightness_stepper )
    {
        int brightness = (int)policy.brightness_percent + a_direction * 10;
        policy.brightness_percent =
            (uint8_t)( brightness < 10 ? 10 : ( brightness > 100 ? 100 : brightness ) );
    }
    else if( a_stepper == dim_stepper )
    {
        const uint16_t candidate =
            step_option( policy.dim_timeout_seconds, dim_options, 6U, a_direction );
        if( 0U == candidate || 0U == policy.off_timeout_seconds ||
            candidate < policy.off_timeout_seconds )
            policy.dim_timeout_seconds = candidate;
    }
    else if( a_stepper == off_stepper )
    {
        const uint16_t candidate =
            step_option( policy.off_timeout_seconds, off_options, 6U, a_direction );
        if( 0U == candidate || 0U == policy.dim_timeout_seconds ||
            policy.dim_timeout_seconds < candidate )
            policy.off_timeout_seconds = candidate;
    }
    (void)display_idle_set_policy( &policy );
    display_refresh( NULL );
}

static void list_step( lv_obj_t *a_stepper, int a_direction, void *a_context )
{
    (void)a_context;
    static const uint16_t age_options[] = { 30U, 60U, 90U, 120U, 300U, 600U };
    static const uint16_t distance_options[] = { 50U, 100U, 150U, 250U, 500U, 1000U };
    live_settings_t live;
    live_model_settings( &live );
    if( a_stepper == age_stepper )
        live.retention_seconds =
            step_option( live.retention_seconds, age_options, 6U, a_direction );
    else
        live.retention_distance_m =
            step_option( live.retention_distance_m, distance_options, 6U, a_direction );
    live_model_set_settings( &live );
    display_refresh( NULL );
}

static void open_display( lv_event_t *a_event )
{
    (void)a_event;
    lv_obj_t *body = ui_page_push( "Display & lists", display_refresh, NULL );
    if( NULL == body )
        return;
    ui_section( body, "DISPLAY" );
    lv_obj_t *display = ui_card( body );
    brightness_stepper = ui_stepper( display, "Brightness", display_step, NULL );
    ui_focusable( brightness_stepper );
    dim_stepper = ui_stepper( display, "Dim after", display_step, NULL );
    ui_focusable( dim_stepper );
    off_stepper = ui_stepper( display, "Screen off", display_step, NULL );
    ui_focusable( off_stepper );
    ui_section( body, "NEARBY LIST" );
    lv_obj_t *lists = ui_card( body );
    age_stepper = ui_stepper( lists, "Keep unseen", list_step, NULL );
    ui_focusable( age_stepper );
    distance_stepper = ui_stepper( lists, "...within", list_step, NULL );
    ui_focusable( distance_stepper );
    lv_obj_t *note = ui_label(
        lists,
        UI_FONT_SMALL,
        UI_COLOR_MUTED,
        "Networks no longer heard stay listed this long, unless you moved farther away." );
    lv_label_set_long_mode( note, LV_LABEL_LONG_WRAP );
    lv_obj_set_width( note, LV_PCT( 100 ) );
    display_refresh( NULL );
}

/* ---------- erase ---------- */

static void erase_confirmed( lv_event_t *a_event )
{
    (void)a_event;
    /* Every SD writer holds state about the old volume; erase, then start clean. */
    (void)log_writer_shutdown( 2000U );
    (void)esp_task_wdt_delete( NULL );
    const esp_err_t result = storage_erase_card();
    ESP_LOGW( "system", "SD erase: %s; restarting", esp_err_to_name( result ) );
    esp_restart();
}

static void open_erase( lv_event_t *a_event )
{
    (void)a_event;
    lv_obj_t *body = ui_page_push( "Erase SD card?", NULL, NULL );
    if( NULL == body )
        return;
    lv_obj_t *card = ui_card( body );
    /* Focus starts on the warning, so a stray click can never confirm. */
    ui_focusable( card );
    lv_obj_t *text =
        ui_label( card,
                  UI_FONT_BODY,
                  UI_COLOR_TEXT,
                  "Everything on the card is destroyed: verified hotspots, captures, tracks and "
                  "logs not yet uploaded. The card is formatted with a new encryption key. "
                  "Saved passwords and settings stay on the device." );
    lv_label_set_long_mode( text, LV_LABEL_LONG_WRAP );
    lv_obj_set_width( text, LV_PCT( 100 ) );
    lv_obj_t *button = ui_button(
        body, LV_SYMBOL_TRASH, "Erase and re-key", UI_BUTTON_DANGER, erase_confirmed, NULL );
    lv_obj_set_width( button, LV_PCT( 100 ) );
}

/* ---------- saved passwords ---------- */

#define SAVED_ROW_MAX 32U

static char saved_ids[ SAVED_ROW_MAX ][ HOTSPOTTER_PROFILE_ID_MAX_LENGTH + 1U ];
static char saved_profile_id[ HOTSPOTTER_PROFILE_ID_MAX_LENGTH + 1U ];
static lv_obj_t *saved_password_label;
static bool saved_password_shown;

/* Number among profiles that share the SSID ("#2"), or 0 when it is the only one. */
static unsigned saved_number( const hotspotter_network_profile_t *a_profile, unsigned *a_total )
{
    unsigned number = 0U;
    unsigned total = 0U;
    for( size_t index = 0U; index < profile_service_count(); ++index )
    {
        const hotspotter_network_profile_t *other = profile_service_at( index );
        if( 0 != strcmp( other->ssid, a_profile->ssid ) )
            continue;
        ++total;
        if( other == a_profile )
            number = total;
    }
    if( NULL != a_total )
        *a_total = total;
    return total > 1U ? number : 0U;
}

static void saved_show_password( void )
{
    const hotspotter_network_profile_t *profile = profile_service_get( saved_profile_id );
    if( NULL == profile || NULL == saved_password_label )
        return;
    if( saved_password_shown )
        ui_label_set( saved_password_label, profile->password );
    else
    {
        char masked[ HOTSPOTTER_PROFILE_PASSWORD_MAX_LENGTH + 1U ];
        const size_t length = strnlen( profile->password, sizeof( masked ) - 1U );
        memset( masked, '*', length );
        masked[ length ] = '\0';
        ui_label_set( saved_password_label, masked );
    }
}

static void saved_toggle_clicked( lv_event_t *a_event )
{
    saved_password_shown = !saved_password_shown;
    ui_button_set_text( lv_event_get_target_obj( a_event ),
                        saved_password_shown ? LV_SYMBOL_EYE_CLOSE : LV_SYMBOL_EYE_OPEN,
                        saved_password_shown ? "Hide" : "Show" );
    saved_show_password();
}

static void saved_password_edited( const char *a_text, void *a_context )
{
    (void)a_context;
    if( '\0' == a_text[ 0 ] )
    {
        ui_toast( "Empty password not saved; use Forget", UI_COLOR_MUTED );
        return;
    }
    const esp_err_t result = profile_service_set_password( saved_profile_id, a_text );
    if( ESP_OK == result )
        characterization_service_profiles_changed();
    ui_toast( ESP_OK == result ? "Password changed" : "Could not save the password",
              ESP_OK == result ? UI_COLOR_GREEN : UI_COLOR_RED );
    saved_show_password();
}

static void saved_edit_clicked( lv_event_t *a_event )
{
    (void)a_event;
    const hotspotter_network_profile_t *profile = profile_service_get( saved_profile_id );
    if( NULL == profile )
        return;
    ui_open_text_page( profile->ssid,
                       "Edit the password. The access points it has joined are kept.",
                       profile->password,
                       true,
                       HOTSPOTTER_PROFILE_PASSWORD_MAX_LENGTH,
                       saved_password_edited,
                       NULL );
}

static void open_saved( lv_event_t *a_event );

static void saved_forget_clicked( lv_event_t *a_event )
{
    (void)a_event;
    const esp_err_t result = profile_service_remove( saved_profile_id );
    if( ESP_OK == result )
        characterization_service_profiles_changed();
    ui_toast( ESP_OK == result ? "Password forgotten" : "Could not forget the password",
              ESP_OK == result ? UI_COLOR_MUTED : UI_COLOR_RED );
    /* Close the profile; the list behind it redraws on its next refresh. */
    ui_page_pop();
}

static void saved_profile_clicked( lv_event_t *a_event )
{
    const size_t index = (size_t)(uintptr_t)lv_event_get_user_data( a_event );
    const hotspotter_network_profile_t *profile =
        index < SAVED_ROW_MAX ? profile_service_get( saved_ids[ index ] ) : NULL;
    if( NULL == profile )
        return;
    snprintf( saved_profile_id, sizeof( saved_profile_id ), "%s", profile->id );
    saved_password_shown = false;
    lv_obj_t *body = ui_page_push( profile->ssid, NULL, NULL );
    if( NULL == body )
        return;
    lv_obj_t *card = ui_card( body );
    const unsigned number = saved_number( profile, NULL );
    if( 0U != number )
        ui_label_setf( ui_kv_row( card, "Profile" ), "%s #%u", profile->ssid, number );
    ui_label_setf( ui_kv_row( card, "Security" ),
                   "%s%s",
                   profile_service_security_label( profile->min_security ),
                   PROFILE_SECURITY_WEP == profile->min_security ? " only" : " or stronger" );
    ui_label_setf(
        ui_kv_row( card, "Access points" ), "%u learned", (unsigned)profile->bssid_count );
    saved_password_label = ui_kv_row( card, "Password" );
    saved_show_password();
    for( size_t bssid = 0U; bssid < profile->bssid_count; ++bssid )
    {
        char text[ 20 ];
        ui_format_mac( profile->bssids[ bssid ], text, sizeof( text ) );
        ui_label( card, UI_FONT_SMALL, UI_COLOR_MUTED, text );
    }
    lv_obj_t *actions = lv_obj_create( body );
    lv_obj_remove_style_all( actions );
    lv_obj_set_size( actions, LV_PCT( 100 ), LV_SIZE_CONTENT );
    lv_obj_set_flex_flow( actions, LV_FLEX_FLOW_ROW );
    lv_obj_set_style_pad_column( actions, 6, 0 );
    lv_obj_remove_flag( actions, LV_OBJ_FLAG_SCROLLABLE );
    lv_obj_t *show = ui_button(
        actions, LV_SYMBOL_EYE_OPEN, "Show", UI_BUTTON_SECONDARY, saved_toggle_clicked, NULL );
    lv_obj_set_flex_grow( show, 1 );
    lv_obj_t *edit =
        ui_button( actions, LV_SYMBOL_EDIT, "Edit", UI_BUTTON_SECONDARY, saved_edit_clicked, NULL );
    lv_obj_set_flex_grow( edit, 1 );
    lv_obj_t *forget = ui_button(
        actions, LV_SYMBOL_TRASH, "Forget", UI_BUTTON_DANGER, saved_forget_clicked, NULL );
    lv_obj_set_flex_grow( forget, 1 );
}

static lv_obj_t *saved_body;
static uint32_t saved_generation;

static void fill_saved( lv_obj_t *a_body )
{
    lv_obj_clean( a_body );
    saved_generation = profile_service_generation();
    const size_t count = profile_service_count();
    for( size_t index = 0U; index < count && index < SAVED_ROW_MAX; ++index )
    {
        const hotspotter_network_profile_t *profile = profile_service_at( index );
        snprintf( saved_ids[ index ], sizeof( saved_ids[ index ] ), "%s", profile->id );
        char title[ 48 ];
        const unsigned number = saved_number( profile, NULL );
        if( 0U != number )
            snprintf( title, sizeof( title ), "%.32s #%u", profile->ssid, number );
        else
            snprintf( title, sizeof( title ), "%.32s", profile->ssid );
        lv_obj_t *row = ui_button( a_body,
                                   NULL,
                                   title,
                                   UI_BUTTON_SECONDARY,
                                   saved_profile_clicked,
                                   (void *)(uintptr_t)index );
        lv_obj_set_width( row, LV_PCT( 100 ) );
        lv_obj_align( lv_obj_get_child( row, 0 ), LV_ALIGN_LEFT_MID, 0, 0 );
        lv_obj_t *tag = ui_label( row, UI_FONT_SMALL, UI_COLOR_MUTED, "" );
        ui_label_setf( tag,
                       "%s \xE2\x80\xA2 %u AP%s",
                       profile_service_security_label( profile->min_security ),
                       (unsigned)profile->bssid_count,
                       1U == profile->bssid_count ? "" : "s" );
        lv_obj_align( tag, LV_ALIGN_RIGHT_MID, 0, 0 );
    }
    if( 0U == count )
    {
        lv_obj_t *empty =
            ui_label( a_body,
                      UI_FONT_BODY,
                      UI_COLOR_MUTED,
                      "No saved passwords. Open a network in Nearby and tap Add password." );
        lv_label_set_long_mode( empty, LV_LABEL_LONG_WRAP );
        lv_obj_set_width( empty, LV_PCT( 100 ) );
    }
}

/* The list redraws itself when a profile changed (forgotten, edited, or learned an AP). */
static void saved_refresh( void *a_context )
{
    (void)a_context;
    if( NULL != saved_body && saved_generation != profile_service_generation() )
        fill_saved( saved_body );
}

static void saved_closed( void *a_context )
{
    (void)a_context;
    saved_body = NULL;
}

static void open_saved( lv_event_t *a_event )
{
    (void)a_event;
    lv_obj_t *body = ui_page_push( "Saved passwords", saved_refresh, NULL );
    if( NULL == body )
        return;
    ui_page_on_close( saved_closed );
    saved_body = body;
    fill_saved( body );
}

/* ---------- checking & history ---------- */

static lv_obj_t *auto_check_switch;
static lv_obj_t *match_stepper;
static lv_obj_t *history_status;
static lv_obj_t *compact_button;

static void checking_refresh( void *a_context )
{
    (void)a_context;
    characterization_settings_t settings;
    characterization_service_settings( &settings );
    ui_switch_set( auto_check_switch, settings.auto_check );
    char text[ 16 ];
    if( 0U == settings.match_distance_m )
        snprintf( text, sizeof( text ), "Off" );
    else
        snprintf( text, sizeof( text ), "%u m", settings.match_distance_m );
    ui_stepper_set_value( match_stepper, text );

    char bytes[ 16 ];
    ui_format_bytes( characterization_history_bytes(), bytes, sizeof( bytes ) );
    if( !characterization_history_is_available() )
        ui_label_set( history_status, "History unavailable: no SD card" );
    else if( !characterization_history_ready() )
        ui_label_setf( history_status,
                       "Loading history %u%%",
                       (unsigned)characterization_history_replay_percent() );
    else
        ui_label_setf(
            history_status,
            "%u identities \xE2\x80\xA2 %s journal%s%s",
            (unsigned)hotspot_model_bssid_total(),
            bytes,
            0U != characterization_history_bad_lines() ? " \xE2\x80\xA2 bad lines skipped" : "",
            characterization_history_write_pending() ? " \xE2\x80\xA2 writes pending" : "" );
    ui_set_enabled( compact_button, characterization_history_ready() );
}

static void auto_check_changed( lv_event_t *a_event )
{
    characterization_settings_t settings;
    characterization_service_settings( &settings );
    settings.auto_check = lv_obj_has_state( lv_event_get_target_obj( a_event ), LV_STATE_CHECKED );
    (void)characterization_service_set_settings( &settings );
}

static void match_step( lv_obj_t *a_stepper, int a_direction, void *a_context )
{
    (void)a_stepper;
    (void)a_context;
    static const uint16_t options[] = { 0U, 50U, 100U, 200U, 500U };
    characterization_settings_t settings;
    characterization_service_settings( &settings );
    settings.match_distance_m = step_option( settings.match_distance_m, options, 5U, a_direction );
    (void)characterization_service_set_settings( &settings );
    checking_refresh( NULL );
}

static void compact_clicked( lv_event_t *a_event )
{
    (void)a_event;
    const esp_err_t result = characterization_history_compact();
    ui_toast( ESP_OK == result ? "Compacting history" : "History cannot be compacted now",
              ESP_OK == result ? UI_COLOR_BLUE : UI_COLOR_YELLOW );
}

static void open_checking( lv_event_t *a_event )
{
    (void)a_event;
    lv_obj_t *body = ui_page_push( "Checking & history", checking_refresh, NULL );
    if( NULL == body )
        return;
    lv_obj_t *card = ui_card( body );
    auto_check_switch = ui_switch_row( card,
                                       "Auto check",
                                       "Join eligible networks by themselves at -80 dBm or better",
                                       auto_check_changed,
                                       NULL );
    match_stepper = ui_stepper( card, "Match distance", match_step, NULL );
    ui_focusable( match_stepper );
    lv_obj_t *note = ui_label( card,
                               UI_FONT_SMALL,
                               UI_COLOR_MUTED,
                               "A saved password is tried on a new access point with its name when "
                               "one it already joined is in range, or you are this close to one." );
    lv_label_set_long_mode( note, LV_LABEL_LONG_WRAP );
    lv_obj_set_width( note, LV_PCT( 100 ) );

    lv_obj_t *history = ui_card( body );
    ui_section( history, "HOTSPOTS HISTORY" );
    history_status = ui_label( history, UI_FONT_SMALL, UI_COLOR_TEXT, "" );
    lv_label_set_long_mode( history_status, LV_LABEL_LONG_WRAP );
    lv_obj_set_width( history_status, LV_PCT( 100 ) );
    compact_button = ui_button(
        body, LV_SYMBOL_SHUFFLE, "Compact history", UI_BUTTON_SECONDARY, compact_clicked, NULL );
    lv_obj_set_width( compact_button, LV_PCT( 100 ) );
    checking_refresh( NULL );
}
