/**
    view_nearby.c : Nearby networks view, network page and password page
    Description: Live networks grouped by SSID/security, with characterization status, signal,
                 activity and saved-credential/Home markers. Tapping a network opens its page:
                 status, actions (password, recheck, Home) and its access points.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "ui_model.h"
#include "ui_theme.h"
#include "ui_views.h"

#include "services/characterization/characterization_service.h"
#include "services/home/home_service.h"
#include "services/profile/profile_service.h"
#include "services/wireless/wifi_service.h"

#include <stdio.h>
#include <string.h>

#define NEARBY_ROW_MAX 64U
#define NETWORK_MEMBER_MAX 24U

typedef struct
{
    lv_obj_t *root;
    lv_obj_t *stripe;
    lv_obj_t *title;
    lv_obj_t *subtitle;
    lv_obj_t *marks;
    lv_obj_t *bars;
    lv_obj_t *rssi;
} nearby_row_t;

static lv_obj_t *summary_count;
static lv_obj_t *summary_green;
static lv_obj_t *summary_yellow;
static lv_obj_t *summary_activity;
static lv_obj_t *list;
static lv_obj_t *empty_state;
static nearby_row_t rows[ NEARBY_ROW_MAX ];
static size_t row_count;
static uint32_t shown_generation;

/* ---------- list ---------- */

static void row_clicked( lv_event_t *a_event )
{
    const size_t index = (size_t)(uintptr_t)lv_event_get_user_data( a_event );
    const characterization_ap_view_t *ap = live_model_representative( live_model_at( index ) );
    if( NULL != ap )
        ui_open_network_page( ap->bssid, ap->ssid, ap->auth_mode );
}

static nearby_row_t *create_row( size_t a_index )
{
    nearby_row_t *row = &rows[ a_index ];
    row->root = lv_obj_create( list );
    lv_obj_remove_style_all( row->root );
    lv_obj_set_size( row->root, LV_PCT( 100 ), 40 );
    lv_obj_set_style_bg_color( row->root, UI_COLOR_SURFACE, 0 );
    lv_obj_set_style_bg_opa( row->root, LV_OPA_COVER, 0 );
    lv_obj_set_style_bg_color( row->root, UI_COLOR_SURFACE_HI, LV_STATE_PRESSED );
    lv_obj_set_style_radius( row->root, 8, 0 );
    lv_obj_remove_flag( row->root, LV_OBJ_FLAG_SCROLLABLE );
    lv_obj_add_flag( row->root, LV_OBJ_FLAG_CLICKABLE );
    lv_obj_add_event_cb( row->root, row_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)a_index );
    ui_focusable( row->root );

    row->stripe = lv_obj_create( row->root );
    lv_obj_remove_style_all( row->stripe );
    lv_obj_set_size( row->stripe, 4, 28 );
    lv_obj_align( row->stripe, LV_ALIGN_LEFT_MID, 5, 0 );
    lv_obj_set_style_radius( row->stripe, 2, 0 );
    lv_obj_set_style_bg_opa( row->stripe, LV_OPA_COVER, 0 );

    row->title = ui_label( row->root, UI_FONT_BODY, UI_COLOR_TEXT, "" );
    ui_label_one_line( row->title );
    lv_obj_set_width( row->title, 200 );
    lv_obj_align( row->title, LV_ALIGN_TOP_LEFT, 16, 4 );

    row->subtitle = ui_label( row->root, UI_FONT_SMALL, UI_COLOR_MUTED, "" );
    ui_label_one_line( row->subtitle );
    lv_obj_set_width( row->subtitle, 210 );
    lv_obj_align( row->subtitle, LV_ALIGN_BOTTOM_LEFT, 16, -4 );

    row->marks = ui_label( row->root, UI_FONT_SMALL, UI_COLOR_PURPLE, "" );
    lv_obj_align( row->marks, LV_ALIGN_TOP_RIGHT, -46, 5 );

    row->bars = ui_signal_bars( row->root );
    lv_obj_align( row->bars, LV_ALIGN_TOP_RIGHT, -10, 6 );
    row->rssi = ui_label( row->root, UI_FONT_SMALL, UI_COLOR_MUTED, "" );
    lv_obj_align( row->rssi, LV_ALIGN_BOTTOM_RIGHT, -8, -4 );
    return row;
}

static void update_row( nearby_row_t *a_row, const live_network_t *a_network )
{
    const characterization_ap_view_t *ap = live_model_representative( a_network );
    const characterization_ap_view_t *activity_ap = live_model_activity_view( a_network );
    if( NULL == ap )
        return;

    if( a_network->cluster_count > 1U )
        ui_label_setf( a_row->title, "%s  #%u", ap->ssid, (unsigned)a_network->cluster + 1U );
    else
        ui_label_set( a_row->title, ap->ssid );
    ui_label_color( a_row->title, ap->currently_observed ? UI_COLOR_TEXT : UI_COLOR_MUTED );

    char activity[ 24 ];
    ui_activity_text( activity_ap, activity, sizeof( activity ) );
    const bool busy = NULL != activity_ap && activity_ap->characterization_pending;
    const char *state = busy ? activity : ui_ap_status_text( ap );
    if( !busy && '\0' != activity[ 0 ] && !ap->characterized )
        state = activity;
    char apcount[ 24 ] = "";
    if( a_network->bssid_count > 1U )
        snprintf(
            apcount, sizeof( apcount ), " \xE2\x80\xA2 %u APs", (unsigned)a_network->bssid_count );
    ui_label_setf(
        a_row->subtitle, "%s%s \xE2\x80\xA2 %s", ui_auth_label( ap->auth_mode ), apcount, state );

    const lv_color_t color = busy ? UI_COLOR_BLUE : ui_ap_status_color( ap );
    lv_obj_set_style_bg_color( a_row->stripe, color, 0 );
    lv_obj_set_style_bg_opa(
        a_row->stripe, ap->characterized || busy ? LV_OPA_COVER : LV_OPA_40, 0 );

    char marks[ 24 ] = "";
    if( home_service_find( ap->ssid, ap->auth_mode ) >= 0 )
        snprintf( marks, sizeof( marks ), LV_SYMBOL_HOME );
    else if( ap->known && WIFI_AUTH_OPEN != ap->auth_mode )
        snprintf( marks, sizeof( marks ), LV_SYMBOL_OK );
    ui_label_set( a_row->marks, marks );
    ui_label_color( a_row->marks,
                    home_service_find( ap->ssid, ap->auth_mode ) >= 0 ? UI_COLOR_PURPLE
                                                                      : UI_COLOR_MUTED );

    ui_signal_bars_set( a_row->bars,
                        ap->rssi_dbm,
                        ap->currently_observed,
                        ap->currently_observed ? UI_COLOR_TEXT : UI_COLOR_MUTED );
    if( ap->currently_observed )
        ui_label_setf( a_row->rssi, "%d", ap->rssi_dbm );
    else
        ui_label_set( a_row->rssi, "gone" );
}

static void nearby_create( lv_obj_t *a_parent )
{
    lv_obj_t *summary = lv_obj_create( a_parent );
    lv_obj_remove_style_all( summary );
    lv_obj_set_size( summary, UI_SCREEN_WIDTH, 24 );
    lv_obj_set_style_pad_hor( summary, 10, 0 );
    lv_obj_remove_flag( summary, LV_OBJ_FLAG_SCROLLABLE );
    summary_count = ui_label( summary, UI_FONT_SMALL, UI_COLOR_TEXT, "" );
    lv_obj_align( summary_count, LV_ALIGN_LEFT_MID, 0, 0 );
    summary_green = ui_label( summary, UI_FONT_SMALL, UI_COLOR_GREEN, "" );
    lv_obj_align_to( summary_green, summary_count, LV_ALIGN_OUT_RIGHT_MID, 10, 0 );
    summary_yellow = ui_label( summary, UI_FONT_SMALL, UI_COLOR_YELLOW, "" );
    summary_activity = ui_label( summary, UI_FONT_SMALL, UI_COLOR_BLUE, "" );
    ui_label_one_line( summary_activity );
    lv_obj_set_width( summary_activity, 140 );
    lv_obj_set_style_text_align( summary_activity, LV_TEXT_ALIGN_RIGHT, 0 );
    lv_obj_align( summary_activity, LV_ALIGN_RIGHT_MID, 0, 0 );

    lv_obj_t *holder = lv_obj_create( a_parent );
    lv_obj_remove_style_all( holder );
    lv_obj_set_size( holder, UI_SCREEN_WIDTH, UI_CONTENT_HEIGHT - 24 );
    lv_obj_set_pos( holder, 0, 24 );
    lv_obj_remove_flag( holder, LV_OBJ_FLAG_SCROLLABLE );
    list = ui_scroll_column( holder );
    lv_obj_set_style_pad_top( list, 0, 0 );
    lv_obj_set_style_pad_row( list, 4, 0 );

    empty_state = lv_obj_create( holder );
    lv_obj_remove_style_all( empty_state );
    lv_obj_set_size( empty_state, LV_PCT( 100 ), LV_PCT( 100 ) );
    lv_obj_set_flex_flow( empty_state, LV_FLEX_FLOW_COLUMN );
    lv_obj_set_flex_align(
        empty_state, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER );
    lv_obj_remove_flag( empty_state, LV_OBJ_FLAG_CLICKABLE );
    ui_label( empty_state, UI_FONT_HERO, UI_COLOR_DIM, LV_SYMBOL_WIFI );
    ui_label( empty_state, UI_FONT_BODY, UI_COLOR_MUTED, "Listening for networks" );
    ui_label( empty_state, UI_FONT_SMALL, UI_COLOR_DIM, "Passive scan, 200 ms per channel" );
}

static void nearby_refresh( void )
{
    live_model_refresh( false );
    const size_t count = live_model_count() < NEARBY_ROW_MAX ? live_model_count() : NEARBY_ROW_MAX;

    size_t green = 0U;
    size_t yellow = 0U;
    size_t other = 0U;
    size_t checking = 0U;
    live_model_summary( &green, &yellow, &other, &checking );
    ui_label_setf( summary_count,
                   "%u network%s",
                   (unsigned)live_model_count(),
                   1U == live_model_count() ? "" : "s" );
    ui_label_setf( summary_green, LV_SYMBOL_OK " %u", (unsigned)green );
    ui_label_setf( summary_yellow, LV_SYMBOL_WARNING " %u", (unsigned)yellow );
    lv_obj_align_to( summary_green, summary_count, LV_ALIGN_OUT_RIGHT_MID, 10, 0 );
    lv_obj_align_to( summary_yellow, summary_green, LV_ALIGN_OUT_RIGHT_MID, 8, 0 );

    const char *activity = "";
    char activity_text[ 48 ] = "";
    for( size_t index = 0U; index < live_model_count(); ++index )
    {
        const characterization_ap_view_t *ap = live_model_activity_view( live_model_at( index ) );
        if( NULL != ap && ap->characterization_pending )
        {
            snprintf( activity_text, sizeof( activity_text ), LV_SYMBOL_REFRESH " %s", ap->ssid );
            activity = activity_text;
            break;
        }
    }
    if( '\0' == activity[ 0 ] && wifi_service_scan_active() )
        activity = "Scanning";
    ui_label_set( summary_activity, activity );

    if( shown_generation == live_model_generation() && row_count == count && 0U != count )
    {
        /* Same model: still refresh rows so activity and signal stay live. */
    }
    shown_generation = live_model_generation();

    while( row_count < count )
        (void)create_row( row_count++ );
    while( row_count > count )
    {
        --row_count;
        lv_obj_delete( rows[ row_count ].root );
        memset( &rows[ row_count ], 0, sizeof( rows[ row_count ] ) );
    }
    for( size_t index = 0U; index < row_count; ++index )
        update_row( &rows[ index ], live_model_at( index ) );

    if( 0U == count )
        lv_obj_remove_flag( empty_state, LV_OBJ_FLAG_HIDDEN );
    else
        lv_obj_add_flag( empty_state, LV_OBJ_FLAG_HIDDEN );
}

const ui_view_t ui_view_nearby = {
    .name = "Nearby",
    .symbol = LV_SYMBOL_WIFI,
    .create = nearby_create,
    .refresh = nearby_refresh,
};

/* ---------- network page ---------- */

typedef struct
{
    uint8_t bssid[ 6 ];
    char ssid[ HOTSPOTTER_CHARACTERIZATION_SSID_MAX_LENGTH + 1U ];
    wifi_auth_mode_t auth_mode;
} network_identity_t;

typedef struct
{
    lv_obj_t *root;
    lv_obj_t *dot;
    lv_obj_t *mac;
    lv_obj_t *detail;
    lv_obj_t *state;
} member_row_t;

static network_identity_t network_identity;
static lv_obj_t *network_status;
static lv_obj_t *network_title;
static lv_obj_t *network_subtitle;
static lv_obj_t *network_activity;
static lv_obj_t *network_bars;
static lv_obj_t *network_rssi;
static lv_obj_t *network_password_button;
static lv_obj_t *network_recheck_button;
static lv_obj_t *network_home_button;
static lv_obj_t *network_members;
static member_row_t member_rows[ NETWORK_MEMBER_MAX ];
static size_t member_row_count;
static const characterization_ap_view_t *member_views[ NETWORK_MEMBER_MAX ];

static const live_network_t *current_network( const characterization_ap_view_t **a_representative )
{
    const live_network_t *network = live_model_find(
        network_identity.bssid, network_identity.ssid, network_identity.auth_mode );
    const characterization_ap_view_t *ap = live_model_representative( network );
    if( NULL != ap )
        memcpy( network_identity.bssid, ap->bssid, sizeof( network_identity.bssid ) );
    if( NULL != a_representative )
        *a_representative = ap;
    return network;
}

/* ---------- passwords ---------- */

#define PASSWORD_ROW_MAX 8U

typedef enum
{
    PASSWORD_EDIT_NEW = 0, /**< Create a new profile, then check this network with it. */
    PASSWORD_EDIT_EXISTING,
} password_edit_mode_t;

typedef struct
{
    password_edit_mode_t mode;
    char profile_id[ HOTSPOTTER_PROFILE_ID_MAX_LENGTH + 1U ];
} password_edit_t;

static password_edit_t password_edit;
static char password_row_ids[ PASSWORD_ROW_MAX ][ HOTSPOTTER_PROFILE_ID_MAX_LENGTH + 1U ];

static void check_with_profile( const char *a_profile_id )
{
    const characterization_ap_view_t *ap = NULL;
    (void)current_network( &ap );
    if( NULL == ap )
        return;
    const esp_err_t result =
        characterization_service_request_with_profile( ap->bssid, a_profile_id );
    ui_toast( ESP_OK == result ? "Checking with this password" : "Check not possible now",
              ESP_OK == result ? UI_COLOR_BLUE : UI_COLOR_YELLOW );
}

static void password_saved( const char *a_text, void *a_context )
{
    const password_edit_t *edit = a_context;
    esp_err_t result = ESP_OK;
    if( '\0' == a_text[ 0 ] )
    {
        ui_toast( "Empty password not saved", UI_COLOR_MUTED );
        return;
    }
    if( PASSWORD_EDIT_EXISTING == edit->mode )
    {
        result = profile_service_set_password( edit->profile_id, a_text );
        if( ESP_OK == result )
        {
            characterization_service_profiles_changed();
            check_with_profile( edit->profile_id );
        }
    }
    else
    {
        const hotspotter_network_profile_t *created = NULL;
        result = profile_service_create(
            network_identity.ssid, network_identity.auth_mode, a_text, &created );
        if( ESP_OK == result )
        {
            characterization_service_profiles_changed();
            live_model_refresh( true );
            check_with_profile( created->id );
        }
    }
    if( ESP_OK != result )
    {
        char message[ 64 ];
        snprintf( message,
                  sizeof( message ),
                  "Could not save: %s",
                  ESP_ERR_NO_MEM == result ? "32 passwords saved already"
                                           : esp_err_to_name( result ) );
        ui_toast( message, UI_COLOR_RED );
    }
}

static void open_password_editor( password_edit_mode_t a_mode, const char *a_profile_id )
{
    memset( &password_edit, 0, sizeof( password_edit ) );
    password_edit.mode = a_mode;
    const hotspotter_network_profile_t *profile = NULL;
    if( PASSWORD_EDIT_EXISTING == a_mode )
    {
        profile = profile_service_get( a_profile_id );
        if( NULL == profile )
            return;
        snprintf( password_edit.profile_id, sizeof( password_edit.profile_id ), "%s", profile->id );
    }
    ui_open_text_page( network_identity.ssid,
                       NULL != profile
                           ? "Edit this password; the access points it has joined are kept. Save "
                             "checks the network with it."
                           : "Type the password on the keyboard, then Save. Hotspotter joins this "
                             "network only to check it.",
                       NULL != profile ? profile->password : "",
                       true,
                       HOTSPOTTER_PROFILE_PASSWORD_MAX_LENGTH,
                       password_saved,
                       &password_edit );
}

static void password_try_clicked( lv_event_t *a_event )
{
    const size_t index = (size_t)(uintptr_t)lv_event_get_user_data( a_event );
    if( index < PASSWORD_ROW_MAX )
    {
        check_with_profile( password_row_ids[ index ] );
        ui_page_pop();
    }
}

static void password_edit_clicked( lv_event_t *a_event )
{
    const size_t index = (size_t)(uintptr_t)lv_event_get_user_data( a_event );
    if( index < PASSWORD_ROW_MAX )
        open_password_editor( PASSWORD_EDIT_EXISTING, password_row_ids[ index ] );
}

static void password_forget_clicked( lv_event_t *a_event )
{
    const size_t index = (size_t)(uintptr_t)lv_event_get_user_data( a_event );
    if( index >= PASSWORD_ROW_MAX )
        return;
    const esp_err_t result = profile_service_remove( password_row_ids[ index ] );
    if( ESP_OK == result )
        characterization_service_profiles_changed();
    ui_toast( ESP_OK == result ? "Password forgotten" : "Could not forget the password",
              ESP_OK == result ? UI_COLOR_MUTED : UI_COLOR_RED );
    ui_page_pop();
}

static void password_add_clicked( lv_event_t *a_event )
{
    (void)a_event;
    open_password_editor( PASSWORD_EDIT_NEW, NULL );
}

static void open_passwords_page( void )
{
    const characterization_ap_view_t *ap = NULL;
    (void)current_network( &ap );
    if( NULL == ap )
        return;
    if( 0U == profile_service_count_for( ap->ssid, ap->auth_mode ) )
    {
        open_password_editor( PASSWORD_EDIT_NEW, NULL );
        return;
    }
    lv_obj_t *body = ui_page_push( "Passwords", NULL, NULL );
    if( NULL == body )
        return;
    lv_obj_t *intro = ui_label( body, UI_FONT_SMALL, UI_COLOR_MUTED, "" );
    lv_label_set_long_mode( intro, LV_LABEL_LONG_WRAP );
    lv_obj_set_width( intro, LV_PCT( 100 ) );
    ui_label_setf( intro,
                   "%s for %s here. Each password learns the access points it joins, so "
                   "networks sharing a name stay apart.",
                   characterization_credential_label( ap->credential ),
                   ap->ssid );

    size_t row = 0U;
    size_t number = 0U;
    for( size_t index = 0U; index < profile_service_count() && row < PASSWORD_ROW_MAX; ++index )
    {
        const hotspotter_network_profile_t *profile = profile_service_at( index );
        if( !profile_service_compatible( profile, ap->ssid, ap->auth_mode ) )
            continue;
        ++number;
        snprintf( password_row_ids[ row ], sizeof( password_row_ids[ row ] ), "%s", profile->id );
        const bool used_here = 0 == strcmp( profile->id, ap->profile_id );
        lv_obj_t *card = ui_card( body );
        lv_obj_t *title =
            ui_label( card, UI_FONT_BODY, used_here ? UI_COLOR_GREEN : UI_COLOR_TEXT, "" );
        ui_label_setf(
            title, "%sPassword %u", used_here ? LV_SYMBOL_OK " " : "", (unsigned)number );
        lv_obj_t *detail = ui_label( card, UI_FONT_SMALL, UI_COLOR_MUTED, "" );
        ui_label_setf( detail,
                       "%s%s \xE2\x80\xA2 joined %u access point%s",
                       profile_service_security_label( profile->min_security ),
                       PROFILE_SECURITY_WEP == profile->min_security ? " only" : " or stronger",
                       (unsigned)profile->bssid_count,
                       1U == profile->bssid_count ? "" : "s" );
        lv_obj_t *actions = lv_obj_create( card );
        lv_obj_remove_style_all( actions );
        lv_obj_set_size( actions, LV_PCT( 100 ), LV_SIZE_CONTENT );
        lv_obj_set_flex_flow( actions, LV_FLEX_FLOW_ROW );
        lv_obj_set_style_pad_column( actions, 6, 0 );
        lv_obj_remove_flag( actions, LV_OBJ_FLAG_SCROLLABLE );
        lv_obj_t *try_button = ui_button( actions,
                                          LV_SYMBOL_REFRESH,
                                          "Try",
                                          UI_BUTTON_PRIMARY,
                                          password_try_clicked,
                                          (void *)(uintptr_t)row );
        lv_obj_set_flex_grow( try_button, 1 );
        lv_obj_t *edit = ui_button( actions,
                                    LV_SYMBOL_EDIT,
                                    "Edit",
                                    UI_BUTTON_SECONDARY,
                                    password_edit_clicked,
                                    (void *)(uintptr_t)row );
        lv_obj_set_flex_grow( edit, 1 );
        lv_obj_t *forget = ui_button( actions,
                                      LV_SYMBOL_TRASH,
                                      NULL,
                                      UI_BUTTON_DANGER,
                                      password_forget_clicked,
                                      (void *)(uintptr_t)row );
        lv_obj_set_width( forget, 44 );
        ++row;
    }
    lv_obj_t *add = ui_button( body,
                               LV_SYMBOL_PLUS,
                               "Add another password",
                               UI_BUTTON_SECONDARY,
                               password_add_clicked,
                               NULL );
    lv_obj_set_width( add, LV_PCT( 100 ) );
}

static void password_clicked( lv_event_t *a_event )
{
    (void)a_event;
    open_passwords_page();
}

static void recheck_clicked( lv_event_t *a_event )
{
    (void)a_event;
    const characterization_ap_view_t *ap = NULL;
    (void)current_network( &ap );
    if( NULL == ap )
        return;
    const esp_err_t result = characterization_service_request( ap->bssid );
    ui_toast( ESP_OK == result ? "Recheck queued" : "Recheck not possible now",
              ESP_OK == result ? UI_COLOR_BLUE : UI_COLOR_YELLOW );
}

static void home_clicked( lv_event_t *a_event )
{
    (void)a_event;
    const int index = home_service_find( network_identity.ssid, network_identity.auth_mode );
    if( index >= 0 )
    {
        (void)home_service_remove( (size_t)index );
        ui_toast( "No longer a Home network", UI_COLOR_MUTED );
        return;
    }
    const esp_err_t result = home_service_add( network_identity.ssid, network_identity.auth_mode );
    if( ESP_OK == result )
        ui_toast( LV_SYMBOL_HOME " Home saved - uploads start when you are here", UI_COLOR_PURPLE );
    else if( ESP_ERR_NO_MEM == result )
        ui_toast( "Up to 4 Home networks", UI_COLOR_YELLOW );
    else
        ui_toast( "Could not save Home", UI_COLOR_RED );
}

static void member_clicked( lv_event_t *a_event )
{
    const size_t index = (size_t)(uintptr_t)lv_event_get_user_data( a_event );
    if( index >= member_row_count || NULL == member_views[ index ] )
        return;
    const characterization_ap_view_t *ap = member_views[ index ];
    ui_open_bssid_page( ap->bssid, ap->ssid, ap->auth_mode, false );
}

static member_row_t *create_member_row( size_t a_index )
{
    member_row_t *row = &member_rows[ a_index ];
    row->root = lv_obj_create( network_members );
    lv_obj_remove_style_all( row->root );
    lv_obj_set_size( row->root, LV_PCT( 100 ), 36 );
    lv_obj_set_style_bg_color( row->root, UI_COLOR_SURFACE, 0 );
    lv_obj_set_style_bg_opa( row->root, LV_OPA_COVER, 0 );
    lv_obj_set_style_bg_color( row->root, UI_COLOR_SURFACE_HI, LV_STATE_PRESSED );
    lv_obj_set_style_radius( row->root, 8, 0 );
    lv_obj_add_flag( row->root, LV_OBJ_FLAG_CLICKABLE );
    lv_obj_remove_flag( row->root, LV_OBJ_FLAG_SCROLLABLE );
    lv_obj_add_event_cb( row->root, member_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)a_index );
    ui_focusable( row->root );
    row->dot = ui_dot( row->root, 8, UI_COLOR_DIM );
    lv_obj_align( row->dot, LV_ALIGN_LEFT_MID, 8, 0 );
    row->mac = ui_label( row->root, UI_FONT_SMALL, UI_COLOR_TEXT, "" );
    lv_obj_align( row->mac, LV_ALIGN_TOP_LEFT, 24, 3 );
    row->detail = ui_label( row->root, UI_FONT_SMALL, UI_COLOR_MUTED, "" );
    ui_label_one_line( row->detail );
    lv_obj_set_width( row->detail, 190 );
    lv_obj_align( row->detail, LV_ALIGN_BOTTOM_LEFT, 24, -3 );
    row->state = ui_label( row->root, UI_FONT_SMALL, UI_COLOR_MUTED, "" );
    lv_obj_align( row->state, LV_ALIGN_RIGHT_MID, -8, 0 );
    return row;
}

static void network_refresh( void *a_context )
{
    (void)a_context;
    live_model_refresh( false );
    const characterization_ap_view_t *ap = NULL;
    const live_network_t *network = current_network( &ap );
    if( NULL == network || NULL == ap )
    {
        ui_label_set( network_status, "Out of range" );
        ui_label_color( network_status, UI_COLOR_DIM );
        ui_set_enabled( network_recheck_button, false );
        return;
    }
    const characterization_ap_view_t *activity_ap = live_model_activity_view( network );
    const bool busy = NULL != activity_ap && activity_ap->characterization_pending;

    ui_pill_set( network_status,
                 busy ? "Checking" : ui_ap_status_text( ap ),
                 busy ? UI_COLOR_BLUE : ui_ap_status_color( ap ) );
    if( network->cluster_count > 1U )
        ui_label_setf( network_title, "%s #%u", ap->ssid, (unsigned)network->cluster + 1U );
    else
        ui_label_set( network_title, ap->ssid );
    ui_label_setf( network_subtitle,
                   "%s \xE2\x80\xA2 %u access point%s \xE2\x80\xA2 ch %u",
                   ui_auth_label( ap->auth_mode ),
                   (unsigned)network->bssid_count,
                   1U == network->bssid_count ? "" : "s",
                   ap->channel );
    char activity[ 32 ];
    ui_activity_text( activity_ap, activity, sizeof( activity ) );
    /* A verified network's retry gate is noise; say what was verified instead. */
    if( ap->characterized && !busy )
        activity[ 0 ] = '\0';
    if( '\0' == activity[ 0 ] && ap->characterized )
        snprintf( activity,
                  sizeof( activity ),
                  "%s",
                  CHARACTERIZATION_STATUS_GREEN == ap->status    ? "Verified HTTPS reachability"
                  : CHARACTERIZATION_STATUS_YELLOW == ap->status ? "Joined, HTTPS check failed"
                                                                 : "" );
    ui_label_set( network_activity, activity );
    ui_signal_bars_set( network_bars, ap->rssi_dbm, ap->currently_observed, UI_COLOR_TEXT );
    ui_label_setf( network_rssi, "%d dBm", ap->rssi_dbm );

    const bool secured =
        CREDENTIAL_NOT_NEEDED != ap->credential && CREDENTIAL_UNSUPPORTED != ap->credential;
    const bool saved = '\0' != ap->profile_id[ 0 ];
    if( NULL != network_password_button )
    {
        const char *label = "Add password";
        if( CREDENTIAL_AMBIGUOUS == ap->credential || CREDENTIAL_UNMATCHED == ap->credential )
            label = "Pick password";
        else if( ap->profile_candidates > 1U )
            label = "Passwords";
        else if( saved )
            label = "Password";
        ui_button_set_text( network_password_button, LV_SYMBOL_EDIT, label );
        ui_set_enabled( network_password_button, secured );
    }
    ui_set_enabled( network_recheck_button, ap->eligible && !busy );
    const bool is_home = home_service_find( ap->ssid, ap->auth_mode ) >= 0;
    ui_button_set_text( network_home_button, LV_SYMBOL_HOME, is_home ? "Home" : "Set Home" );
    lv_obj_set_style_bg_color(
        network_home_button, is_home ? UI_COLOR_PURPLE : UI_COLOR_SURFACE_HI, 0 );
    lv_obj_set_style_text_color(
        network_home_button, is_home ? lv_color_hex( 0x1A1030 ) : UI_COLOR_TEXT, 0 );
    ui_set_enabled( network_home_button,
                    CREDENTIAL_NOT_NEEDED == ap->credential || saved || is_home );

    const size_t count = live_model_members( network, member_views, NETWORK_MEMBER_MAX );
    while( member_row_count < count )
        (void)create_member_row( member_row_count++ );
    while( member_row_count > count )
    {
        --member_row_count;
        lv_obj_delete( member_rows[ member_row_count ].root );
        memset( &member_rows[ member_row_count ], 0, sizeof( member_rows[ member_row_count ] ) );
    }
    for( size_t index = 0U; index < count; ++index )
    {
        const characterization_ap_view_t *member = member_views[ index ];
        member_row_t *row = &member_rows[ index ];
        char mac[ 20 ];
        ui_format_mac( member->bssid, mac, sizeof( mac ) );
        ui_label_set( row->mac, mac );
        if( member->currently_observed )
            ui_label_setf( row->detail,
                           "%d dBm \xE2\x80\xA2 ch %u \xE2\x80\xA2 %s",
                           member->rssi_dbm,
                           member->channel,
                           ui_vendor( member->bssid ) );
        else
            ui_label_setf( row->detail, "not heard \xE2\x80\xA2 %s", ui_vendor( member->bssid ) );
        char state[ 24 ];
        ui_activity_text( member, state, sizeof( state ) );
        if( '\0' == state[ 0 ] )
            snprintf( state,
                      sizeof( state ),
                      "%s",
                      member->characterized ? ui_ap_status_text( member ) : "" );
        ui_label_set( row->state, state );
        lv_obj_set_style_bg_color( row->dot, ui_ap_status_color( member ), 0 );
    }
}

void ui_open_network_page( const uint8_t a_bssid[ 6 ],
                           const char *a_ssid,
                           wifi_auth_mode_t a_auth_mode )
{
    memset( &network_identity, 0, sizeof( network_identity ) );
    memcpy( network_identity.bssid, a_bssid, sizeof( network_identity.bssid ) );
    snprintf( network_identity.ssid, sizeof( network_identity.ssid ), "%s", a_ssid );
    network_identity.auth_mode = a_auth_mode;
    member_row_count = 0U;
    memset( member_rows, 0, sizeof( member_rows ) );

    lv_obj_t *body = ui_page_push( "Network", network_refresh, NULL );
    if( NULL == body )
        return;

    lv_obj_t *hero = ui_card( body );
    lv_obj_t *top = lv_obj_create( hero );
    lv_obj_remove_style_all( top );
    lv_obj_set_size( top, LV_PCT( 100 ), LV_SIZE_CONTENT );
    lv_obj_remove_flag( top, LV_OBJ_FLAG_SCROLLABLE );
    network_status = ui_pill( top, "", UI_COLOR_DIM );
    lv_obj_align( network_status, LV_ALIGN_TOP_LEFT, 0, 0 );
    network_bars = ui_signal_bars( top );
    lv_obj_align( network_bars, LV_ALIGN_TOP_RIGHT, -52, 2 );
    network_rssi = ui_label( top, UI_FONT_SMALL, UI_COLOR_MUTED, "" );
    lv_obj_align( network_rssi, LV_ALIGN_TOP_RIGHT, 0, 2 );
    network_title = ui_label( hero, UI_FONT_LARGE, UI_COLOR_TEXT, a_ssid );
    ui_label_one_line( network_title );
    lv_obj_set_width( network_title, LV_PCT( 100 ) );
    network_subtitle = ui_label( hero, UI_FONT_SMALL, UI_COLOR_MUTED, "" );
    network_activity = ui_label( hero, UI_FONT_SMALL, UI_COLOR_BLUE, "" );

    lv_obj_t *actions = lv_obj_create( body );
    lv_obj_remove_style_all( actions );
    lv_obj_set_size( actions, LV_PCT( 100 ), LV_SIZE_CONTENT );
    lv_obj_set_flex_flow( actions, LV_FLEX_FLOW_ROW );
    lv_obj_set_style_pad_column( actions, 6, 0 );
    lv_obj_remove_flag( actions, LV_OBJ_FLAG_SCROLLABLE );
    network_password_button = ui_button(
        actions, LV_SYMBOL_EDIT, "Password", UI_BUTTON_SECONDARY, password_clicked, NULL );
    lv_obj_set_flex_grow( network_password_button, 1 );
    network_recheck_button =
        ui_button( actions, LV_SYMBOL_REFRESH, "Check", UI_BUTTON_PRIMARY, recheck_clicked, NULL );
    lv_obj_set_flex_grow( network_recheck_button, 1 );
    network_home_button =
        ui_button( actions, LV_SYMBOL_HOME, "Home", UI_BUTTON_SECONDARY, home_clicked, NULL );
    lv_obj_set_flex_grow( network_home_button, 1 );

    ui_section( body, "ACCESS POINTS" );
    network_members = lv_obj_create( body );
    lv_obj_remove_style_all( network_members );
    lv_obj_set_size( network_members, LV_PCT( 100 ), LV_SIZE_CONTENT );
    lv_obj_set_flex_flow( network_members, LV_FLEX_FLOW_COLUMN );
    lv_obj_set_style_pad_row( network_members, 4, 0 );
    lv_obj_remove_flag( network_members, LV_OBJ_FLAG_SCROLLABLE );

    network_refresh( NULL );
}

/* ---------- text page ---------- */

typedef struct
{
    lv_obj_t *area;
    lv_obj_t *save;
    void ( *done )( const char *a_text, void *a_context );
    void *context;
} text_page_t;

static text_page_t text_page;

static void text_save( lv_event_t *a_event )
{
    (void)a_event;
    if( NULL == text_page.area )
        return;
    /* Copy before popping: the callback may push another page. */
    static char text[ 192 ];
    snprintf( text, sizeof( text ), "%s", lv_textarea_get_text( text_page.area ) );
    void ( *done )( const char *, void * ) = text_page.done;
    void *context = text_page.context;
    ui_page_pop();
    text_page.area = NULL;
    if( NULL != done )
        done( text, context );
    memset( text, 0, sizeof( text ) );
}

static void text_ready( lv_event_t *a_event )
{
    text_save( a_event );
}

static void text_toggle_visibility( lv_event_t *a_event )
{
    (void)a_event;
    if( NULL == text_page.area )
        return;
    const bool hidden = lv_textarea_get_password_mode( text_page.area );
    lv_textarea_set_password_mode( text_page.area, !hidden );
    lv_group_focus_obj( text_page.area );
}

static void text_clear( lv_event_t *a_event )
{
    (void)a_event;
    if( NULL != text_page.area )
    {
        lv_textarea_set_text( text_page.area, "" );
        lv_group_focus_obj( text_page.area );
    }
}

void ui_open_text_page( const char *a_title,
                        const char *a_hint,
                        const char *a_initial,
                        bool a_password,
                        size_t a_max_length,
                        void ( *a_done )( const char *a_text, void *a_context ),
                        void *a_context )
{
    lv_obj_t *body = ui_page_push( a_title, NULL, NULL );
    if( NULL == body )
        return;
    memset( &text_page, 0, sizeof( text_page ) );
    text_page.done = a_done;
    text_page.context = a_context;

    lv_obj_t *card = ui_card( body );
    text_page.area = lv_textarea_create( card );
    lv_obj_set_width( text_page.area, LV_PCT( 100 ) );
    lv_textarea_set_one_line( text_page.area, true );
    lv_textarea_set_max_length( text_page.area, (uint32_t)a_max_length );
    lv_textarea_set_password_mode( text_page.area, a_password );
    lv_textarea_set_password_show_time( text_page.area, 600 );
    lv_textarea_set_text( text_page.area, NULL != a_initial ? a_initial : "" );
    lv_obj_set_style_bg_color( text_page.area, UI_COLOR_BG, 0 );
    lv_obj_set_style_border_color( text_page.area, UI_COLOR_BLUE, LV_STATE_FOCUSED );
    lv_obj_set_style_text_font( text_page.area, UI_FONT_TITLE, 0 );
    lv_obj_add_event_cb( text_page.area, text_ready, LV_EVENT_READY, NULL );
    if( NULL != a_hint )
    {
        lv_obj_t *hint = ui_label( card, UI_FONT_SMALL, UI_COLOR_MUTED, a_hint );
        lv_label_set_long_mode( hint, LV_LABEL_LONG_WRAP );
        lv_obj_set_width( hint, LV_PCT( 100 ) );
    }

    lv_obj_t *actions = lv_obj_create( body );
    lv_obj_remove_style_all( actions );
    lv_obj_set_size( actions, LV_PCT( 100 ), LV_SIZE_CONTENT );
    lv_obj_set_flex_flow( actions, LV_FLEX_FLOW_ROW );
    lv_obj_set_style_pad_column( actions, 6, 0 );
    lv_obj_remove_flag( actions, LV_OBJ_FLAG_SCROLLABLE );
    if( a_password )
    {
        lv_obj_t *show = ui_button(
            actions, LV_SYMBOL_EYE_OPEN, NULL, UI_BUTTON_SECONDARY, text_toggle_visibility, NULL );
        lv_obj_set_width( show, 48 );
    }
    lv_obj_t *clear =
        ui_button( actions, LV_SYMBOL_BACKSPACE, "Clear", UI_BUTTON_SECONDARY, text_clear, NULL );
    lv_obj_set_flex_grow( clear, 1 );
    text_page.save = ui_button( actions, LV_SYMBOL_OK, "Save", UI_BUTTON_PRIMARY, text_save, NULL );
    lv_obj_set_flex_grow( text_page.save, 1 );
    lv_group_focus_obj( text_page.area );
}
