/**
    view_lora.c : Passive LoRa scanner dashboard, node list and settings
    Description: What the 915 MHz radio is listening to, how busy the channel is, and every
                 Meshtastic node or LoRaWAN device heard, newest first. A node opens a detail
                 page with its names, hardware, hops, signal, self-reported position and
                 telemetry. Settings hold the listen plan, recent packets and a band scan.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "ui_model.h"
#include "ui_theme.h"
#include "ui_views.h"

#include "services/gps/gps.h"
#include "services/lora/lora_service.h"

#include "esp_heap_caps.h"
#include "esp_timer.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define LORA_ROW_MAX 48U
#define LORA_ROW_REFRESH_US 5000000LL
#define BULLET " \xE2\x80\xA2 "

typedef struct
{
    lv_obj_t *root;
    lv_obj_t *dot;
    lv_obj_t *title;
    lv_obj_t *subtitle;
    lv_obj_t *right;
    lora_node_kind_t kind;
    uint64_t id;
} lora_row_t;

static lv_obj_t *state_pill;
static lv_obj_t *target_label;
static lv_obj_t *enable_switch;
static lv_obj_t *packets_value;
static lv_obj_t *nodes_value;
static lv_obj_t *decoded_value;
static lv_obj_t *noise_value;
static lv_obj_t *rate_chart;
static lv_chart_series_t *rate_series;
static lv_obj_t *list;
static lv_obj_t *empty_label;
static lora_row_t rows[ LORA_ROW_MAX ];
static size_t row_count;
static lora_node_t *snapshot;
static uint32_t shown_generation = UINT32_MAX;
static int64_t rows_at_us;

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

static void format_frequency( uint32_t a_hz, char *a_out, size_t a_capacity )
{
    /* 906.875 MHz: three decimals cover every 125/250/500 kHz slot. */
    snprintf(
        a_out, a_capacity, "%" PRIu32 ".%03" PRIu32, a_hz / 1000000U, ( a_hz % 1000000U ) / 1000U );
}

static void node_title( const lora_node_t *a_node, char *a_out, size_t a_capacity )
{
    if( LORA_NODE_MESH == a_node->kind && a_node->has_user && '\0' != a_node->long_name[ 0 ] )
        snprintf( a_out, a_capacity, "%s", a_node->long_name );
    else
        lora_service_node_label( a_node, a_out, a_capacity );
}

static lv_color_t node_color( const lora_node_t *a_node )
{
    if( LORA_NODE_MESH != a_node->kind )
        return UI_COLOR_PURPLE;
    return 0U != a_node->decoded ? UI_COLOR_GREEN : UI_COLOR_BLUE;
}

static void enable_changed( lv_event_t *a_event )
{
    lora_settings_t settings;
    lora_service_settings( &settings );
    settings.enabled = lv_obj_has_state( lv_event_get_target_obj( a_event ), LV_STATE_CHECKED );
    if( ESP_OK != lora_service_set_settings( &settings ) )
        ui_toast( "Could not save LoRa setting", UI_COLOR_RED );
    else
        ui_toast( settings.enabled ? "LoRa listening" : "LoRa radio off",
                  settings.enabled ? UI_COLOR_GREEN : UI_COLOR_MUTED );
}

static void open_settings( lv_event_t *a_event );
static void open_node_page( lora_node_kind_t a_kind, uint64_t a_id );

static void row_clicked( lv_event_t *a_event )
{
    const size_t index = (size_t)(uintptr_t)lv_event_get_user_data( a_event );
    if( index < row_count )
        open_node_page( rows[ index ].kind, rows[ index ].id );
}

static lora_row_t *create_row( size_t a_index )
{
    lora_row_t *row = &rows[ a_index ];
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
    lv_obj_set_width( row->title, 200 );
    lv_obj_align( row->title, LV_ALIGN_TOP_LEFT, 26, 4 );
    row->subtitle = ui_label( row->root, UI_FONT_SMALL, UI_COLOR_MUTED, "" );
    ui_label_one_line( row->subtitle );
    lv_obj_set_width( row->subtitle, 200 );
    lv_obj_align( row->subtitle, LV_ALIGN_BOTTOM_LEFT, 26, -4 );
    row->right = ui_label( row->root, UI_FONT_SMALL, UI_COLOR_YELLOW, "" );
    lv_obj_set_style_text_align( row->right, LV_TEXT_ALIGN_RIGHT, 0 );
    lv_obj_align( row->right, LV_ALIGN_RIGHT_MID, -8, 0 );
    return row;
}

static void lora_create( lv_obj_t *a_parent )
{
    snapshot =
        heap_caps_calloc( LORA_ROW_MAX, sizeof( *snapshot ), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
    lv_obj_t *column = ui_scroll_column( a_parent );

    lv_obj_t *head = ui_card( column );
    lv_obj_t *top = lv_obj_create( head );
    lv_obj_remove_style_all( top );
    lv_obj_set_size( top, LV_PCT( 100 ), 26 );
    lv_obj_remove_flag( top, LV_OBJ_FLAG_SCROLLABLE );
    state_pill = ui_pill( top, "OFF", UI_COLOR_DIM );
    lv_obj_align( state_pill, LV_ALIGN_LEFT_MID, 0, 0 );
    target_label = ui_label( top, UI_FONT_SMALL, UI_COLOR_MUTED, "" );
    ui_label_one_line( target_label );
    lv_obj_set_width( target_label, 150 );
    lv_obj_align( target_label, LV_ALIGN_LEFT_MID, 84, 0 );
    enable_switch = lv_switch_create( top );
    lv_obj_set_size( enable_switch, 44, 24 );
    lv_obj_align( enable_switch, LV_ALIGN_RIGHT_MID, 0, 0 );
    lv_obj_set_style_bg_color(
        enable_switch, UI_COLOR_GREEN, LV_PART_INDICATOR | LV_STATE_CHECKED );
    lv_obj_add_event_cb( enable_switch, enable_changed, LV_EVENT_VALUE_CHANGED, NULL );

    lv_obj_t *tiles = lv_obj_create( head );
    lv_obj_remove_style_all( tiles );
    lv_obj_set_size( tiles, LV_PCT( 100 ), LV_SIZE_CONTENT );
    lv_obj_set_flex_flow( tiles, LV_FLEX_FLOW_ROW );
    lv_obj_set_flex_align(
        tiles, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START );
    lv_obj_remove_flag( tiles, LV_OBJ_FLAG_SCROLLABLE );
    packets_value = tile( tiles, "packets", UI_COLOR_TEXT );
    nodes_value = tile( tiles, "nodes", UI_COLOR_GREEN );
    decoded_value = tile( tiles, "decoded", UI_COLOR_BLUE );
    noise_value = tile( tiles, "noise dBm", UI_COLOR_YELLOW );

    ui_section( head, "PACKETS PER MINUTE" BULLET "60 min" );
    rate_chart = lv_chart_create( head );
    lv_obj_set_size( rate_chart, LV_PCT( 100 ), 36 );
    lv_chart_set_type( rate_chart, LV_CHART_TYPE_BAR );
    lv_chart_set_point_count( rate_chart, LORA_RATE_HISTORY );
    lv_chart_set_div_line_count( rate_chart, 0, 0 );
    lv_obj_set_style_bg_opa( rate_chart, LV_OPA_TRANSP, 0 );
    lv_obj_set_style_border_width( rate_chart, 0, 0 );
    lv_obj_set_style_pad_all( rate_chart, 0, 0 );
    lv_obj_set_style_pad_column( rate_chart, 1, 0 );
    lv_obj_remove_flag( rate_chart, LV_OBJ_FLAG_CLICKABLE );
    rate_series = lv_chart_add_series( rate_chart, UI_COLOR_GREEN, LV_CHART_AXIS_PRIMARY_Y );

    lv_obj_t *settings = ui_button(
        column, LV_SYMBOL_SETTINGS, "LoRa settings", UI_BUTTON_SECONDARY, open_settings, NULL );
    lv_obj_set_width( settings, LV_PCT( 100 ) );

    list = lv_obj_create( column );
    lv_obj_remove_style_all( list );
    lv_obj_set_size( list, LV_PCT( 100 ), LV_SIZE_CONTENT );
    lv_obj_set_flex_flow( list, LV_FLEX_FLOW_COLUMN );
    lv_obj_set_style_pad_row( list, 4, 0 );
    lv_obj_remove_flag( list, LV_OBJ_FLAG_SCROLLABLE );
    empty_label = ui_label( column, UI_FONT_SMALL, UI_COLOR_DIM, "" );
    lv_label_set_long_mode( empty_label, LV_LABEL_LONG_WRAP );
    lv_obj_set_width( empty_label, LV_PCT( 100 ) );
    lv_obj_set_style_text_align( empty_label, LV_TEXT_ALIGN_CENTER, 0 );
}

static void refresh_rows( const lora_status_t *a_status )
{
    const int64_t now = esp_timer_get_time();
    if( NULL == snapshot || ( shown_generation == lora_service_generation() &&
                              now - rows_at_us < LORA_ROW_REFRESH_US ) )
        return;
    shown_generation = lora_service_generation();
    rows_at_us = now;
    gps_snapshot_t gps = { 0 };
    const bool fix = gps_snapshot_get( &gps ) && gps.location_valid;

    const size_t count = lora_service_nodes( snapshot, LORA_ROW_MAX );
    for( size_t index = 0U; index < count; ++index )
    {
        const lora_node_t *node = &snapshot[ index ];
        lora_row_t *row = index < row_count ? &rows[ index ] : create_row( row_count++ );
        row->kind = node->kind;
        row->id = node->id;
        char text[ 48 ];
        node_title( node, text, sizeof( text ) );
        ui_label_set( row->title, text );
        lv_obj_set_style_bg_color( row->dot, node_color( node ), 0 );

        char age[ 12 ] = "";
        ui_format_age( ( now - node->last_us ) / 1000000LL, age, sizeof( age ) );
        if( LORA_NODE_MESH == node->kind )
        {
            const char *model = lora_hw_model_name( node->hw_model );
            char hops[ 12 ] = "? hops";
            if( 0U == node->hops )
                snprintf( hops, sizeof( hops ), "direct" );
            else if( 0xFFU != node->hops )
                snprintf( hops,
                          sizeof( hops ),
                          "%u hop%s",
                          (unsigned)node->hops,
                          1U == node->hops ? "" : "s" );
            ui_label_setf( row->subtitle,
                           "%s%s%s" BULLET "%" PRIu32 " pkt" BULLET "%s",
                           node->has_user && NULL != model ? model : "",
                           node->has_user && NULL != model ? BULLET : "",
                           0U != node->decoded ? hops : "encrypted",
                           node->packets,
                           age );
        }
        else
            ui_label_setf( row->subtitle,
                           "LoRaWAN%s" BULLET "%" PRIu32 " pkt" BULLET "%s",
                           LORA_NODE_LORAWAN_JOIN == node->kind ? " join" : "",
                           node->packets,
                           age );

        double distance = 0.0;
        const char *direction = NULL;
        if( node->has_position && fix &&
            ui_distance( &gps, node->latitude, node->longitude, &distance, &direction ) )
        {
            char where[ 20 ];
            ui_format_distance( distance, direction, where, sizeof( where ) );
            ui_label_setf( row->right, "%s\n%d dBm", where, (int)node->rssi );
        }
        else
            ui_label_setf( row->right, "%d dBm", (int)node->rssi );
    }
    while( row_count > count )
    {
        --row_count;
        lv_obj_delete( rows[ row_count ].root );
        memset( &rows[ row_count ], 0, sizeof( rows[ row_count ] ) );
    }

    if( 0U != count )
        lv_obj_add_flag( empty_label, LV_OBJ_FLAG_HIDDEN );
    else
    {
        lv_obj_remove_flag( empty_label, LV_OBJ_FLAG_HIDDEN );
        switch( a_status->state )
        {
            case LORA_STATE_NO_RADIO:
                ui_label_set( empty_label, "The LoRa radio did not answer." );
                break;
            case LORA_STATE_OFF:
                ui_label_set( empty_label, "Turn the radio on to hear nearby nodes." );
                break;
            default:
                ui_label_set( empty_label,
                              "Listening. Meshtastic nodes and LoRaWAN devices appear here "
                              "as they transmit." );
                break;
        }
    }
}

static void lora_refresh( void )
{
    lora_status_t status;
    lora_service_status( &status );
    lora_settings_t settings;
    lora_service_settings( &settings );
    ui_switch_set( enable_switch, settings.enabled );

    switch( status.state )
    {
        case LORA_STATE_LISTENING:
            ui_pill_set( state_pill, LV_SYMBOL_AUDIO " LISTEN", UI_COLOR_GREEN );
            break;
        case LORA_STATE_STARTING:
            ui_pill_set( state_pill, "STARTING", UI_COLOR_MUTED );
            break;
        case LORA_STATE_NO_RADIO:
            ui_pill_set( state_pill, LV_SYMBOL_WARNING " NO RADIO", UI_COLOR_ORANGE );
            break;
        case LORA_STATE_ERROR:
            ui_pill_set( state_pill, LV_SYMBOL_WARNING " ERROR", UI_COLOR_ORANGE );
            break;
        case LORA_STATE_OFF:
        default:
            ui_pill_set( state_pill, "OFF", UI_COLOR_DIM );
            break;
    }
    if( LORA_STATE_LISTENING == status.state && NULL != status.target )
    {
        char frequency[ 16 ];
        format_frequency( status.frequency_hz, frequency, sizeof( frequency ) );
        ui_label_setf( target_label,
                       "%s" BULLET "%s" BULLET "SF%u",
                       status.target,
                       frequency,
                       (unsigned)status.spreading_factor );
    }
    else
        ui_label_set( target_label, lora_service_plan_name( (lora_plan_t)settings.plan ) );

    ui_label_setf( packets_value, "%" PRIu32, status.packets );
    ui_label_setf( nodes_value, "%u", (unsigned)status.nodes );
    ui_label_setf( decoded_value, "%" PRIu32, status.decoded );
    if( 0 != status.noise_dbm )
        ui_label_setf( noise_value, "%d", (int)status.noise_dbm );
    else
        ui_label_set( noise_value, "-" );

    uint16_t history[ LORA_RATE_HISTORY ];
    lora_service_rate_history( history );
    uint32_t peak = 4U;
    for( size_t index = 0U; index < LORA_RATE_HISTORY; ++index )
    {
        if( history[ index ] > peak )
            peak = history[ index ];
        lv_chart_set_value_by_id( rate_chart, rate_series, (uint32_t)index, history[ index ] );
    }
    lv_chart_set_range( rate_chart, LV_CHART_AXIS_PRIMARY_Y, 0, (int32_t)peak );
    lv_chart_refresh( rate_chart );

    refresh_rows( &status );
}

const ui_view_t ui_view_lora = {
    .name = "LoRa",
    .symbol = LV_SYMBOL_AUDIO,
    .create = lora_create,
    .refresh = lora_refresh,
};

/* ---------- node page ---------- */

typedef struct
{
    lora_node_kind_t kind;
    uint64_t id;
    lv_obj_t *name;
    lv_obj_t *id_value;
    lv_obj_t *hardware;
    lv_obj_t *role;
    lv_obj_t *hops;
    lv_obj_t *signal;
    lv_obj_t *best;
    lv_obj_t *packets;
    lv_obj_t *heard;
    lv_obj_t *first;
    lv_obj_t *port;
    lv_obj_t *position;
    lv_obj_t *distance;
    lv_obj_t *altitude;
    lv_obj_t *battery;
    lv_obj_t *utilization;
    lv_obj_t *environment;
    lv_obj_t *frame;
} node_page_t;

static node_page_t node_page;

static void set_or_dash( lv_obj_t *a_label, bool a_valid, const char *a_text )
{
    if( NULL != a_label )
        ui_label_set( a_label, a_valid ? a_text : "-" );
}

static void node_refresh( void *a_context )
{
    node_page_t *page = a_context;
    lora_node_t node;
    if( !lora_service_node( page->kind, page->id, &node ) )
        return;
    const int64_t now = esp_timer_get_time();
    char text[ 64 ];
    char label[ 32 ];
    lora_service_node_label( &node, label, sizeof( label ) );
    ui_label_set( page->id_value, label );
    snprintf( text, sizeof( text ), "%d dBm" BULLET "SNR %.1f", (int)node.rssi, (double)node.snr );
    ui_label_set( page->signal, text );
    snprintf( text, sizeof( text ), "%d dBm", (int)node.best_rssi );
    ui_label_set( page->best, text );
    char age[ 12 ];
    ui_format_age( ( now - node.last_us ) / 1000000LL, age, sizeof( age ) );
    snprintf(
        text, sizeof( text ), "%s ago on %s", age, NULL != node.heard_on ? node.heard_on : "?" );
    ui_label_set( page->heard, text );
    ui_format_age( ( now - node.first_us ) / 1000000LL, age, sizeof( age ) );
    snprintf( text, sizeof( text ), "%s ago", age );
    ui_label_set( page->first, text );

    if( LORA_NODE_MESH != node.kind )
    {
        snprintf( text, sizeof( text ), "%" PRIu32, node.packets );
        ui_label_set( page->packets, text );
        if( LORA_NODE_LORAWAN == node.kind )
        {
            if( node.fport >= 0 )
                snprintf( text,
                          sizeof( text ),
                          "FCnt %u" BULLET "port %d",
                          (unsigned)node.fcnt,
                          (int)node.fport );
            else
                snprintf( text, sizeof( text ), "FCnt %u", (unsigned)node.fcnt );
            ui_label_set( page->frame, text );
        }
        return;
    }

    ui_label_set( page->name,
                  node.has_user ? node.long_name : ( 0U != node.decoded ? "Not announced" : "-" ) );
    const char *model = lora_hw_model_name( node.hw_model );
    if( NULL != model )
        snprintf( text, sizeof( text ), "%s" BULLET "%s", model, node.short_name );
    else
        snprintf(
            text, sizeof( text ), "model %" PRIu32 BULLET "%s", node.hw_model, node.short_name );
    set_or_dash( page->hardware, node.has_user, text );
    const char *role = lora_role_name( node.role );
    set_or_dash( page->role, node.has_user && NULL != role, NULL != role ? role : "" );
    if( 0xFFU == node.hops )
        ui_label_set( page->hops, "-" );
    else if( 0U == node.hops )
        ui_label_set( page->hops, "Direct" );
    else
    {
        snprintf( text, sizeof( text ), "%u", (unsigned)node.hops );
        ui_label_set( page->hops, text );
    }
    snprintf(
        text, sizeof( text ), "%" PRIu32 " (%" PRIu32 " opened)", node.packets, node.decoded );
    ui_label_set( page->packets, text );
    const char *port = lora_port_name( node.last_port );
    set_or_dash( page->port, 0U != node.decoded && NULL != port, NULL != port ? port : "" );

    snprintf( text, sizeof( text ), "%.5f, %.5f", node.latitude, node.longitude );
    set_or_dash( page->position, node.has_position, text );
    snprintf( text, sizeof( text ), "%" PRId32 " m", node.altitude_m );
    set_or_dash( page->altitude, node.has_position, text );
    gps_snapshot_t gps = { 0 };
    double distance = 0.0;
    const char *direction = NULL;
    const bool located = node.has_position && gps_snapshot_get( &gps ) &&
                         ui_distance( &gps, node.latitude, node.longitude, &distance, &direction );
    if( located )
        ui_format_distance( distance, direction, text, sizeof( text ) );
    set_or_dash( page->distance, located, text );

    if( node.battery_level > 100U )
        snprintf( text, sizeof( text ), "Powered" BULLET "%.2f V", (double)node.voltage );
    else
        snprintf( text,
                  sizeof( text ),
                  "%" PRIu32 "%%" BULLET "%.2f V",
                  node.battery_level,
                  (double)node.voltage );
    set_or_dash( page->battery, node.has_metrics, text );
    snprintf( text,
              sizeof( text ),
              "ch %.1f%%" BULLET "tx %.1f%%",
              (double)node.channel_utilization,
              (double)node.air_util_tx );
    set_or_dash( page->utilization, node.has_metrics, text );
    snprintf( text,
              sizeof( text ),
              "%.1f C" BULLET "%.0f%%" BULLET "%.0f hPa",
              (double)node.temperature_c,
              (double)node.humidity,
              (double)node.pressure_hpa );
    set_or_dash( page->environment, node.has_environment, text );
}

static void open_node_page( lora_node_kind_t a_kind, uint64_t a_id )
{
    lora_node_t node;
    if( !lora_service_node( a_kind, a_id, &node ) )
        return;
    char title[ 48 ];
    node_title( &node, title, sizeof( title ) );
    memset( &node_page, 0, sizeof( node_page ) );
    node_page.kind = a_kind;
    node_page.id = a_id;
    lv_obj_t *body = ui_page_push( title, node_refresh, &node_page );
    if( NULL == body )
        return;
    lv_obj_t *card = ui_card( body );
    ui_focusable( card );
    if( LORA_NODE_MESH == a_kind )
    {
        node_page.name = ui_kv_row( card, "Name" );
        node_page.id_value = ui_kv_row( card, "Node" );
        node_page.hardware = ui_kv_row( card, "Hardware" );
        node_page.role = ui_kv_row( card, "Role" );
        node_page.hops = ui_kv_row( card, "Hops away" );
    }
    else
    {
        node_page.id_value = ui_kv_row( card, "Device" );
        node_page.frame = ui_kv_row( card, "Frames" );
    }
    node_page.signal = ui_kv_row( card, "Signal" );
    node_page.best = ui_kv_row( card, "Best" );
    node_page.packets = ui_kv_row( card, "Packets" );
    node_page.heard = ui_kv_row( card, "Last heard" );
    node_page.first = ui_kv_row( card, "First heard" );
    if( LORA_NODE_MESH == a_kind )
    {
        node_page.port = ui_kv_row( card, "Last port" );
        lv_obj_t *where = ui_card( body );
        ui_focusable( where );
        ui_section( where, "REPORTED POSITION" );
        node_page.position = ui_kv_row( where, "Position" );
        node_page.distance = ui_kv_row( where, "From here" );
        node_page.altitude = ui_kv_row( where, "Altitude" );
        lv_obj_t *telemetry = ui_card( body );
        ui_focusable( telemetry );
        ui_section( telemetry, "TELEMETRY" );
        node_page.battery = ui_kv_row( telemetry, "Battery" );
        node_page.utilization = ui_kv_row( telemetry, "Airtime" );
        node_page.environment = ui_kv_row( telemetry, "Sensors" );
    }
    lv_obj_t *note = ui_label( body,
                               UI_FONT_SMALL,
                               UI_COLOR_MUTED,
                               LORA_NODE_MESH == a_kind
                                   ? "Heard passively. Names, positions and telemetry are what "
                                     "the node broadcasts on its preset's public channel."
                                   : "Heard passively. LoRaWAN payloads are encrypted; only the "
                                     "frame header is readable." );
    lv_label_set_long_mode( note, LV_LABEL_LONG_WRAP );
    lv_obj_set_width( note, LV_PCT( 100 ) );
    node_refresh( &node_page );
}

/* ---------- recent packets page ---------- */

static lv_obj_t *recent_label;

static void recent_refresh( void *a_context )
{
    (void)a_context;
    lora_recent_t entries[ LORA_RECENT_MAX ];
    const size_t count = lora_service_recent( entries, LORA_RECENT_MAX );
    if( 0U == count )
    {
        ui_label_set( recent_label, "No packets yet." );
        return;
    }
    static char text[ LORA_RECENT_MAX * 72U ];
    size_t length = 0U;
    const int64_t now = esp_timer_get_time();
    for( size_t index = 0U; index < count && length < sizeof( text ) - 80U; ++index )
    {
        const lora_recent_t *entry = &entries[ index ];
        char age[ 12 ];
        ui_format_age( ( now - entry->us ) / 1000000LL, age, sizeof( age ) );
        const char *what = "raw";
        char who[ 24 ] = "";
        if( LORA_PROTO_MESHTASTIC == entry->proto )
        {
            const char *port = lora_port_name( entry->port );
            what = entry->decrypted ? ( NULL != port ? port : "data" ) : "encrypted";
            snprintf( who, sizeof( who ), "!%08" PRIx32, (uint32_t)entry->from );
        }
        else if( LORA_PROTO_LORAWAN == entry->proto )
        {
            what = lora_mtype_name( entry->mtype );
            snprintf( who, sizeof( who ), "%08" PRIX32, (uint32_t)entry->from );
        }
        length += (size_t)snprintf( text + length,
                                    sizeof( text ) - length,
                                    "%s  %s %s  %d/%.0f  %uB\n",
                                    age,
                                    who,
                                    what,
                                    (int)entry->rssi,
                                    (double)entry->snr,
                                    (unsigned)entry->length );
    }
    if( length > 0U )
        text[ length - 1U ] = '\0';
    ui_label_set( recent_label, text );
}

static void open_recent( lv_event_t *a_event )
{
    (void)a_event;
    lv_obj_t *body = ui_page_push( "Recent packets", recent_refresh, NULL );
    if( NULL == body )
        return;
    lv_obj_t *card = ui_card( body );
    ui_focusable( card );
    ui_section( card, "AGE  FROM  WHAT  RSSI/SNR  SIZE" );
    recent_label = ui_label( card, UI_FONT_SMALL, UI_COLOR_TEXT, "" );
    lv_label_set_long_mode( recent_label, LV_LABEL_LONG_WRAP );
    lv_obj_set_width( recent_label, LV_PCT( 100 ) );
    recent_refresh( NULL );
}

/* ---------- band scan page ---------- */

static lv_obj_t *band_chart;
static lv_chart_series_t *band_series;
static lv_obj_t *band_summary;
static int64_t band_shown_age_us = -1;

static void band_refresh( void *a_context )
{
    (void)a_context;
    static int16_t levels[ LORA_SWEEP_SLOTS ];
    int64_t age = 0;
    bool running = false;
    const bool have = lora_service_sweep( levels, &age, &running );
    if( running )
    {
        ui_label_set( band_summary, "Scanning 902-928 MHz..." );
        band_shown_age_us = -1;
        return;
    }
    if( !have )
    {
        ui_label_set( band_summary, "Turn the radio on to scan the band." );
        return;
    }
    /* Redraw only for a new sweep: its age restarts near zero. */
    if( band_shown_age_us >= 0 && age >= band_shown_age_us )
    {
        band_shown_age_us = age;
        return;
    }
    band_shown_age_us = age;
    size_t peak = 0U;
    int32_t sum = 0;
    for( size_t slot = 0U; slot < LORA_SWEEP_SLOTS; ++slot )
    {
        if( levels[ slot ] > levels[ peak ] )
            peak = slot;
        sum += levels[ slot ];
        /* Plot height above a -130 dBm floor. */
        const int32_t height = levels[ slot ] < -130 ? 0 : levels[ slot ] + 130;
        lv_chart_set_value_by_id( band_chart, band_series, (uint32_t)slot, height );
    }
    lv_chart_refresh( band_chart );
    char frequency[ 16 ];
    format_frequency( 902125000U + (uint32_t)peak * 250000U, frequency, sizeof( frequency ) );
    ui_label_setf( band_summary,
                   "Peak %s MHz at %d dBm" BULLET "average %d dBm",
                   frequency,
                   (int)levels[ peak ],
                   (int)( sum / (int32_t)LORA_SWEEP_SLOTS ) );
}

static void band_scan_clicked( lv_event_t *a_event )
{
    (void)a_event;
    if( ESP_OK != lora_service_request_sweep() )
        ui_toast( "Turn the radio on first", UI_COLOR_YELLOW );
    band_refresh( NULL );
}

static void open_band( lv_event_t *a_event )
{
    (void)a_event;
    lv_obj_t *body = ui_page_push( "Band scan", band_refresh, NULL );
    if( NULL == body )
        return;
    band_shown_age_us = -1;
    lv_obj_t *card = ui_card( body );
    ui_focusable( card );
    ui_section( card, "NOISE PER 250 kHz" BULLET "902 - 928 MHz" );
    band_chart = lv_chart_create( card );
    lv_obj_set_size( band_chart, LV_PCT( 100 ), 70 );
    lv_chart_set_type( band_chart, LV_CHART_TYPE_BAR );
    lv_chart_set_point_count( band_chart, LORA_SWEEP_SLOTS );
    lv_chart_set_range( band_chart, LV_CHART_AXIS_PRIMARY_Y, 0, 80 );
    lv_chart_set_div_line_count( band_chart, 0, 0 );
    lv_obj_set_style_bg_opa( band_chart, LV_OPA_TRANSP, 0 );
    lv_obj_set_style_border_width( band_chart, 0, 0 );
    lv_obj_set_style_pad_all( band_chart, 0, 0 );
    lv_obj_set_style_pad_column( band_chart, 0, 0 );
    lv_obj_remove_flag( band_chart, LV_OBJ_FLAG_CLICKABLE );
    band_series = lv_chart_add_series( band_chart, UI_COLOR_YELLOW, LV_CHART_AXIS_PRIMARY_Y );
    for( uint32_t slot = 0U; slot < LORA_SWEEP_SLOTS; ++slot )
        lv_chart_set_value_by_id( band_chart, band_series, slot, 0 );
    lv_obj_t *axis = lv_obj_create( card );
    lv_obj_remove_style_all( axis );
    lv_obj_set_size( axis, LV_PCT( 100 ), 16 );
    lv_obj_remove_flag( axis, LV_OBJ_FLAG_SCROLLABLE );
    lv_obj_t *left = ui_label( axis, UI_FONT_SMALL, UI_COLOR_DIM, "902" );
    lv_obj_align( left, LV_ALIGN_LEFT_MID, 0, 0 );
    lv_obj_t *middle = ui_label( axis, UI_FONT_SMALL, UI_COLOR_DIM, "915" );
    lv_obj_align( middle, LV_ALIGN_CENTER, 0, 0 );
    lv_obj_t *right = ui_label( axis, UI_FONT_SMALL, UI_COLOR_DIM, "928" );
    lv_obj_align( right, LV_ALIGN_RIGHT_MID, 0, 0 );
    band_summary = ui_label( card, UI_FONT_SMALL, UI_COLOR_TEXT, "" );
    lv_label_set_long_mode( band_summary, LV_LABEL_LONG_WRAP );
    lv_obj_set_width( band_summary, LV_PCT( 100 ) );
    lv_obj_t *again = ui_button(
        body, LV_SYMBOL_REFRESH, "Scan again", UI_BUTTON_SECONDARY, band_scan_clicked, NULL );
    lv_obj_set_width( again, LV_PCT( 100 ) );
    lv_obj_t *note = ui_label( body,
                               UI_FONT_SMALL,
                               UI_COLOR_MUTED,
                               "Listening pauses for about a second while the radio steps "
                               "across the band. Steady peaks are busy channels or local "
                               "interference." );
    lv_label_set_long_mode( note, LV_LABEL_LONG_WRAP );
    lv_obj_set_width( note, LV_PCT( 100 ) );
    (void)lora_service_request_sweep();
    band_refresh( NULL );
}

/* ---------- settings page ---------- */

static lv_obj_t *plan_stepper;
static lv_obj_t *plan_detail;
static lv_obj_t *listen_switch;
static lv_obj_t *journal_switch;

static void settings_refresh( void *a_context )
{
    (void)a_context;
    lora_settings_t settings;
    lora_service_settings( &settings );
    ui_switch_set( listen_switch, settings.enabled );
    ui_switch_set( journal_switch, settings.journal );
    const char *name = lora_service_plan_name( (lora_plan_t)settings.plan );
    /* The stepper value is narrow: drop the "Meshtastic " prefix there. */
    ui_stepper_set_value( plan_stepper,
                          0 == strncmp( name, "Meshtastic ", 11 ) ? name + 11
                          : LORA_PLAN_LORAWAN == settings.plan    ? "LoRaWAN"
                                                                  : "Survey" );
    switch( (lora_plan_t)settings.plan )
    {
        case LORA_PLAN_LORAWAN:
            ui_label_set( plan_detail,
                          "Sweeps the US915 sub-band 2 uplink channels (903.9-905.3 MHz) at "
                          "SF7-SF10. Uplinks are short, so expect to catch only some." );
            break;
        case LORA_PLAN_SURVEY:
            ui_label_set( plan_detail,
                          "Rotates through every Meshtastic preset (LongFast longest), then one "
                          "LoRaWAN sweep. Good for finding what is in use around you." );
            break;
        default:
            ui_label_setf( plan_detail,
                           "Listens on the %s default channel, the one Meshtastic uses unless "
                           "a mesh picks its own frequency slot.",
                           name );
            break;
    }
}

static void apply( const lora_settings_t *a_settings )
{
    if( ESP_OK != lora_service_set_settings( a_settings ) )
        ui_toast( "Could not save LoRa settings", UI_COLOR_RED );
    settings_refresh( NULL );
}

static void plan_step( lv_obj_t *a_stepper, int a_direction, void *a_context )
{
    (void)a_stepper;
    (void)a_context;
    lora_settings_t settings;
    lora_service_settings( &settings );
    settings.plan = (uint8_t)( ( settings.plan + LORA_PLAN_COUNT + ( a_direction < 0 ? -1 : 1 ) ) %
                               LORA_PLAN_COUNT );
    apply( &settings );
}

static void listen_changed( lv_event_t *a_event )
{
    lora_settings_t settings;
    lora_service_settings( &settings );
    settings.enabled = lv_obj_has_state( lv_event_get_target_obj( a_event ), LV_STATE_CHECKED );
    apply( &settings );
}

static void journal_changed( lv_event_t *a_event )
{
    lora_settings_t settings;
    lora_service_settings( &settings );
    settings.journal = lv_obj_has_state( lv_event_get_target_obj( a_event ), LV_STATE_CHECKED );
    apply( &settings );
}

static void clear_clicked( lv_event_t *a_event )
{
    (void)a_event;
    lora_service_clear_nodes();
    ui_toast( "Node list cleared; the SD journal is kept", UI_COLOR_MUTED );
}

static void open_settings( lv_event_t *a_event )
{
    (void)a_event;
    lv_obj_t *body = ui_page_push( "LoRa settings", settings_refresh, NULL );
    if( NULL == body )
        return;
    lv_obj_t *card = ui_card( body );
    listen_switch = ui_switch_row(
        card, "Listen", "Receive only; this radio never transmits", listen_changed, NULL );
    plan_stepper = ui_stepper( card, "Listen to", plan_step, NULL );
    ui_focusable( plan_stepper );
    plan_detail = ui_label( card, UI_FONT_SMALL, UI_COLOR_MUTED, "" );
    lv_label_set_long_mode( plan_detail, LV_LABEL_LONG_WRAP );
    lv_obj_set_width( plan_detail, LV_PCT( 100 ) );

    lv_obj_t *options = ui_card( body );
    journal_switch = ui_switch_row(
        options, "Keep on SD card", "Every packet with where it was heard", journal_changed, NULL );

    lv_obj_t *note = ui_label( body,
                               UI_FONT_SMALL,
                               UI_COLOR_MUTED,
                               "Only public default-channel traffic is opened. Text messages "
                               "are counted, never stored or shown." );
    lv_label_set_long_mode( note, LV_LABEL_LONG_WRAP );
    lv_obj_set_width( note, LV_PCT( 100 ) );

    lv_obj_t *recent_button =
        ui_button( body, LV_SYMBOL_LIST, "Recent packets", UI_BUTTON_SECONDARY, open_recent, NULL );
    lv_obj_set_width( recent_button, LV_PCT( 100 ) );
    lv_obj_t *band =
        ui_button( body, LV_SYMBOL_GPS, "Band scan", UI_BUTTON_SECONDARY, open_band, NULL );
    lv_obj_set_width( band, LV_PCT( 100 ) );
    lv_obj_t *clear = ui_button(
        body, LV_SYMBOL_REFRESH, "Clear node list", UI_BUTTON_SECONDARY, clear_clicked, NULL );
    lv_obj_set_width( clear, LV_PCT( 100 ) );
    settings_refresh( NULL );
}
