/**
    ui_theme.c : Hotspotter LVGL theme and widget kit
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "ui_theme.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define UI_RADIUS_CARD 10
#define UI_RADIUS_BUTTON 8
#define SIGNAL_BAR_COUNT 4

static lv_style_t style_focus;
static bool initialized;

void ui_theme_init( void )
{
    if( initialized )
        return;
    lv_display_t *display = lv_display_get_default();
    lv_theme_t *theme =
        lv_theme_default_init( display, UI_COLOR_GREEN, UI_COLOR_BLUE, true, UI_FONT_BODY );
    lv_display_set_theme( display, theme );

    lv_style_init( &style_focus );
    lv_style_set_outline_color( &style_focus, UI_COLOR_BLUE );
    lv_style_set_outline_width( &style_focus, 2 );
    lv_style_set_outline_pad( &style_focus, 1 );
    lv_style_set_outline_opa( &style_focus, LV_OPA_COVER );
    initialized = true;
}

void ui_theme_screen( lv_obj_t *a_screen )
{
    lv_obj_set_style_bg_color( a_screen, UI_COLOR_BG, 0 );
    lv_obj_set_style_bg_opa( a_screen, LV_OPA_COVER, 0 );
    lv_obj_set_style_text_color( a_screen, UI_COLOR_TEXT, 0 );
    lv_obj_remove_flag( a_screen, LV_OBJ_FLAG_SCROLLABLE );
}

lv_obj_t *ui_container( lv_obj_t *a_parent )
{
    lv_obj_t *object = lv_obj_create( a_parent );
    lv_obj_remove_style_all( object );
    lv_obj_set_size( object, LV_PCT( 100 ), LV_PCT( 100 ) );
    lv_obj_remove_flag( object, LV_OBJ_FLAG_SCROLLABLE );
    return object;
}

lv_obj_t *ui_scroll_column( lv_obj_t *a_parent )
{
    lv_obj_t *column = lv_obj_create( a_parent );
    lv_obj_remove_style_all( column );
    lv_obj_set_size( column, LV_PCT( 100 ), LV_PCT( 100 ) );
    lv_obj_set_flex_flow( column, LV_FLEX_FLOW_COLUMN );
    lv_obj_set_style_pad_all( column, 6, 0 );
    lv_obj_set_style_pad_row( column, 6, 0 );
    lv_obj_set_scroll_dir( column, LV_DIR_VER );
    lv_obj_set_scrollbar_mode( column, LV_SCROLLBAR_MODE_ACTIVE );
    lv_obj_set_style_width( column, 3, LV_PART_SCROLLBAR );
    lv_obj_set_style_bg_color( column, UI_COLOR_DIM, LV_PART_SCROLLBAR );
    lv_obj_set_style_bg_opa( column, LV_OPA_70, LV_PART_SCROLLBAR );
    return column;
}

lv_obj_t *ui_card( lv_obj_t *a_parent )
{
    lv_obj_t *card = lv_obj_create( a_parent );
    lv_obj_remove_style_all( card );
    lv_obj_set_width( card, LV_PCT( 100 ) );
    lv_obj_set_height( card, LV_SIZE_CONTENT );
    lv_obj_set_style_bg_color( card, UI_COLOR_SURFACE, 0 );
    lv_obj_set_style_bg_opa( card, LV_OPA_COVER, 0 );
    lv_obj_set_style_radius( card, UI_RADIUS_CARD, 0 );
    lv_obj_set_style_border_color( card, UI_COLOR_BORDER, 0 );
    lv_obj_set_style_border_width( card, 1, 0 );
    lv_obj_set_style_border_opa( card, LV_OPA_60, 0 );
    lv_obj_set_style_pad_all( card, 8, 0 );
    lv_obj_set_style_pad_row( card, 4, 0 );
    lv_obj_set_flex_flow( card, LV_FLEX_FLOW_COLUMN );
    lv_obj_remove_flag( card, LV_OBJ_FLAG_SCROLLABLE );
    return card;
}

lv_obj_t *
ui_label( lv_obj_t *a_parent, const lv_font_t *a_font, lv_color_t a_color, const char *a_text )
{
    lv_obj_t *label = lv_label_create( a_parent );
    lv_obj_set_style_text_font( label, a_font, 0 );
    lv_obj_set_style_text_color( label, a_color, 0 );
    lv_label_set_text( label, NULL != a_text ? a_text : "" );
    return label;
}

void ui_label_one_line( lv_obj_t *a_label )
{
    lv_label_set_long_mode( a_label, LV_LABEL_LONG_DOT );
    const lv_font_t *font = lv_obj_get_style_text_font( a_label, 0 );
    lv_obj_set_height( a_label, NULL != font ? lv_font_get_line_height( font ) : 16 );
}

lv_obj_t *ui_section( lv_obj_t *a_parent, const char *a_title )
{
    lv_obj_t *label = ui_label( a_parent, UI_FONT_SMALL, UI_COLOR_MUTED, a_title );
    lv_obj_set_style_text_letter_space( label, 1, 0 );
    lv_obj_set_style_pad_top( label, 4, 0 );
    lv_obj_set_style_pad_left( label, 4, 0 );
    return label;
}

lv_obj_t *ui_pill( lv_obj_t *a_parent, const char *a_text, lv_color_t a_color )
{
    lv_obj_t *label = lv_label_create( a_parent );
    lv_obj_set_style_text_font( label, UI_FONT_SMALL, 0 );
    lv_obj_set_style_radius( label, LV_RADIUS_CIRCLE, 0 );
    lv_obj_set_style_pad_hor( label, 7, 0 );
    lv_obj_set_style_pad_ver( label, 2, 0 );
    lv_obj_set_style_bg_opa( label, LV_OPA_20, 0 );
    ui_pill_set( label, a_text, a_color );
    return label;
}

void ui_pill_set( lv_obj_t *a_pill_label, const char *a_text, lv_color_t a_color )
{
    ui_label_set( a_pill_label, a_text );
    ui_label_color( a_pill_label, a_color );
    if( !lv_color_eq( lv_obj_get_style_bg_color( a_pill_label, 0 ), a_color ) )
        lv_obj_set_style_bg_color( a_pill_label, a_color, 0 );
}

static void apply_button_kind( lv_obj_t *a_button, ui_button_kind_t a_kind )
{
    lv_color_t background = UI_COLOR_SURFACE_HI;
    lv_color_t text = UI_COLOR_TEXT;
    lv_opa_t opacity = LV_OPA_COVER;
    switch( a_kind )
    {
        case UI_BUTTON_PRIMARY:
            background = UI_COLOR_GREEN;
            text = lv_color_hex( 0x06210F );
            break;
        case UI_BUTTON_DANGER:
            background = UI_COLOR_RED;
            opacity = LV_OPA_20;
            text = UI_COLOR_RED;
            break;
        case UI_BUTTON_GHOST:
            opacity = LV_OPA_TRANSP;
            text = UI_COLOR_BLUE;
            break;
        case UI_BUTTON_SECONDARY:
        default:
            break;
    }
    lv_obj_set_style_bg_color( a_button, background, 0 );
    lv_obj_set_style_bg_opa( a_button, opacity, 0 );
    lv_obj_set_style_text_color( a_button, text, 0 );
}

lv_obj_t *ui_button( lv_obj_t *a_parent,
                     const char *a_symbol,
                     const char *a_text,
                     ui_button_kind_t a_kind,
                     lv_event_cb_t a_callback,
                     void *a_context )
{
    lv_obj_t *button = lv_button_create( a_parent );
    lv_obj_set_height( button, 32 );
    lv_obj_set_style_radius( button, UI_RADIUS_BUTTON, 0 );
    lv_obj_set_style_shadow_width( button, 0, 0 );
    lv_obj_set_style_pad_hor( button, 10, 0 );
    lv_obj_set_style_pad_ver( button, 0, 0 );
    lv_obj_add_style( button, &style_focus, LV_STATE_FOCUS_KEY );
    apply_button_kind( button, a_kind );
    lv_obj_t *label = lv_label_create( button );
    lv_obj_set_style_text_font( label, UI_FONT_BODY, 0 );
    lv_obj_center( label );
    ui_button_set_text( button, a_symbol, a_text );
    if( NULL != a_callback )
        lv_obj_add_event_cb( button, a_callback, LV_EVENT_CLICKED, a_context );
    return button;
}

void ui_button_set_text( lv_obj_t *a_button, const char *a_symbol, const char *a_text )
{
    lv_obj_t *label = lv_obj_get_child( a_button, 0 );
    if( NULL == label )
        return;
    if( NULL != a_symbol && NULL != a_text && '\0' != a_text[ 0 ] )
        ui_label_setf( label, "%s  %s", a_symbol, a_text );
    else if( NULL != a_symbol )
        ui_label_set( label, a_symbol );
    else
        ui_label_set( label, NULL != a_text ? a_text : "" );
}

void ui_set_enabled( lv_obj_t *a_object, bool a_enabled )
{
    if( NULL == a_object )
        return;
    const bool disabled = lv_obj_has_state( a_object, LV_STATE_DISABLED );
    if( disabled == !a_enabled )
        return;
    if( a_enabled )
    {
        lv_obj_remove_state( a_object, LV_STATE_DISABLED );
        lv_obj_set_style_opa( a_object, LV_OPA_COVER, 0 );
    }
    else
    {
        lv_obj_add_state( a_object, LV_STATE_DISABLED );
        lv_obj_set_style_opa( a_object, LV_OPA_40, 0 );
    }
}

static lv_obj_t *plain_row( lv_obj_t *a_parent )
{
    lv_obj_t *row = lv_obj_create( a_parent );
    lv_obj_remove_style_all( row );
    lv_obj_set_width( row, LV_PCT( 100 ) );
    lv_obj_set_height( row, LV_SIZE_CONTENT );
    lv_obj_set_flex_flow( row, LV_FLEX_FLOW_ROW );
    lv_obj_set_flex_align(
        row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER );
    lv_obj_remove_flag( row, LV_OBJ_FLAG_SCROLLABLE );
    return row;
}

lv_obj_t *ui_kv_row( lv_obj_t *a_parent, const char *a_key )
{
    lv_obj_t *row = plain_row( a_parent );
    lv_obj_t *key = ui_label( row, UI_FONT_SMALL, UI_COLOR_MUTED, a_key );
    lv_obj_set_flex_grow( key, 0 );
    lv_obj_t *value = ui_label( row, UI_FONT_SMALL, UI_COLOR_TEXT, "-" );
    ui_label_one_line( value );
    lv_obj_set_width( value, 1 );
    lv_obj_set_flex_grow( value, 1 );
    lv_obj_set_style_pad_left( value, 8, 0 );
    lv_obj_set_style_text_align( value, LV_TEXT_ALIGN_RIGHT, 0 );
    return value;
}

typedef struct
{
    ui_stepper_cb_t callback;
    void *context;
} stepper_binding_t;

static void stepper_deleted( lv_event_t *a_event )
{
    lv_free( lv_event_get_user_data( a_event ) );
}

static void stepper_step( lv_obj_t *a_stepper, int a_direction )
{
    stepper_binding_t *binding = lv_obj_get_user_data( a_stepper );
    if( NULL != binding && NULL != binding->callback &&
        !lv_obj_has_state( a_stepper, LV_STATE_DISABLED ) )
        binding->callback( a_stepper, a_direction, binding->context );
}

static void stepper_button( lv_event_t *a_event )
{
    lv_obj_t *button = lv_event_get_target_obj( a_event );
    const int direction = (int)(intptr_t)lv_event_get_user_data( a_event );
    stepper_step( lv_obj_get_parent( lv_obj_get_parent( button ) ), direction );
}

static void stepper_key( lv_event_t *a_event )
{
    const uint32_t key = lv_event_get_key( a_event );
    lv_obj_t *stepper = lv_event_get_target_obj( a_event );
    if( LV_KEY_LEFT == key )
        stepper_step( stepper, -1 );
    else if( LV_KEY_RIGHT == key || LV_KEY_ENTER == key )
        stepper_step( stepper, 1 );
}

static lv_obj_t *round_icon_button( lv_obj_t *a_parent, const char *a_symbol )
{
    lv_obj_t *button = lv_button_create( a_parent );
    lv_obj_set_size( button, 30, 26 );
    lv_obj_set_style_radius( button, 6, 0 );
    lv_obj_set_style_shadow_width( button, 0, 0 );
    lv_obj_set_style_bg_color( button, UI_COLOR_SURFACE_HI, 0 );
    lv_obj_set_style_pad_all( button, 0, 0 );
    lv_obj_remove_flag( button, LV_OBJ_FLAG_CLICK_FOCUSABLE );
    lv_group_remove_obj( button );
    lv_obj_t *label = ui_label( button, UI_FONT_SMALL, UI_COLOR_TEXT, a_symbol );
    lv_obj_center( label );
    return button;
}

lv_obj_t *
ui_stepper( lv_obj_t *a_parent, const char *a_title, ui_stepper_cb_t a_callback, void *a_context )
{
    lv_obj_t *row = plain_row( a_parent );
    lv_obj_set_style_pad_ver( row, 3, 0 );
    lv_obj_set_style_pad_hor( row, 4, 0 );
    lv_obj_set_style_radius( row, 6, 0 );
    lv_obj_add_flag( row, LV_OBJ_FLAG_CLICKABLE | UI_FLAG_TAKES_LEFT_RIGHT );
    lv_obj_add_style( row, &style_focus, LV_STATE_FOCUS_KEY );
    lv_obj_t *title = ui_label( row, UI_FONT_BODY, UI_COLOR_TEXT, a_title );
    lv_obj_set_flex_grow( title, 1 );
    ui_label_one_line( title );

    /* Fixed geometry: [<] value [>] in 140 x 28, so long titles never squeeze the controls. */
    lv_obj_t *controls = lv_obj_create( row );
    lv_obj_remove_style_all( controls );
    lv_obj_set_size( controls, 140, 28 );
    lv_obj_remove_flag( controls, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE );

    lv_obj_t *minus = round_icon_button( controls, LV_SYMBOL_LEFT );
    lv_obj_align( minus, LV_ALIGN_LEFT_MID, 0, 0 );
    lv_obj_t *value = ui_label( controls, UI_FONT_BODY, UI_COLOR_YELLOW, "-" );
    lv_obj_set_width( value, 76 );
    lv_obj_set_style_text_align( value, LV_TEXT_ALIGN_CENTER, 0 );
    lv_obj_align( value, LV_ALIGN_CENTER, 0, 0 );
    lv_obj_t *plus = round_icon_button( controls, LV_SYMBOL_RIGHT );
    lv_obj_align( plus, LV_ALIGN_RIGHT_MID, 0, 0 );

    stepper_binding_t *binding = lv_malloc( sizeof( *binding ) );
    if( NULL != binding )
    {
        binding->callback = a_callback;
        binding->context = a_context;
    }
    lv_obj_set_user_data( row, binding );
    lv_obj_add_event_cb( row, stepper_deleted, LV_EVENT_DELETE, binding );
    lv_obj_add_event_cb( row, stepper_key, LV_EVENT_KEY, NULL );
    lv_obj_add_event_cb( minus, stepper_button, LV_EVENT_CLICKED, (void *)(intptr_t)-1 );
    lv_obj_add_event_cb( plus, stepper_button, LV_EVENT_CLICKED, (void *)(intptr_t)1 );
    return row;
}

void ui_stepper_set_value( lv_obj_t *a_stepper, const char *a_value )
{
    lv_obj_t *controls = lv_obj_get_child( a_stepper, 1 );
    lv_obj_t *value = NULL != controls ? lv_obj_get_child( controls, 1 ) : NULL;
    if( NULL != value )
        ui_label_set( value, a_value );
}

lv_obj_t *ui_switch_row( lv_obj_t *a_parent,
                         const char *a_title,
                         const char *a_subtitle,
                         lv_event_cb_t a_callback,
                         void *a_context )
{
    lv_obj_t *row = plain_row( a_parent );
    lv_obj_set_style_pad_ver( row, 3, 0 );
    lv_obj_set_style_pad_hor( row, 4, 0 );
    lv_obj_t *text = lv_obj_create( row );
    lv_obj_remove_style_all( text );
    lv_obj_set_size( text, LV_SIZE_CONTENT, LV_SIZE_CONTENT );
    lv_obj_set_flex_grow( text, 1 );
    lv_obj_set_flex_flow( text, LV_FLEX_FLOW_COLUMN );
    lv_obj_remove_flag( text, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE );
    ui_label( text, UI_FONT_BODY, UI_COLOR_TEXT, a_title );
    if( NULL != a_subtitle )
    {
        lv_obj_t *subtitle = ui_label( text, UI_FONT_SMALL, UI_COLOR_MUTED, a_subtitle );
        lv_label_set_long_mode( subtitle, LV_LABEL_LONG_WRAP );
        lv_obj_set_width( subtitle, 220 );
    }
    lv_obj_t *control = lv_switch_create( row );
    lv_obj_set_size( control, 44, 24 );
    lv_obj_add_style( control, &style_focus, LV_STATE_FOCUS_KEY );
    lv_obj_set_style_bg_color( control, UI_COLOR_SURFACE_HI, LV_PART_MAIN );
    lv_obj_set_style_bg_color( control, UI_COLOR_GREEN, LV_PART_INDICATOR | LV_STATE_CHECKED );
    if( NULL != a_callback )
        lv_obj_add_event_cb( control, a_callback, LV_EVENT_VALUE_CHANGED, a_context );
    return control;
}

void ui_switch_set( lv_obj_t *a_switch, bool a_on )
{
    if( NULL == a_switch || lv_obj_has_state( a_switch, LV_STATE_CHECKED ) == a_on )
        return;
    if( a_on )
        lv_obj_add_state( a_switch, LV_STATE_CHECKED );
    else
        lv_obj_remove_state( a_switch, LV_STATE_CHECKED );
}

lv_obj_t *ui_signal_bars( lv_obj_t *a_parent )
{
    lv_obj_t *bars = lv_obj_create( a_parent );
    lv_obj_remove_style_all( bars );
    lv_obj_set_size( bars, SIGNAL_BAR_COUNT * 5, 14 );
    lv_obj_remove_flag( bars, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE );
    for( int index = 0; index < SIGNAL_BAR_COUNT; ++index )
    {
        lv_obj_t *bar = lv_obj_create( bars );
        lv_obj_remove_style_all( bar );
        const int height = 5 + index * 3;
        lv_obj_set_size( bar, 3, height );
        lv_obj_set_pos( bar, index * 5, 14 - height );
        lv_obj_set_style_radius( bar, 1, 0 );
        lv_obj_set_style_bg_opa( bar, LV_OPA_COVER, 0 );
        lv_obj_set_style_border_width( bar, 1, 0 );
        lv_obj_remove_flag( bar, LV_OBJ_FLAG_CLICKABLE );
    }
    return bars;
}

void ui_signal_bars_set( lv_obj_t *a_bars, int a_rssi_dbm, bool a_live, lv_color_t a_color )
{
    int level = 0;
    if( a_rssi_dbm >= -55 )
        level = 4;
    else if( a_rssi_dbm >= -67 )
        level = 3;
    else if( a_rssi_dbm >= -76 )
        level = 2;
    else if( a_rssi_dbm >= -86 )
        level = 1;
    for( int index = 0; index < SIGNAL_BAR_COUNT; ++index )
    {
        lv_obj_t *bar = lv_obj_get_child( a_bars, index );
        if( NULL == bar )
            continue;
        const bool lit = index < level;
        const lv_color_t color = lit ? a_color : UI_COLOR_BORDER;
        lv_obj_set_style_border_color( bar, color, 0 );
        lv_obj_set_style_bg_color( bar, color, 0 );
        lv_obj_set_style_bg_opa( bar, lit && a_live ? LV_OPA_COVER : LV_OPA_TRANSP, 0 );
        if( !lit )
            lv_obj_set_style_bg_opa( bar, LV_OPA_COVER, 0 );
    }
}

lv_obj_t *ui_dot( lv_obj_t *a_parent, int a_size, lv_color_t a_color )
{
    lv_obj_t *dot = lv_obj_create( a_parent );
    lv_obj_remove_style_all( dot );
    lv_obj_set_size( dot, a_size, a_size );
    lv_obj_set_style_radius( dot, LV_RADIUS_CIRCLE, 0 );
    lv_obj_set_style_bg_opa( dot, LV_OPA_COVER, 0 );
    lv_obj_set_style_bg_color( dot, a_color, 0 );
    lv_obj_remove_flag( dot, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE );
    return dot;
}

void ui_format_bytes( uint64_t a_bytes, char *a_buffer, size_t a_capacity )
{
    if( a_bytes < 1024ULL )
        snprintf( a_buffer, a_capacity, "%u B", (unsigned)a_bytes );
    else if( a_bytes < 1024ULL * 1024ULL )
        snprintf( a_buffer, a_capacity, "%.1f KB", (double)a_bytes / 1024.0 );
    else if( a_bytes < 1024ULL * 1024ULL * 1024ULL )
        snprintf( a_buffer, a_capacity, "%.1f MB", (double)a_bytes / ( 1024.0 * 1024.0 ) );
    else
        snprintf( a_buffer, a_capacity, "%.1f GB", (double)a_bytes / ( 1024.0 * 1024.0 * 1024.0 ) );
}

void ui_format_age( int64_t a_seconds, char *a_buffer, size_t a_capacity )
{
    if( a_seconds < 5 )
        snprintf( a_buffer, a_capacity, "now" );
    else if( a_seconds < 60 )
        snprintf( a_buffer, a_capacity, "%" PRId64 "s", a_seconds );
    else if( a_seconds < 3600 )
        snprintf( a_buffer, a_capacity, "%" PRId64 "m", a_seconds / 60 );
    else if( a_seconds < 86400 )
        snprintf( a_buffer, a_capacity, "%" PRId64 "h", a_seconds / 3600 );
    else
        snprintf( a_buffer, a_capacity, "%" PRId64 "d", a_seconds / 86400 );
}

void ui_label_set( lv_obj_t *a_label, const char *a_text )
{
    if( NULL == a_label )
        return;
    const char *text = NULL != a_text ? a_text : "";
    const char *current = lv_label_get_text( a_label );
    if( NULL == current || 0 != strcmp( current, text ) )
        lv_label_set_text( a_label, text );
}

void ui_label_setf( lv_obj_t *a_label, const char *a_format, ... )
{
    char text[ 160 ];
    va_list arguments;
    va_start( arguments, a_format );
    (void)vsnprintf( text, sizeof( text ), a_format, arguments );
    va_end( arguments );
    ui_label_set( a_label, text );
}

void ui_label_color( lv_obj_t *a_label, lv_color_t a_color )
{
    if( NULL == a_label )
        return;
    if( !lv_color_eq( lv_obj_get_style_text_color( a_label, 0 ), a_color ) )
        lv_obj_set_style_text_color( a_label, a_color, 0 );
}
