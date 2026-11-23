/**
    view_capture.c : Background packet capture dashboard and settings
    Description: Recording state, live frame rate, per-channel activity and segment storage of
                 the background PCAPNG capture, with its settings page.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "ui_model.h"
#include "ui_theme.h"
#include "ui_views.h"

#include "services/capture/capture_service.h"
#include "services/gps/gps.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static lv_obj_t *state_pill;
static lv_obj_t *state_reason;
static lv_obj_t *enable_switch;
static lv_obj_t *rate_value;
static lv_obj_t *saved_value;
static lv_obj_t *dropped_value;
static lv_obj_t *segment_value;
static lv_obj_t *rate_chart;
static lv_chart_series_t *rate_series;
static lv_obj_t *channel_chart;
static lv_chart_series_t *channel_series;
static lv_obj_t *mix_label;
static lv_obj_t *storage_label;

static void format_count( uint64_t a_value, char *a_out, size_t a_capacity )
{
    if( a_value < 10000ULL )
        snprintf( a_out, a_capacity, "%" PRIu64, a_value );
    else if( a_value < 1000000ULL )
        snprintf( a_out, a_capacity, "%.1fk", (double)a_value / 1000.0 );
    else
        snprintf( a_out, a_capacity, "%.2fM", (double)a_value / 1000000.0 );
}

static lv_obj_t *tile( lv_obj_t *a_parent, const char *a_title, lv_color_t a_color )
{
    lv_obj_t *box = lv_obj_create( a_parent );
    lv_obj_remove_style_all( box );
    lv_obj_set_size( box, LV_PCT( 24 ), LV_SIZE_CONTENT );
    lv_obj_set_flex_flow( box, LV_FLEX_FLOW_COLUMN );
    lv_obj_set_flex_align( box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER );
    lv_obj_remove_flag( box, LV_OBJ_FLAG_SCROLLABLE );
    lv_obj_t *value = ui_label( box, UI_FONT_TITLE, a_color, "0" );
    ui_label( box, UI_FONT_SMALL, UI_COLOR_MUTED, a_title );
    return value;
}

static void enable_changed( lv_event_t *a_event )
{
    capture_settings_t settings;
    capture_service_settings( &settings );
    settings.enabled = lv_obj_has_state( lv_event_get_target_obj( a_event ), LV_STATE_CHECKED );
    if( ESP_OK != capture_service_set_settings( &settings ) )
        ui_toast( "Could not save capture setting", UI_COLOR_RED );
    else
        ui_toast( settings.enabled ? "Background capture on" : "Background capture off",
                  settings.enabled ? UI_COLOR_RED : UI_COLOR_MUTED );
}

static void open_settings( lv_event_t *a_event );

static void capture_create( lv_obj_t *a_parent )
{
    lv_obj_t *column = ui_scroll_column( a_parent );

    lv_obj_t *head = ui_card( column );
    lv_obj_t *top = lv_obj_create( head );
    lv_obj_remove_style_all( top );
    lv_obj_set_size( top, LV_PCT( 100 ), 26 );
    lv_obj_remove_flag( top, LV_OBJ_FLAG_SCROLLABLE );
    state_pill = ui_pill( top, "OFF", UI_COLOR_DIM );
    lv_obj_align( state_pill, LV_ALIGN_LEFT_MID, 0, 0 );
    state_reason = ui_label( top, UI_FONT_SMALL, UI_COLOR_MUTED, "" );
    ui_label_one_line( state_reason );
    lv_obj_set_width( state_reason, 150 );
    lv_obj_align( state_reason, LV_ALIGN_LEFT_MID, 80, 0 );
    enable_switch = lv_switch_create( top );
    lv_obj_set_size( enable_switch, 44, 24 );
    lv_obj_align( enable_switch, LV_ALIGN_RIGHT_MID, 0, 0 );
    lv_obj_set_style_bg_color( enable_switch, UI_COLOR_RED, LV_PART_INDICATOR | LV_STATE_CHECKED );
    lv_obj_add_event_cb( enable_switch, enable_changed, LV_EVENT_VALUE_CHANGED, NULL );

    lv_obj_t *tiles = lv_obj_create( head );
    lv_obj_remove_style_all( tiles );
    lv_obj_set_size( tiles, LV_PCT( 100 ), LV_SIZE_CONTENT );
    lv_obj_set_flex_flow( tiles, LV_FLEX_FLOW_ROW );
    lv_obj_set_flex_align(
        tiles, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START );
    lv_obj_remove_flag( tiles, LV_OBJ_FLAG_SCROLLABLE );
    rate_value = tile( tiles, "frames/s", UI_COLOR_TEXT );
    saved_value = tile( tiles, "saved", UI_COLOR_GREEN );
    dropped_value = tile( tiles, "dropped", UI_COLOR_YELLOW );
    segment_value = tile( tiles, "segment", UI_COLOR_BLUE );

    lv_obj_t *charts = ui_card( column );
    ui_section( charts, "FRAMES PER SECOND \xE2\x80\xA2 60 s" );
    rate_chart = lv_chart_create( charts );
    lv_obj_set_size( rate_chart, LV_PCT( 100 ), 46 );
    lv_chart_set_type( rate_chart, LV_CHART_TYPE_LINE );
    lv_chart_set_point_count( rate_chart, CAPTURE_RATE_HISTORY );
    lv_chart_set_div_line_count( rate_chart, 0, 0 );
    lv_obj_set_style_bg_opa( rate_chart, LV_OPA_TRANSP, 0 );
    lv_obj_set_style_border_width( rate_chart, 0, 0 );
    lv_obj_set_style_pad_all( rate_chart, 0, 0 );
    lv_obj_set_style_size( rate_chart, 0, 0, LV_PART_INDICATOR );
    lv_obj_set_style_line_width( rate_chart, 2, LV_PART_ITEMS );
    lv_obj_remove_flag( rate_chart, LV_OBJ_FLAG_CLICKABLE );
    rate_series = lv_chart_add_series( rate_chart, UI_COLOR_BLUE, LV_CHART_AXIS_PRIMARY_Y );

    ui_section( charts, "CHANNEL ACTIVITY  1 - 14" );
    channel_chart = lv_chart_create( charts );
    lv_obj_set_size( channel_chart, LV_PCT( 100 ), 46 );
    lv_chart_set_type( channel_chart, LV_CHART_TYPE_BAR );
    lv_chart_set_point_count( channel_chart, CAPTURE_CHANNEL_COUNT );
    lv_chart_set_div_line_count( channel_chart, 0, 0 );
    lv_obj_set_style_bg_opa( channel_chart, LV_OPA_TRANSP, 0 );
    lv_obj_set_style_border_width( channel_chart, 0, 0 );
    lv_obj_set_style_pad_all( channel_chart, 0, 0 );
    lv_obj_set_style_pad_column( channel_chart, 2, 0 );
    lv_obj_set_style_radius( channel_chart, 2, LV_PART_ITEMS );
    lv_obj_remove_flag( channel_chart, LV_OBJ_FLAG_CLICKABLE );
    channel_series = lv_chart_add_series( channel_chart, UI_COLOR_GREEN, LV_CHART_AXIS_PRIMARY_Y );
    mix_label = ui_label( charts, UI_FONT_SMALL, UI_COLOR_MUTED, "" );

    lv_obj_t *storage = ui_card( column );
    storage_label = ui_label( storage, UI_FONT_SMALL, UI_COLOR_TEXT, "" );
    lv_label_set_long_mode( storage_label, LV_LABEL_LONG_WRAP );
    lv_obj_set_width( storage_label, LV_PCT( 100 ) );
    lv_obj_t *settings = ui_button(
        column, LV_SYMBOL_SETTINGS, "Capture settings", UI_BUTTON_SECONDARY, open_settings, NULL );
    lv_obj_set_width( settings, LV_PCT( 100 ) );
}

static void capture_refresh( void )
{
    capture_status_t status;
    capture_service_status( &status );
    capture_settings_t settings;
    capture_service_settings( &settings );
    ui_switch_set( enable_switch, settings.enabled );

    switch( status.state )
    {
        case CAPTURE_STATE_RECORDING:
            ui_pill_set( state_pill, LV_SYMBOL_EYE_OPEN " REC", UI_COLOR_RED );
            break;
        case CAPTURE_STATE_PAUSED:
            ui_pill_set( state_pill, LV_SYMBOL_PAUSE " PAUSED", UI_COLOR_YELLOW );
            break;
        case CAPTURE_STATE_WAITING:
            ui_pill_set( state_pill, "WAITING", UI_COLOR_MUTED );
            break;
        case CAPTURE_STATE_ERROR:
            ui_pill_set( state_pill, LV_SYMBOL_WARNING " ERROR", UI_COLOR_ORANGE );
            break;
        case CAPTURE_STATE_OFF:
        default:
            ui_pill_set( state_pill, "OFF", UI_COLOR_DIM );
            break;
    }
    if( CAPTURE_STATE_RECORDING == status.state )
        ui_label_setf( state_reason, "ch %u \xE2\x80\xA2 rides the scan", status.channel );
    else
        ui_label_set( state_reason, status.reason );

    char text[ 24 ];
    ui_label_setf( rate_value, "%" PRIu32, status.rate_per_second );
    format_count( status.frames_saved, text, sizeof( text ) );
    ui_label_set( saved_value, text );
    format_count( status.frames_dropped, text, sizeof( text ) );
    ui_label_set( dropped_value, text );
    if( 0U != status.segment_number )
        ui_label_setf( segment_value, "#%" PRIu32, status.segment_number );
    else
        ui_label_set( segment_value, "-" );

    uint16_t history[ CAPTURE_RATE_HISTORY ];
    capture_service_rate_history( history );
    uint32_t peak = 10U;
    for( size_t index = 0U; index < CAPTURE_RATE_HISTORY; ++index )
    {
        if( history[ index ] > peak )
            peak = history[ index ];
        lv_chart_set_value_by_id( rate_chart, rate_series, (uint32_t)index, history[ index ] );
    }
    lv_chart_set_range( rate_chart, LV_CHART_AXIS_PRIMARY_Y, 0, (int32_t)( peak + peak / 8U ) );
    lv_chart_refresh( rate_chart );

    uint32_t channels[ CAPTURE_CHANNEL_COUNT ];
    capture_service_channel_activity( channels );
    uint32_t channel_peak = 10U;
    for( size_t index = 0U; index < CAPTURE_CHANNEL_COUNT; ++index )
        if( channels[ index ] > channel_peak )
            channel_peak = channels[ index ];
    for( size_t index = 0U; index < CAPTURE_CHANNEL_COUNT; ++index )
        lv_chart_set_value_by_id(
            channel_chart,
            channel_series,
            (uint32_t)index,
            (int32_t)( (uint64_t)channels[ index ] * 100ULL / channel_peak ) );
    lv_chart_set_range( channel_chart, LV_CHART_AXIS_PRIMARY_Y, 0, 100 );
    lv_chart_refresh( channel_chart );

    const uint32_t mix_total = status.management + status.data + status.control;
    if( 0U != mix_total )
        ui_label_setf( mix_label,
                       "mgmt %u%%  \xE2\x80\xA2  data %u%%  \xE2\x80\xA2  ctrl %u%%",
                       (unsigned)( (uint64_t)status.management * 100U / mix_total ),
                       (unsigned)( (uint64_t)status.data * 100U / mix_total ),
                       (unsigned)( (uint64_t)status.control * 100U / mix_total ) );
    else
        ui_label_set( mix_label, "No frames yet" );

    char total[ 16 ];
    char current[ 16 ];
    ui_format_bytes( status.total_bytes, total, sizeof( total ) );
    ui_format_bytes( status.segment_bytes, current, sizeof( current ) );
    ui_label_setf(
        storage_label,
        LV_SYMBOL_SD_CARD
        "  %" PRIu32
        " segment%s \xE2\x80\xA2 %s on card\nOpen segment %s of %u MB \xE2\x80\xA2 keeps %u",
        status.segment_count,
        1U == status.segment_count ? "" : "s",
        total,
        current,
        (unsigned)settings.segment_mib,
        (unsigned)settings.max_segments );
}

const ui_view_t ui_view_capture = {
    .name = "Capture",
    .symbol = LV_SYMBOL_EYE_OPEN,
    .create = capture_create,
    .refresh = capture_refresh,
};

/* ---------- settings page ---------- */

static lv_obj_t *segment_stepper;
static lv_obj_t *files_stepper;
static lv_obj_t *gps_switch;
static lv_obj_t *home_switch;
static lv_obj_t *limit_label;

static const uint8_t segment_options[] = { 4U, 8U, 16U, 32U, 64U, 128U };
static const uint16_t file_options[] = { 4U, 8U, 16U, 32U, 64U, 128U, 256U };

static void settings_refresh( void *a_context )
{
    (void)a_context;
    capture_settings_t settings;
    capture_service_settings( &settings );
    char text[ 16 ];
    snprintf( text, sizeof( text ), "%u MB", (unsigned)settings.segment_mib );
    ui_stepper_set_value( segment_stepper, text );
    snprintf( text, sizeof( text ), "%u", (unsigned)settings.max_segments );
    ui_stepper_set_value( files_stepper, text );
    ui_switch_set( gps_switch, settings.gps_tagging );
    ui_switch_set( home_switch, settings.pause_at_home );
    char limit[ 16 ];
    ui_format_bytes( (uint64_t)settings.segment_mib * 1024ULL * 1024ULL * settings.max_segments,
                     limit,
                     sizeof( limit ) );
    ui_label_setf( limit_label, "At most %s of captures; the oldest segment goes first.", limit );
}

static void apply( const capture_settings_t *a_settings )
{
    if( ESP_OK != capture_service_set_settings( a_settings ) )
        ui_toast( "Could not save capture settings", UI_COLOR_RED );
    settings_refresh( NULL );
}

static void segment_step( lv_obj_t *a_stepper, int a_direction, void *a_context )
{
    (void)a_stepper;
    (void)a_context;
    capture_settings_t settings;
    capture_service_settings( &settings );
    size_t index = 0U;
    while( index + 1U < sizeof( segment_options ) &&
           segment_options[ index ] < settings.segment_mib )
        ++index;
    if( a_direction < 0 && index > 0U )
        --index;
    else if( a_direction > 0 && index + 1U < sizeof( segment_options ) )
        ++index;
    settings.segment_mib = segment_options[ index ];
    apply( &settings );
}

static void files_step( lv_obj_t *a_stepper, int a_direction, void *a_context )
{
    (void)a_stepper;
    (void)a_context;
    capture_settings_t settings;
    capture_service_settings( &settings );
    const size_t count = sizeof( file_options ) / sizeof( file_options[ 0 ] );
    size_t index = 0U;
    while( index + 1U < count && file_options[ index ] < settings.max_segments )
        ++index;
    if( a_direction < 0 && index > 0U )
        --index;
    else if( a_direction > 0 && index + 1U < count )
        ++index;
    settings.max_segments = file_options[ index ];
    apply( &settings );
}

static void gps_changed( lv_event_t *a_event )
{
    capture_settings_t settings;
    capture_service_settings( &settings );
    settings.gps_tagging = lv_obj_has_state( lv_event_get_target_obj( a_event ), LV_STATE_CHECKED );
    apply( &settings );
}

static void home_changed( lv_event_t *a_event )
{
    capture_settings_t settings;
    capture_service_settings( &settings );
    settings.pause_at_home =
        lv_obj_has_state( lv_event_get_target_obj( a_event ), LV_STATE_CHECKED );
    apply( &settings );
}

static void rotate_clicked( lv_event_t *a_event )
{
    (void)a_event;
    ui_toast( ESP_OK == capture_service_rotate() ? "Segment closed; recording continues"
                                                 : "No open segment",
              UI_COLOR_BLUE );
}

static void clear_confirmed( lv_event_t *a_event )
{
    (void)a_event;
    const esp_err_t result = capture_service_clear();
    ui_toast( ESP_OK == result ? "All captures deleted" : "Could not delete captures",
              ESP_OK == result ? UI_COLOR_MUTED : UI_COLOR_RED );
    ui_page_pop();
}

static void clear_clicked( lv_event_t *a_event )
{
    (void)a_event;
    lv_obj_t *body = ui_page_push( "Delete captures?", NULL, NULL );
    if( NULL == body )
        return;
    lv_obj_t *card = ui_card( body );
    /* Focus starts on the warning, so a stray click can never confirm. */
    ui_focusable( card );
    lv_obj_t *text = ui_label( card,
                               UI_FONT_BODY,
                               UI_COLOR_TEXT,
                               "Every capture segment on the SD card is deleted, including any not "
                               "yet uploaded to RFScoutWeb. This cannot be undone." );
    lv_label_set_long_mode( text, LV_LABEL_LONG_WRAP );
    lv_obj_set_width( text, LV_PCT( 100 ) );
    lv_obj_t *button = ui_button(
        body, LV_SYMBOL_TRASH, "Delete all captures", UI_BUTTON_DANGER, clear_confirmed, NULL );
    lv_obj_set_width( button, LV_PCT( 100 ) );
}

static void open_settings( lv_event_t *a_event )
{
    (void)a_event;
    lv_obj_t *body = ui_page_push( "Capture settings", settings_refresh, NULL );
    if( NULL == body )
        return;
    lv_obj_t *card = ui_card( body );
    segment_stepper = ui_stepper( card, "Segment size", segment_step, NULL );
    ui_focusable( segment_stepper );
    files_stepper = ui_stepper( card, "Keep segments", files_step, NULL );
    ui_focusable( files_stepper );
    limit_label = ui_label( card, UI_FONT_SMALL, UI_COLOR_MUTED, "" );
    lv_label_set_long_mode( limit_label, LV_LABEL_LONG_WRAP );
    lv_obj_set_width( limit_label, LV_PCT( 100 ) );

    lv_obj_t *options = ui_card( body );
    gps_switch = ui_switch_row(
        options, "GPS tags", "Attach position to frames with a fresh fix", gps_changed, NULL );
    home_switch = ui_switch_row( options,
                                 "Pause at Home",
                                 "Do not record while a Home network is in range",
                                 home_changed,
                                 NULL );

    lv_obj_t *note =
        ui_label( body,
                  UI_FONT_SMALL,
                  UI_COLOR_MUTED,
                  "Capture follows the scan across channels 1-14 and pauses while Hotspotter "
                  "joins a network to check it, upload, or update firmware." );
    lv_label_set_long_mode( note, LV_LABEL_LONG_WRAP );
    lv_obj_set_width( note, LV_PCT( 100 ) );

    lv_obj_t *rotate = ui_button(
        body, LV_SYMBOL_NEW_LINE, "Close segment now", UI_BUTTON_SECONDARY, rotate_clicked, NULL );
    lv_obj_set_width( rotate, LV_PCT( 100 ) );
    lv_obj_t *clear = ui_button(
        body, LV_SYMBOL_TRASH, "Delete all captures", UI_BUTTON_DANGER, clear_clicked, NULL );
    lv_obj_set_width( clear, LV_PCT( 100 ) );
    settings_refresh( NULL );
}
