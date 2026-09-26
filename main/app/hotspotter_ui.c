/**
    hotspotter_ui.c : Hotspotter tabbed touch UI
    Description: Presents scan state; characterization remains outside the UI.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/
#include "hotspotter_ui.h"
#include "services/display/display.h"
#include "services/gps/gps.h"
#include "services/input/gesture.h"
#include "services/power/battery.h"
#include "services/storage/storage.h"
#include "services/wireless/ble_scan.h"
#include "services/wireless/wifi_service.h"
#include "ui/button.h"
#include "ui/tabs.h"
#include "ui/text.h"
#include "esp_timer.h"
#include <stdio.h>
#include <string.h>

#define COLOR_BACKGROUND 0x0841U
#define COLOR_HEADER 0x2104U
#define COLOR_ROW 0x18C3U
#define COLOR_ROW_ALT 0x2945U
#define COLOR_TEXT 0xFFFFU
#define COLOR_MUTED 0xBDF7U
#define COLOR_GREEN 0x07E0U
#define COLOR_YELLOW 0xFFE0U
#define COLOR_RED 0xF800U
#define HEADER_HEIGHT 30
#define TAB_BOTTOM 58
#define ROW_HEIGHT 30
#define VISIBLE_ROWS 6U
#define WIFI_SCAN_INTERVAL_US 5000000LL

typedef enum
{
    UI_TAB_WIFI = 0,
    UI_TAB_BLE,
    UI_TAB_SYSTEM,
    UI_TAB_COUNT
} ui_tab_t;

static const char *const tab_labels[] = { "WI-FI", "BLE", "SYSTEM" };
static ui_tab_t active_tab;
static bool detail_open;
static size_t selected_index;
static hotspotter_wifi_ap_t wifi_rows[ HOTSPOTTER_WIFI_SCAN_MAX_RESULTS ];
static size_t wifi_count;
static uint32_t scan_generation;
static int64_t last_scan_request_us;
static hotspotter_ui_action_t pending_action;
static bool action_pending;

static const char *auth_badge( wifi_auth_mode_t a_mode )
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

static void draw_header( const char *a_title )
{
    display_fill_rect( 0, 0, DISPLAY_WIDTH, HEADER_HEIGHT, COLOR_HEADER );
    ui_draw_text( 8, 10, a_title, COLOR_TEXT, 1U );
}

static void refresh_wifi_rows( void )
{
    hotspotter_wifi_status_t status;
    wifi_service_status( &status );
    if( status.scan_generation == scan_generation )
        return;
    scan_generation = status.scan_generation;
    size_t count = wifi_service_scan_results( wifi_rows, HOTSPOTTER_WIFI_SCAN_MAX_RESULTS );
    wifi_count = count < HOTSPOTTER_WIFI_SCAN_MAX_RESULTS ? count : HOTSPOTTER_WIFI_SCAN_MAX_RESULTS;
    if( selected_index >= wifi_count )
        selected_index = 0U;
}

static void draw_wifi_list( void )
{
    draw_header( "HOTSPOTTER" );
    ui_tabs_draw( tab_labels, UI_TAB_COUNT, active_tab );

    size_t visible = wifi_count < VISIBLE_ROWS ? wifi_count : VISIBLE_ROWS;
    for( size_t index = 0U; index < visible; ++index )
    {
        int y = TAB_BOTTOM + (int)( index * ROW_HEIGHT );
        display_fill_rect( 0,
                           y,
                           DISPLAY_WIDTH,
                           ROW_HEIGHT - 1,
                           0U == index % 2U ? COLOR_ROW : COLOR_ROW_ALT );
        const hotspotter_wifi_ap_t *ap = &wifi_rows[ index ];
        char name[ 23 ];
        snprintf( name,
                  sizeof( name ),
                  "%s",
                  '\0' != ap->ssid[ 0 ] ? ap->ssid : "<hidden>" );
        ui_draw_text( 10, y + 9, name, COLOR_TEXT, 1U );

        char rssi[ 16 ];
        snprintf( rssi, sizeof( rssi ), "%d dBm", ap->rssi_dbm );
        ui_draw_text( 190, y + 9, rssi, COLOR_MUTED, 1U );
        ui_draw_text( 260, y + 9, auth_badge( ap->auth_mode ), COLOR_YELLOW, 1U );
    }

    if( 0U == wifi_count )
        ui_draw_text( 72, 112, "SCANNING FOR ACCESS POINTS", COLOR_MUTED, 1U );
}

static void draw_wifi_detail( void )
{
    display_clear( COLOR_BACKGROUND );
    draw_header( "ACCESS POINT" );

    if( selected_index >= wifi_count )
        return;
    const hotspotter_wifi_ap_t *ap = &wifi_rows[ selected_index ];
    char line[ 64 ];

    snprintf( line, sizeof( line ), "SSID: %s", '\0' != ap->ssid[ 0 ] ? ap->ssid : "<hidden>" );
    ui_draw_text( 10, 48, line, COLOR_TEXT, 1U );
    snprintf( line,
              sizeof( line ),
              "BSSID: %02X:%02X:%02X:%02X:%02X:%02X",
              ap->bssid[ 0 ],
              ap->bssid[ 1 ],
              ap->bssid[ 2 ],
              ap->bssid[ 3 ],
              ap->bssid[ 4 ],
              ap->bssid[ 5 ] );
    ui_draw_text( 10, 68, line, COLOR_TEXT, 1U );
    snprintf( line, sizeof( line ), "SIGNAL: %d dBm   CHANNEL: %u", ap->rssi_dbm, ap->channel );
    ui_draw_text( 10, 88, line, COLOR_TEXT, 1U );
    snprintf( line, sizeof( line ), "SECURITY: %s", auth_badge( ap->auth_mode ) );
    ui_draw_text( 10, 108, line, COLOR_YELLOW, 1U );
    ui_draw_text( 10, 132, "Characterization: not yet available", COLOR_MUTED, 1U );

    const ui_button_t back = { 10, 188, 90, 38, "BACK", true };
    const ui_button_t recharacterize = { 112, 188, 198, 38, "RECHARACTERIZE", true };
    ui_button_draw( &back );
    ui_button_draw( &recharacterize );
}

static void draw_ble( void )
{
    draw_header( "HOTSPOTTER" );
    ui_tabs_draw( tab_labels, UI_TAB_COUNT, active_tab );
    ui_draw_text( 18, 84, "PASSIVE BLE OBSERVATION", COLOR_TEXT, 1U );
    ui_draw_text( 18,
                  106,
                  ble_scan_is_running() ? "Scanner running" : "Scanner stopped",
                  ble_scan_is_running() ? COLOR_GREEN : COLOR_RED,
                  1U );
    ui_draw_text( 18, 136, "BLE storage/presentation will be", COLOR_MUTED, 1U );
    ui_draw_text( 18, 151, "added independently of Wi-Fi AP state.", COLOR_MUTED, 1U );
}

static void draw_system( void )
{
    draw_header( "HOTSPOTTER" );
    ui_tabs_draw( tab_labels, UI_TAB_COUNT, active_tab );

    battery_status_t battery;
    char line[ 64 ];
    if( battery_get_status( &battery ) )
    {
        snprintf( line, sizeof( line ), "BATTERY  %u%%  %u mV", battery.percentage, battery.voltage_mv );
        ui_draw_text( 18, 82, line, COLOR_TEXT, 1U );
    }

    gps_snapshot_t gps;
    if( gps_snapshot_get( &gps ) && gps.location_valid )
    {
        snprintf( line, sizeof( line ), "GPS  %.5f, %.5f", gps.latitude_deg, gps.longitude_deg );
        ui_draw_text( 18, 106, line, COLOR_TEXT, 1U );
    }
    else
        ui_draw_text( 18, 106, "GPS  no current fix", COLOR_MUTED, 1U );

    ui_draw_text( 18,
                  130,
                  storage_is_available() ? "SD  mounted" : "SD  unavailable",
                  storage_is_available() ? COLOR_GREEN : COLOR_YELLOW,
                  1U );
}

static void render( void )
{
    display_clear( COLOR_BACKGROUND );
    if( detail_open )
        draw_wifi_detail();
    else if( UI_TAB_WIFI == active_tab )
        draw_wifi_list();
    else if( UI_TAB_BLE == active_tab )
        draw_ble();
    else
        draw_system();
    (void)display_present();
}

static void handle_tap( uint16_t a_x, uint16_t a_y )
{
    if( detail_open )
    {
        const ui_button_t back = { 10, 188, 90, 38, "BACK", true };
        const ui_button_t recharacterize = { 112, 188, 198, 38, "RECHARACTERIZE", true };
        if( ui_button_hit( &back, a_x, a_y ) )
            detail_open = false;
        else if( ui_button_hit( &recharacterize, a_x, a_y ) && selected_index < wifi_count )
        {
            pending_action.type = HOTSPOTTER_UI_ACTION_RECHARACTERIZE;
            pending_action.ap = wifi_rows[ selected_index ];
            action_pending = true;
        }
        return;
    }

    size_t tab = ui_tabs_hit( UI_TAB_COUNT, a_x, a_y );
    if( tab < UI_TAB_COUNT )
    {
        active_tab = (ui_tab_t)tab;
        return;
    }

    if( UI_TAB_WIFI == active_tab && a_y >= TAB_BOTTOM )
    {
        size_t row = ( a_y - TAB_BOTTOM ) / ROW_HEIGHT;
        if( row < wifi_count && row < VISIBLE_ROWS )
        {
            selected_index = row;
            detail_open = true;
        }
    }
}

esp_err_t hotspotter_ui_init( void )
{
    active_tab = UI_TAB_WIFI;
    detail_open = false;
    selected_index = 0U;
    scan_generation = UINT32_MAX;
    pending_action.type = HOTSPOTTER_UI_ACTION_NONE;
    action_pending = false;
    (void)ble_scan_start();
    (void)wifi_service_passive_scan_start();
    last_scan_request_us = esp_timer_get_time();
    refresh_wifi_rows();
    render();
    return ESP_OK;
}

void hotspotter_ui_poll( void )
{
    refresh_wifi_rows();

    int64_t now = esp_timer_get_time();
    if( !wifi_service_scan_active() && now - last_scan_request_us >= WIFI_SCAN_INTERVAL_US )
    {
        if( ESP_OK == wifi_service_passive_scan_start() )
            last_scan_request_us = now;
    }

    gesture_t gesture;
    while( gesture_get( &gesture ) )
    {
        if( GESTURE_TAP == gesture.type )
            handle_tap( gesture.end_x, gesture.end_y );
    }

    static int64_t last_render_us;
    if( now - last_render_us >= 250000LL )
    {
        render();
        last_render_us = now;
    }
}

bool hotspotter_ui_take_action( hotspotter_ui_action_t *a_action )
{
    if( NULL == a_action || !action_pending )
        return false;
    *a_action = pending_action;
    action_pending = false;
    pending_action.type = HOTSPOTTER_UI_ACTION_NONE;
    return true;
}
