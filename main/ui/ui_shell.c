/**
    ui_shell.c : Hotspotter application shell
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "ui_shell.h"

#include "lvgl_port.h"
#include "ui_theme.h"
#include "ui_views.h"

#include "services/capture/capture_service.h"
#include "services/gps/gps.h"
#include "services/home/home_service.h"
#include "services/input/input.h"
#include "services/power/battery.h"
#include "services/storage/storage.h"
#include "services/time/time_service.h"
#include "services/upload/upload_service.h"

#include "esp_timer.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#define UI_REFRESH_INTERVAL_US 250000LL
#define UI_STATUS_INTERVAL_US 500000LL
#define UI_PAGE_MAX 6U
#define UI_PAGE_TITLE_MAX 40U
#define UI_TOAST_MS 2600U
#define UI_ANIM_MS 160U

typedef struct
{
    lv_obj_t *root;
    lv_obj_t *title;
    lv_obj_t *actions;
    lv_obj_t *body;
    lv_group_t *group;
    ui_page_refresh_t refresh;
    ui_page_refresh_t closed;
    void *context;
    char title_text[ UI_PAGE_TITLE_MAX ];
} ui_page_t;

static const ui_view_t *const views[ UI_VIEW_COUNT ] = {
    &ui_view_nearby,
    &ui_view_hotspots,
    &ui_view_capture,
    &ui_view_lora,
    &ui_view_sync,
    &ui_view_system,
};

static lv_obj_t *screen;
static lv_obj_t *content;
static lv_obj_t *view_roots[ UI_VIEW_COUNT ];
static lv_group_t *view_groups[ UI_VIEW_COUNT ];
static lv_obj_t *dock_buttons[ UI_VIEW_COUNT ];
static lv_obj_t *dock_indicator;
static ui_view_id_t current_view;

static lv_obj_t *status_clock;
static lv_obj_t *status_title;
static lv_obj_t *status_lock;
static lv_obj_t *status_home;
static lv_obj_t *status_sync;
static lv_obj_t *status_rec;
static lv_obj_t *status_gps;
static lv_obj_t *status_sd;
static lv_obj_t *status_battery;

static ui_page_t pages[ UI_PAGE_MAX ];
static size_t page_count;
static bool pop_requested;

static lv_obj_t *toast;
static lv_timer_t *toast_timer;

static int64_t last_refresh_us;
static int64_t last_status_us;
static bool locked_shown;

/* ---------- focus groups ---------- */

static lv_group_t *active_group( void )
{
    return 0U < page_count ? pages[ page_count - 1U ].group : view_groups[ current_view ];
}

static void activate_group( lv_group_t *a_group )
{
    lv_group_set_default( a_group );
    lv_indev_set_group( lvgl_port_keypad(), a_group );
}

void ui_focusable( lv_obj_t *a_object )
{
    if( NULL == a_object )
        return;
    lv_group_t *group = lv_group_get_default();
    if( NULL != group && NULL == lv_obj_get_group( a_object ) )
        lv_group_add_obj( group, a_object );
    lv_obj_add_flag( a_object, LV_OBJ_FLAG_SCROLL_ON_FOCUS );
    lv_obj_set_style_outline_color( a_object, UI_COLOR_BLUE, LV_STATE_FOCUS_KEY );
    lv_obj_set_style_outline_width( a_object, 2, LV_STATE_FOCUS_KEY );
    lv_obj_set_style_outline_pad( a_object, -1, LV_STATE_FOCUS_KEY );
}

/* ---------- status bar ---------- */

static lv_obj_t *status_icon( lv_obj_t *a_parent, const char *a_text )
{
    lv_obj_t *label = ui_label( a_parent, UI_FONT_SMALL, UI_COLOR_MUTED, a_text );
    lv_obj_add_flag( label, LV_OBJ_FLAG_HIDDEN );
    return label;
}

static void build_status_bar( void )
{
    lv_obj_t *bar = lv_obj_create( screen );
    lv_obj_remove_style_all( bar );
    lv_obj_set_size( bar, UI_SCREEN_WIDTH, UI_STATUS_HEIGHT );
    lv_obj_set_pos( bar, 0, 0 );
    lv_obj_set_style_bg_color( bar, lv_color_hex( 0x070B0F ), 0 );
    lv_obj_set_style_bg_opa( bar, LV_OPA_COVER, 0 );
    lv_obj_set_style_pad_hor( bar, 6, 0 );
    lv_obj_remove_flag( bar, LV_OBJ_FLAG_SCROLLABLE );

    status_clock = ui_label( bar, UI_FONT_SMALL, UI_COLOR_TEXT, "--:--" );
    lv_obj_align( status_clock, LV_ALIGN_LEFT_MID, 0, 0 );
    status_title = ui_label( bar, UI_FONT_SMALL, UI_COLOR_GREEN, "" );
    ui_label_one_line( status_title );
    lv_obj_set_width( status_title, 100 );
    lv_obj_align( status_title, LV_ALIGN_LEFT_MID, 42, 0 );

    lv_obj_t *icons = lv_obj_create( bar );
    lv_obj_remove_style_all( icons );
    lv_obj_set_size( icons, 220, UI_STATUS_HEIGHT );
    lv_obj_align( icons, LV_ALIGN_RIGHT_MID, 0, 0 );
    lv_obj_set_flex_flow( icons, LV_FLEX_FLOW_ROW );
    lv_obj_set_flex_align( icons, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER );
    lv_obj_set_style_pad_column( icons, 7, 0 );
    lv_obj_remove_flag( icons, LV_OBJ_FLAG_SCROLLABLE );

    status_lock = status_icon( icons, "LOCK" );
    status_home = status_icon( icons, LV_SYMBOL_HOME );
    status_sync = status_icon( icons, LV_SYMBOL_UPLOAD );
    status_rec = status_icon( icons, LV_SYMBOL_EYE_OPEN );
    status_gps = status_icon( icons, LV_SYMBOL_GPS );
    status_sd = status_icon( icons, LV_SYMBOL_SD_CARD );
    status_battery = status_icon( icons, LV_SYMBOL_BATTERY_FULL );
}

static void show_icon( lv_obj_t *a_icon, bool a_visible )
{
    if( a_visible == lv_obj_has_flag( a_icon, LV_OBJ_FLAG_HIDDEN ) )
    {
        if( a_visible )
            lv_obj_remove_flag( a_icon, LV_OBJ_FLAG_HIDDEN );
        else
            lv_obj_add_flag( a_icon, LV_OBJ_FLAG_HIDDEN );
    }
}

static const char *battery_symbol( uint8_t a_percent )
{
    if( a_percent >= 85U )
        return LV_SYMBOL_BATTERY_FULL;
    if( a_percent >= 60U )
        return LV_SYMBOL_BATTERY_3;
    if( a_percent >= 35U )
        return LV_SYMBOL_BATTERY_2;
    if( a_percent >= 12U )
        return LV_SYMBOL_BATTERY_1;
    return LV_SYMBOL_BATTERY_EMPTY;
}

static void refresh_status_bar( void )
{
    time_t now = 0;
    if( time_service_get( &now ) )
    {
        struct tm local = { 0 };
        localtime_r( &now, &local );
        ui_label_setf( status_clock, "%02d:%02d", local.tm_hour, local.tm_min );
    }
    else
        ui_label_set( status_clock, "--:--" );

    ui_label_set( status_title, ui_page_title() );

    const bool locked = input_locked();
    show_icon( status_lock, locked );
    if( locked )
        ui_label_color( status_lock, UI_COLOR_YELLOW );
    if( locked != locked_shown )
    {
        locked_shown = locked;
        ui_toast( locked ? "Input locked - hold trackball to unlock" : "Input unlocked",
                  locked ? UI_COLOR_YELLOW : UI_COLOR_GREEN );
    }

    home_status_t home;
    home_service_status( &home );
    show_icon( status_home, home.present );
    ui_label_color( status_home, home.waiting_battery ? UI_COLOR_YELLOW : UI_COLOR_PURPLE );

    upload_status_t upload;
    upload_service_status( &upload );
    const bool syncing = upload_service_active();
    show_icon( status_sync, syncing );
    if( syncing )
    {
        const bool blink = 0 != ( ( esp_timer_get_time() / 500000LL ) & 1 );
        ui_label_color( status_sync,
                        UPLOAD_STATE_RETRY_WAIT == upload.state ? UI_COLOR_YELLOW
                        : blink                                 ? UI_COLOR_BLUE
                                                                : UI_COLOR_TEXT );
    }

    capture_status_t capture;
    capture_service_status( &capture );
    const bool recording = CAPTURE_STATE_RECORDING == capture.state;
    show_icon( status_rec, CAPTURE_STATE_OFF != capture.state );
    if( recording )
    {
        const bool blink = 0 != ( ( esp_timer_get_time() / 700000LL ) & 1 );
        ui_label_color( status_rec, blink ? UI_COLOR_RED : lv_color_hex( 0x8A2A2E ) );
    }
    else
        ui_label_color( status_rec,
                        CAPTURE_STATE_ERROR == capture.state ? UI_COLOR_ORANGE : UI_COLOR_DIM );

    gps_snapshot_t gps = { 0 };
    const bool gps_present = gps_snapshot_get( &gps ) && gps.available;
    show_icon( status_gps, true );
    if( gps_present && gps.location_valid )
    {
        ui_label_setf( status_gps, LV_SYMBOL_GPS "%u", gps.satellites );
        ui_label_color( status_gps, UI_COLOR_GREEN );
    }
    else
    {
        ui_label_set( status_gps, LV_SYMBOL_GPS );
        ui_label_color( status_gps, gps_present ? UI_COLOR_YELLOW : UI_COLOR_DIM );
    }

    show_icon( status_sd, true );
    ui_label_color( status_sd,
                    !storage_is_available()  ? UI_COLOR_DIM
                    : storage_is_encrypted() ? UI_COLOR_GREEN
                                             : UI_COLOR_YELLOW );

    battery_status_t battery = { 0 };
    show_icon( status_battery, true );
    if( battery_get_status( &battery ) && battery.available )
    {
        ui_label_setf(
            status_battery, "%s %u%%", battery_symbol( battery.percentage ), battery.percentage );
        ui_label_color( status_battery,
                        battery.percentage <= 15U   ? UI_COLOR_RED
                        : battery.percentage <= 30U ? UI_COLOR_YELLOW
                                                    : UI_COLOR_TEXT );
    }
    else
    {
        ui_label_set( status_battery, LV_SYMBOL_BATTERY_EMPTY );
        ui_label_color( status_battery, UI_COLOR_DIM );
    }
}

/* ---------- dock ---------- */

static void dock_clicked( lv_event_t *a_event )
{
    ui_shell_show( (ui_view_id_t)(intptr_t)lv_event_get_user_data( a_event ) );
}

static void build_dock( void )
{
    lv_obj_t *dock = lv_obj_create( screen );
    lv_obj_remove_style_all( dock );
    lv_obj_set_size( dock, UI_SCREEN_WIDTH, UI_DOCK_HEIGHT );
    lv_obj_set_pos( dock, 0, UI_SCREEN_HEIGHT - UI_DOCK_HEIGHT );
    lv_obj_set_style_bg_color( dock, lv_color_hex( 0x070B0F ), 0 );
    lv_obj_set_style_bg_opa( dock, LV_OPA_COVER, 0 );
    lv_obj_set_style_border_side( dock, LV_BORDER_SIDE_TOP, 0 );
    lv_obj_set_style_border_color( dock, UI_COLOR_BORDER, 0 );
    lv_obj_set_style_border_width( dock, 1, 0 );
    lv_obj_remove_flag( dock, LV_OBJ_FLAG_SCROLLABLE );

    const int width = UI_SCREEN_WIDTH / UI_VIEW_COUNT;
    for( int index = 0; index < (int)UI_VIEW_COUNT; ++index )
    {
        lv_obj_t *button = lv_obj_create( dock );
        lv_obj_remove_style_all( button );
        lv_obj_set_size( button, width, UI_DOCK_HEIGHT );
        lv_obj_set_pos( button, index * width, 0 );
        lv_obj_add_flag( button, LV_OBJ_FLAG_CLICKABLE );
        lv_obj_remove_flag( button, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICK_FOCUSABLE );
        lv_obj_set_style_bg_color( button, UI_COLOR_SURFACE_HI, LV_STATE_PRESSED );
        lv_obj_set_style_bg_opa( button, LV_OPA_COVER, LV_STATE_PRESSED );
        lv_obj_add_event_cb( button, dock_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)index );

        lv_obj_t *icon = ui_label( button, UI_FONT_TITLE, UI_COLOR_MUTED, views[ index ]->symbol );
        lv_obj_align( icon, LV_ALIGN_TOP_MID, 0, 5 );
        lv_obj_t *name = ui_label( button, UI_FONT_SMALL, UI_COLOR_MUTED, views[ index ]->name );
        lv_obj_align( name, LV_ALIGN_BOTTOM_MID, 0, -2 );
        lv_obj_set_style_text_font( name, &lv_font_montserrat_12, 0 );
        dock_buttons[ index ] = button;
    }

    dock_indicator = lv_obj_create( dock );
    lv_obj_remove_style_all( dock_indicator );
    lv_obj_set_size( dock_indicator, 28, 3 );
    lv_obj_set_style_radius( dock_indicator, 2, 0 );
    lv_obj_set_style_bg_color( dock_indicator, UI_COLOR_GREEN, 0 );
    lv_obj_set_style_bg_opa( dock_indicator, LV_OPA_COVER, 0 );
}

static void indicator_x( void *a_object, int32_t a_value )
{
    lv_obj_set_x( a_object, a_value );
}

static void update_dock( bool a_animate )
{
    const int width = UI_SCREEN_WIDTH / UI_VIEW_COUNT;
    for( int index = 0; index < (int)UI_VIEW_COUNT; ++index )
    {
        const lv_color_t color = index == (int)current_view ? UI_COLOR_GREEN : UI_COLOR_MUTED;
        ui_label_color( lv_obj_get_child( dock_buttons[ index ], 0 ), color );
        ui_label_color( lv_obj_get_child( dock_buttons[ index ], 1 ), color );
    }
    const int32_t target = (int32_t)current_view * width + ( width - 28 ) / 2;
    if( !a_animate )
    {
        lv_obj_set_x( dock_indicator, target );
        return;
    }
    lv_anim_t animation;
    lv_anim_init( &animation );
    lv_anim_set_var( &animation, dock_indicator );
    lv_anim_set_exec_cb( &animation, indicator_x );
    lv_anim_set_values( &animation, lv_obj_get_x( dock_indicator ), target );
    lv_anim_set_duration( &animation, UI_ANIM_MS );
    lv_anim_set_path_cb( &animation, lv_anim_path_ease_out );
    lv_anim_start( &animation );
}

/* ---------- views ---------- */

static void translate_x( void *a_object, int32_t a_value )
{
    lv_obj_set_style_translate_x( a_object, a_value, 0 );
}

static void slide_in( lv_obj_t *a_object, int32_t a_from_x )
{
    lv_obj_set_style_translate_x( a_object, a_from_x, 0 );
    lv_obj_set_style_opa( a_object, LV_OPA_40, 0 );
    lv_obj_fade_in( a_object, UI_ANIM_MS, 0 );
    lv_anim_t animation;
    lv_anim_init( &animation );
    lv_anim_set_var( &animation, a_object );
    lv_anim_set_exec_cb( &animation, translate_x );
    lv_anim_set_values( &animation, a_from_x, 0 );
    lv_anim_set_duration( &animation, UI_ANIM_MS );
    lv_anim_set_path_cb( &animation, lv_anim_path_ease_out );
    lv_anim_start( &animation );
}

static void close_all_pages( void );

void ui_shell_show( ui_view_id_t a_view )
{
    if( a_view >= UI_VIEW_COUNT )
        return;
    close_all_pages();
    if( a_view == current_view )
        return;
    const int direction = (int)a_view > (int)current_view ? 1 : -1;
    lv_obj_add_flag( view_roots[ current_view ], LV_OBJ_FLAG_HIDDEN );
    current_view = a_view;
    lv_obj_remove_flag( view_roots[ current_view ], LV_OBJ_FLAG_HIDDEN );
    slide_in( view_roots[ current_view ], direction * 24 );
    activate_group( view_groups[ current_view ] );
    update_dock( true );
    if( NULL != views[ current_view ]->refresh )
        views[ current_view ]->refresh();
}

ui_view_id_t ui_shell_current( void )
{
    return current_view;
}

const char *ui_shell_view_name( ui_view_id_t a_view )
{
    return a_view < UI_VIEW_COUNT ? views[ a_view ]->name : NULL;
}

/* ---------- pages ---------- */

static void page_back_clicked( lv_event_t *a_event )
{
    (void)a_event;
    ui_page_pop();
}

lv_obj_t *ui_page_push( const char *a_title, ui_page_refresh_t a_refresh, void *a_context )
{
    if( page_count >= UI_PAGE_MAX )
        return NULL;
    ui_page_t *page = &pages[ page_count ];
    memset( page, 0, sizeof( *page ) );
    snprintf( page->title_text, sizeof( page->title_text ), "%s", NULL != a_title ? a_title : "" );
    page->refresh = a_refresh;
    page->context = a_context;
    page->group = lv_group_create();
    lv_group_set_wrap( page->group, false );
    activate_group( page->group );

    page->root = lv_obj_create( screen );
    lv_obj_remove_style_all( page->root );
    lv_obj_set_size( page->root, UI_SCREEN_WIDTH, UI_PAGE_HEIGHT );
    lv_obj_set_pos( page->root, 0, UI_STATUS_HEIGHT );
    lv_obj_set_style_bg_color( page->root, UI_COLOR_BG, 0 );
    lv_obj_set_style_bg_opa( page->root, LV_OPA_COVER, 0 );
    lv_obj_remove_flag( page->root, LV_OBJ_FLAG_SCROLLABLE );

    lv_obj_t *header = lv_obj_create( page->root );
    lv_obj_remove_style_all( header );
    lv_obj_set_size( header, UI_SCREEN_WIDTH, UI_PAGE_HEADER_HEIGHT );
    lv_obj_set_style_bg_color( header, UI_COLOR_SURFACE, 0 );
    lv_obj_set_style_bg_opa( header, LV_OPA_COVER, 0 );
    lv_obj_set_style_border_side( header, LV_BORDER_SIDE_BOTTOM, 0 );
    lv_obj_set_style_border_color( header, UI_COLOR_BORDER, 0 );
    lv_obj_set_style_border_width( header, 1, 0 );
    lv_obj_remove_flag( header, LV_OBJ_FLAG_SCROLLABLE );

    lv_obj_t *back = lv_button_create( header );
    lv_obj_remove_style_all( back );
    lv_obj_set_size( back, 40, UI_PAGE_HEADER_HEIGHT );
    lv_obj_set_style_bg_color( back, UI_COLOR_SURFACE_HI, LV_STATE_PRESSED );
    lv_obj_set_style_bg_opa( back, LV_OPA_COVER, LV_STATE_PRESSED );
    lv_obj_remove_flag( back, LV_OBJ_FLAG_CLICK_FOCUSABLE );
    lv_group_remove_obj( back );
    lv_obj_add_event_cb( back, page_back_clicked, LV_EVENT_CLICKED, NULL );
    lv_obj_t *back_icon = ui_label( back, UI_FONT_TITLE, UI_COLOR_GREEN, LV_SYMBOL_LEFT );
    lv_obj_center( back_icon );

    page->title = ui_label( header, UI_FONT_TITLE, UI_COLOR_TEXT, page->title_text );
    ui_label_one_line( page->title );
    lv_obj_set_width( page->title, 180 );
    lv_obj_align( page->title, LV_ALIGN_LEFT_MID, 40, 0 );

    page->actions = lv_obj_create( header );
    lv_obj_remove_style_all( page->actions );
    lv_obj_set_size( page->actions, LV_SIZE_CONTENT, UI_PAGE_HEADER_HEIGHT );
    lv_obj_align( page->actions, LV_ALIGN_RIGHT_MID, -4, 0 );
    lv_obj_set_flex_flow( page->actions, LV_FLEX_FLOW_ROW );
    lv_obj_set_flex_align(
        page->actions, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER );
    lv_obj_set_style_pad_column( page->actions, 4, 0 );
    lv_obj_remove_flag( page->actions, LV_OBJ_FLAG_SCROLLABLE );

    lv_obj_t *body_holder = lv_obj_create( page->root );
    lv_obj_remove_style_all( body_holder );
    lv_obj_set_size( body_holder, UI_SCREEN_WIDTH, UI_PAGE_HEIGHT - UI_PAGE_HEADER_HEIGHT );
    lv_obj_set_pos( body_holder, 0, UI_PAGE_HEADER_HEIGHT );
    lv_obj_remove_flag( body_holder, LV_OBJ_FLAG_SCROLLABLE );
    page->body = ui_scroll_column( body_holder );

    ++page_count;
    slide_in( page->root, 40 );
    return page->body;
}

lv_obj_t *ui_page_action( const char *a_symbol, lv_event_cb_t a_callback, void *a_context )
{
    if( 0U == page_count )
        return NULL;
    lv_obj_t *button = ui_button( pages[ page_count - 1U ].actions,
                                  a_symbol,
                                  NULL,
                                  UI_BUTTON_SECONDARY,
                                  a_callback,
                                  a_context );
    lv_obj_set_size( button, 36, 26 );
    lv_obj_set_style_pad_hor( button, 0, 0 );
    return button;
}

void ui_page_set_title( const char *a_title )
{
    if( 0U == page_count )
        return;
    ui_page_t *page = &pages[ page_count - 1U ];
    snprintf( page->title_text, sizeof( page->title_text ), "%s", NULL != a_title ? a_title : "" );
    ui_label_set( page->title, page->title_text );
}

void ui_page_on_close( ui_page_refresh_t a_closed )
{
    if( 0U < page_count )
        pages[ page_count - 1U ].closed = a_closed;
}

static void destroy_top_page( void )
{
    if( 0U == page_count )
        return;
    ui_page_t *page = &pages[ --page_count ];
    if( NULL != page->closed )
        page->closed( page->context );
    lv_obj_delete( page->root );
    lv_group_delete( page->group );
    memset( page, 0, sizeof( *page ) );
    activate_group( active_group() );
}

void ui_page_pop( void )
{
    /* Deferred: the caller may be an event callback of an object on this page. */
    if( 0U < page_count )
        pop_requested = true;
}

static void close_all_pages( void )
{
    pop_requested = false;
    while( 0U < page_count )
        destroy_top_page();
}

size_t ui_page_depth( void )
{
    return page_count;
}

const char *ui_page_title( void )
{
    return 0U < page_count ? pages[ page_count - 1U ].title_text : views[ current_view ]->name;
}

/* ---------- toast ---------- */

static void toast_expired( lv_timer_t *a_timer )
{
    (void)a_timer;
    if( NULL != toast )
        lv_obj_fade_out( toast, 300, 0 );
    toast_timer = NULL;
}

void ui_toast( const char *a_text, lv_color_t a_color )
{
    if( NULL == toast )
    {
        toast = lv_label_create( lv_layer_top() );
        lv_obj_set_style_bg_color( toast, lv_color_hex( 0x1B2530 ), 0 );
        lv_obj_set_style_bg_opa( toast, LV_OPA_COVER, 0 );
        lv_obj_set_style_radius( toast, 12, 0 );
        lv_obj_set_style_pad_hor( toast, 12, 0 );
        lv_obj_set_style_pad_ver( toast, 6, 0 );
        lv_obj_set_style_border_width( toast, 1, 0 );
        lv_obj_set_style_text_font( toast, UI_FONT_SMALL, 0 );
        lv_obj_set_style_max_width( toast, 296, 0 );
        lv_label_set_long_mode( toast, LV_LABEL_LONG_WRAP );
        lv_obj_remove_flag( toast, LV_OBJ_FLAG_CLICKABLE );
    }
    lv_label_set_text( toast, a_text );
    lv_obj_set_style_text_color( toast, a_color, 0 );
    lv_obj_set_style_border_color( toast, a_color, 0 );
    lv_obj_align( toast, LV_ALIGN_BOTTOM_MID, 0, -( UI_DOCK_HEIGHT + 6 ) );
    lv_obj_remove_flag( toast, LV_OBJ_FLAG_HIDDEN );
    lv_obj_fade_in( toast, 150, 0 );
    if( NULL != toast_timer )
        lv_timer_reset( toast_timer );
    else
    {
        toast_timer = lv_timer_create( toast_expired, UI_TOAST_MS, NULL );
        lv_timer_set_repeat_count( toast_timer, 1 );
    }
}

/* ---------- input routing ---------- */

static bool focused_takes_left_right( void )
{
    lv_group_t *group = active_group();
    lv_obj_t *focused = NULL != group ? lv_group_get_focused( group ) : NULL;
    if( NULL == focused )
        return false;
    return lv_obj_has_flag( focused, UI_FLAG_TAKES_LEFT_RIGHT ) ||
           lv_obj_check_type( focused, &lv_slider_class ) ||
           lv_obj_check_type( focused, &lv_textarea_class );
}

static bool focused_is_text( void )
{
    lv_group_t *group = active_group();
    lv_obj_t *focused = NULL != group ? lv_group_get_focused( group ) : NULL;
    return NULL != focused && lv_obj_check_type( focused, &lv_textarea_class );
}

static void go_back( void )
{
    if( 0U < page_count )
        ui_page_pop();
    else if( UI_VIEW_NEARBY != current_view )
        ui_shell_show( UI_VIEW_NEARBY );
}

static void step_view( int a_direction )
{
    const int next = ( (int)current_view + a_direction + (int)UI_VIEW_COUNT ) % (int)UI_VIEW_COUNT;
    ui_shell_show( (ui_view_id_t)next );
}

static void route_character( uint32_t a_character )
{
    if( '\b' == a_character || 0x7FU == a_character )
    {
        if( focused_is_text() )
            (void)lvgl_port_send_key( LV_KEY_BACKSPACE );
        else
            go_back();
        return;
    }
    if( '\r' == a_character || '\n' == a_character )
    {
        (void)lvgl_port_send_key( LV_KEY_ENTER );
        return;
    }
    if( focused_is_text() )
    {
        if( a_character >= 0x20U && a_character < 0x7FU )
            (void)lvgl_port_send_key( a_character );
        return;
    }
    /* Shortcuts outside text fields: 1-5 jump to a view; space selects. */
    if( 0U == page_count && a_character >= '1' && a_character < '1' + UI_VIEW_COUNT )
        ui_shell_show( (ui_view_id_t)( a_character - '1' ) );
    else if( ' ' == a_character )
        (void)lvgl_port_send_key( LV_KEY_ENTER );
    else if( 0U == page_count && NULL != views[ current_view ]->typed )
        (void)views[ current_view ]->typed( a_character );
}

/*
 * Trackball up/down moves focus. When focus cannot move (no focusable item beyond, as on a
 * detail page ending in plain text), the next poll scrolls the content instead.
 */
static int pending_scroll_direction;
static lv_obj_t *pending_scroll_focus;
static bool pending_scroll_checked;

static lv_obj_t *content_scroller( lv_obj_t *a_start )
{
    for( lv_obj_t *object = a_start; NULL != object; object = lv_obj_get_parent( object ) )
    {
        if( lv_obj_has_flag( object, LV_OBJ_FLAG_SCROLLABLE ) &&
            ( lv_obj_get_scroll_top( object ) > 0 || lv_obj_get_scroll_bottom( object ) > 0 ) )
            return object;
    }
    return NULL;
}

static lv_obj_t *first_scroller( lv_obj_t *a_root )
{
    if( NULL == a_root )
        return NULL;
    if( lv_obj_has_flag( a_root, LV_OBJ_FLAG_SCROLLABLE ) &&
        ( lv_obj_get_scroll_top( a_root ) > 0 || lv_obj_get_scroll_bottom( a_root ) > 0 ) )
        return a_root;
    const uint32_t count = lv_obj_get_child_count( a_root );
    for( uint32_t index = 0U; index < count; ++index )
    {
        lv_obj_t *found = first_scroller( lv_obj_get_child( a_root, (int32_t)index ) );
        if( NULL != found )
            return found;
    }
    return NULL;
}

static void request_focus_move( int a_direction )
{
    lv_group_t *group = active_group();
    pending_scroll_focus = NULL != group ? lv_group_get_focused( group ) : NULL;
    pending_scroll_direction = a_direction;
    pending_scroll_checked = false;
    (void)lvgl_port_send_key( a_direction < 0 ? LV_KEY_PREV : LV_KEY_NEXT );
}

static void apply_pending_scroll( void )
{
    if( 0 == pending_scroll_direction )
        return;
    /* Give LVGL one cycle to move focus first. */
    if( !pending_scroll_checked )
    {
        pending_scroll_checked = true;
        return;
    }
    const int direction = pending_scroll_direction;
    pending_scroll_direction = 0;
    lv_group_t *group = active_group();
    lv_obj_t *focused = NULL != group ? lv_group_get_focused( group ) : NULL;
    if( focused != pending_scroll_focus && NULL != focused )
        return;
    lv_obj_t *root = 0U < page_count ? pages[ page_count - 1U ].body : view_roots[ current_view ];
    lv_obj_t *scroller = NULL != focused ? content_scroller( focused ) : NULL;
    if( NULL == scroller )
        scroller = first_scroller( root );
    if( NULL != scroller )
        lv_obj_scroll_by_bounded( scroller, 0, direction < 0 ? 48 : -48, LV_ANIM_ON );
}

static void route_input( const input_event_t *a_event )
{
    switch( a_event->type )
    {
        case INPUT_UP:
            request_focus_move( -1 );
            break;
        case INPUT_DOWN:
            request_focus_move( 1 );
            break;
        case INPUT_LEFT:
            if( focused_takes_left_right() )
                (void)lvgl_port_send_key( LV_KEY_LEFT );
            else if( 0U == page_count )
                step_view( -1 );
            else
                go_back();
            break;
        case INPUT_RIGHT:
            if( focused_takes_left_right() )
                (void)lvgl_port_send_key( LV_KEY_RIGHT );
            else if( 0U == page_count )
                step_view( 1 );
            break;
        case INPUT_SELECT:
            (void)lvgl_port_send_key( LV_KEY_ENTER );
            break;
        case INPUT_LONG_SELECT:
        case INPUT_BACK:
            go_back();
            break;
        case INPUT_CHARACTER:
            route_character( (uint32_t)a_event->value );
            break;
        case INPUT_NONE:
        default:
            break;
    }
}

/* ---------- lifecycle ---------- */

esp_err_t ui_shell_init( void )
{
    ui_theme_init();
    screen = lv_screen_active();
    ui_theme_screen( screen );

    content = lv_obj_create( screen );
    lv_obj_remove_style_all( content );
    lv_obj_set_size( content, UI_SCREEN_WIDTH, UI_CONTENT_HEIGHT );
    lv_obj_set_pos( content, 0, UI_STATUS_HEIGHT );
    lv_obj_remove_flag( content, LV_OBJ_FLAG_SCROLLABLE );

    for( int index = 0; index < (int)UI_VIEW_COUNT; ++index )
    {
        view_groups[ index ] = lv_group_create();
        lv_group_set_wrap( view_groups[ index ], false );
        activate_group( view_groups[ index ] );
        view_roots[ index ] = ui_container( content );
        views[ index ]->create( view_roots[ index ] );
        if( index != 0 )
            lv_obj_add_flag( view_roots[ index ], LV_OBJ_FLAG_HIDDEN );
    }

    build_status_bar();
    build_dock();
    current_view = UI_VIEW_NEARBY;
    activate_group( view_groups[ current_view ] );
    update_dock( false );
    input_set_trackball_enabled( true );
    input_primary_select_resume();
    refresh_status_bar();
    return ESP_OK;
}

void ui_shell_request_refresh( void )
{
    last_refresh_us = 0;
}

void ui_shell_poll( void )
{
    apply_pending_scroll();
    input_event_t event;
    while( input_get( &event ) )
    {
        if( !input_locked() )
            route_input( &event );
    }

    if( pop_requested )
    {
        pop_requested = false;
        destroy_top_page();
    }

    const int64_t now = esp_timer_get_time();
    if( now - last_status_us >= UI_STATUS_INTERVAL_US )
    {
        last_status_us = now;
        refresh_status_bar();
    }
    if( now - last_refresh_us >= UI_REFRESH_INTERVAL_US )
    {
        last_refresh_us = now;
        if( 0U < page_count )
        {
            ui_page_t *page = &pages[ page_count - 1U ];
            if( NULL != page->refresh )
                page->refresh( page->context );
        }
        else if( NULL != views[ current_view ]->refresh )
            views[ current_view ]->refresh();
    }
}
