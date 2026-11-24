/**
    serial_commands.c : Core serial control commands
    Description: Device status, memory, view switching, touch/trackball/keyboard injection,
                 screen capture, SD card browsing, network inspection and test helpers. Services
                 register their own commands (capture, upload, home) beside these.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "serial_commands.h"

#include "firmware_identity.h"
#include "services/capture/capture_service.h"
#include "services/characterization/characterization_service.h"
#include "services/connectivity/connectivity_service.h"
#include "services/control/serial_control.h"
#include "services/display/display.h"
#include "services/display/display_idle.h"
#include "services/gps/gps.h"
#include "services/home/home_service.h"
#include "services/input/input.h"
#include "services/power/battery.h"
#include "services/profile/profile_service.h"
#include "services/storage/storage.h"
#include "services/time/time_service.h"
#include "services/update/ota_signature.h"
#include "services/upload/upload_service.h"
#include "services/wireless/wifi_service.h"
#include "ui/lvgl_port.h"
#include "ui/ui_shell.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"

#include <dirent.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define SCREEN_RAW_CHUNK 96U /* RLE bytes per line; base64 grows it to 128 characters. */
#define SD_CAT_MAX 1024U

/** The release key this firmware trusts for OTA builds; compare with RELEASING.md. */
static void release_key_command( int a_argc, char *const a_argv[] )
{
    (void)a_argc;
    (void)a_argv;
    serial_control_reply( "release key fingerprint=%s", ota_signature_key_fingerprint() );
}

static void heap_command( int a_argc, char *const a_argv[] )
{
    (void)a_argc;
    (void)a_argv;
    serial_control_reply(
        "internal=%u largest_internal=%u dma=%u largest_dma=%u psram=%u largest_psram=%u "
        "min_internal=%u",
        (unsigned)heap_caps_get_free_size( MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT ),
        (unsigned)heap_caps_get_largest_free_block( MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT ),
        (unsigned)heap_caps_get_free_size( MALLOC_CAP_DMA ),
        (unsigned)heap_caps_get_largest_free_block( MALLOC_CAP_DMA ),
        (unsigned)heap_caps_get_free_size( MALLOC_CAP_SPIRAM ),
        (unsigned)heap_caps_get_largest_free_block( MALLOC_CAP_SPIRAM ),
        (unsigned)heap_caps_get_minimum_free_size( MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT ) );
}

static void status_command( int a_argc, char *const a_argv[] )
{
    (void)a_argc;
    (void)a_argv;
    hotspotter_wifi_status_t wifi;
    wifi_service_status( &wifi );
    connectivity_status_t connectivity;
    connectivity_service_status( &connectivity );
    capture_status_t capture;
    capture_service_status( &capture );
    upload_status_t upload;
    upload_service_status( &upload );
    home_status_t home;
    home_service_status( &home );
    gps_snapshot_t gps = { 0 };
    (void)gps_snapshot_get( &gps );
    battery_status_t battery = { 0 };
    (void)battery_get_status( &battery );
    serial_control_reply(
        "version=%s uptime_s=%lld reset=%d view=%s page=\"%s\" depth=%u locked=%d display=%d",
        firmware_identity()->version,
        (long long)( esp_timer_get_time() / 1000000LL ),
        (int)esp_reset_reason(),
        ui_shell_view_name( ui_shell_current() ),
        ui_page_title(),
        (unsigned)ui_page_depth(),
        input_locked() ? 1 : 0,
        (int)display_idle_state() );
    serial_control_reply( "wifi=%d ssid=\"%s\" conn_client=%d conn_state=%d aps=%u busy=%d",
                          (int)wifi.state,
                          wifi.ssid,
                          (int)connectivity.client,
                          (int)connectivity.state,
                          (unsigned)characterization_service_access_point_count(),
                          characterization_service_busy() ? 1 : 0 );
    serial_control_reply( "sd=%d encrypted=%d time=%d gps=%d fix=%d sats=%u battery=%u%%",
                          storage_is_available() ? 1 : 0,
                          storage_is_encrypted() ? 1 : 0,
                          time_service_valid() ? 1 : 0,
                          gps.available ? 1 : 0,
                          gps.location_valid ? 1 : 0,
                          gps.satellites,
                          battery.percentage );
    serial_control_reply( "capture=%d \"%s\" saved=%" PRIu64 " upload=%d \"%s\" home=%d \"%s\"",
                          (int)capture.state,
                          capture.reason,
                          capture.frames_saved,
                          (int)upload.state,
                          upload.message,
                          home.present ? home.index : -1,
                          home.text );
}

static void view_command( int a_argc, char *const a_argv[] )
{
    if( a_argc < 2 )
    {
        for( int view = 0; view < (int)UI_VIEW_COUNT; ++view )
            serial_control_reply( "%d %s%s",
                                  view + 1,
                                  ui_shell_view_name( (ui_view_id_t)view ),
                                  view == (int)ui_shell_current() ? " *" : "" );
        return;
    }
    display_idle_note_activity();
    for( int view = 0; view < (int)UI_VIEW_COUNT; ++view )
    {
        if( 0 == strcasecmp( a_argv[ 1 ], ui_shell_view_name( (ui_view_id_t)view ) ) ||
            atoi( a_argv[ 1 ] ) == view + 1 )
        {
            ui_shell_show( (ui_view_id_t)view );
            serial_control_reply( "view %s", ui_shell_view_name( (ui_view_id_t)view ) );
            return;
        }
    }
    serial_control_reply( "unknown view '%s'", a_argv[ 1 ] );
}

static void back_command( int a_argc, char *const a_argv[] )
{
    (void)a_argc;
    (void)a_argv;
    display_idle_note_activity();
    if( 0U < ui_page_depth() )
        ui_page_pop();
    serial_control_reply( "depth=%u", (unsigned)ui_page_depth() );
}

static void tap_command( int a_argc, char *const a_argv[] )
{
    if( a_argc < 3 )
    {
        serial_control_reply( "usage: tap <x> <y> [ms]" );
        return;
    }
    const int x = atoi( a_argv[ 1 ] );
    const int y = atoi( a_argv[ 2 ] );
    const uint32_t duration = a_argc > 3 ? (uint32_t)atoi( a_argv[ 3 ] ) : 80U;
    serial_control_reply( "%s", lvgl_port_inject_touch( x, y, x, y, duration ) ? "tap" : "busy" );
}

static void swipe_command( int a_argc, char *const a_argv[] )
{
    if( a_argc < 5 )
    {
        serial_control_reply( "usage: swipe <x0> <y0> <x1> <y1> [ms]" );
        return;
    }
    const uint32_t duration = a_argc > 5 ? (uint32_t)atoi( a_argv[ 5 ] ) : 300U;
    serial_control_reply( "%s",
                          lvgl_port_inject_touch( atoi( a_argv[ 1 ] ),
                                                  atoi( a_argv[ 2 ] ),
                                                  atoi( a_argv[ 3 ] ),
                                                  atoi( a_argv[ 4 ] ),
                                                  duration )
                              ? "swipe"
                              : "busy" );
}

static void key_command( int a_argc, char *const a_argv[] )
{
    static const struct
    {
        const char *name;
        input_type_t type;
        int32_t value;
    } keys[] = {
        { "up", INPUT_UP, 0 },
        { "down", INPUT_DOWN, 0 },
        { "left", INPUT_LEFT, 0 },
        { "right", INPUT_RIGHT, 0 },
        { "select", INPUT_SELECT, 0 },
        { "long", INPUT_LONG_SELECT, 0 },
        { "back", INPUT_BACK, 0 },
        { "enter", INPUT_CHARACTER, '\r' },
        { "backspace", INPUT_CHARACTER, '\b' },
        { "space", INPUT_CHARACTER, ' ' },
    };
    if( a_argc < 2 )
    {
        serial_control_reply(
            "usage: key <up|down|left|right|select|long|back|enter|backspace|space> [count]" );
        return;
    }
    const int count = a_argc > 2 ? atoi( a_argv[ 2 ] ) : 1;
    for( size_t index = 0U; index < sizeof( keys ) / sizeof( keys[ 0 ] ); ++index )
    {
        if( 0 != strcasecmp( keys[ index ].name, a_argv[ 1 ] ) )
            continue;
        display_idle_note_activity();
        int sent = 0;
        for( int repeat = 0; repeat < count && repeat < 16; ++repeat )
            sent += input_inject( keys[ index ].type, keys[ index ].value ) ? 1 : 0;
        serial_control_reply( "sent=%d", sent );
        return;
    }
    serial_control_reply( "unknown key '%s'", a_argv[ 1 ] );
}

static void type_command( int a_argc, char *const a_argv[] )
{
    display_idle_note_activity();
    int sent = 0;
    for( int word = 1; word < a_argc; ++word )
    {
        if( word > 1 )
            sent += input_inject( INPUT_CHARACTER, ' ' ) ? 1 : 0;
        for( const char *cursor = a_argv[ word ]; '\0' != *cursor; ++cursor )
            sent += input_inject( INPUT_CHARACTER, (unsigned char)*cursor ) ? 1 : 0;
    }
    serial_control_reply( "typed=%d", sent );
}

/* Run-length encode RGB565 as (count, low, high) triplets; UI frames compress ~20x. */
static void screen_command( int a_argc, char *const a_argv[] )
{
    (void)a_argc;
    (void)a_argv;
    const uint16_t *pixels = display_framebuffer();
    if( NULL == pixels )
    {
        serial_control_reply( "no framebuffer" );
        return;
    }
    const size_t total = display_framebuffer_pixels();
    /* Header, data and trailer all take the raw path so nothing reorders them. */
    esp_log_level_set( "*", ESP_LOG_NONE );
    char marker[ 80 ];
    int marker_length = snprintf( marker,
                                  sizeof( marker ),
                                  SERIAL_CONTROL_PREFIX "screen %u %u rle565\n",
                                  DISPLAY_WIDTH,
                                  DISPLAY_HEIGHT );
    (void)serial_control_write_raw( marker, (size_t)marker_length, 1000U );
    uint8_t raw[ SCREEN_RAW_CHUNK ];
    size_t raw_length = 0U;
    unsigned char encoded[ 4U + ( SCREEN_RAW_CHUNK / 3U + 1U ) * 4U + 4U ];
    uint32_t checksum = 0U;
    size_t lines = 0U;
    size_t index = 0U;
    while( index < total )
    {
        const uint16_t value = pixels[ index ];
        size_t run = 1U;
        while( index + run < total && run < 255U && pixels[ index + run ] == value )
            ++run;
        raw[ raw_length++ ] = (uint8_t)run;
        raw[ raw_length++ ] = (uint8_t)value;
        raw[ raw_length++ ] = (uint8_t)( value >> 8 );
        checksum = checksum * 31U + value * (uint32_t)run;
        index += run;
        if( raw_length + 3U > SCREEN_RAW_CHUNK || index >= total )
        {
            size_t encoded_length = 0U;
            encoded[ 0 ] = 'S';
            encoded[ 1 ] = ':';
            (void)mbedtls_base64_encode(
                encoded + 2U, sizeof( encoded ) - 4U, &encoded_length, raw, raw_length );
            encoded[ 2U + encoded_length ] = '\n';
            (void)serial_control_write_raw( encoded, 3U + encoded_length, 1000U );
            raw_length = 0U;
            ++lines;
            if( 0U == lines % 64U )
                vTaskDelay( 1 );
        }
    }
    marker_length = snprintf( marker,
                              sizeof( marker ),
                              SERIAL_CONTROL_PREFIX "screen end lines=%u checksum=%08" PRIx32 "\n",
                              (unsigned)lines,
                              checksum );
    (void)serial_control_write_raw( marker, (size_t)marker_length, 1000U );
    esp_log_level_set( "*", ESP_LOG_INFO );
}

static void sd_list( const char *a_directory, int a_depth )
{
    DIR *directory = opendir( a_directory );
    if( NULL == directory )
    {
        serial_control_reply( "cannot open %s", a_directory );
        return;
    }
    struct dirent *entry = NULL;
    while( NULL != ( entry = readdir( directory ) ) )
    {
        char path[ 320 ];
        snprintf( path, sizeof( path ), "%.60s/%s", a_directory, entry->d_name );
        struct stat info;
        if( 0 != stat( path, &info ) )
            continue;
        const bool is_directory = S_ISDIR( info.st_mode );
        serial_control_reply( "%c %10ld %s",
                              is_directory ? 'd' : '-',
                              (long)info.st_size,
                              path + strlen( STORAGE_MOUNT_POINT ) );
        if( is_directory && a_depth < 3 )
            sd_list( path, a_depth + 1 );
    }
    closedir( directory );
}

static void sd_command( int a_argc, char *const a_argv[] )
{
    if( !storage_is_available() )
    {
        serial_control_reply( "sd unavailable: %s", storage_status_text() );
        return;
    }
    if( a_argc >= 3 && 0 == strcmp( a_argv[ 1 ], "cat" ) )
    {
        char path[ 200 ];
        snprintf( path, sizeof( path ), STORAGE_MOUNT_POINT "/%s", a_argv[ 2 ] );
        FILE *file = fopen( path, "rb" );
        if( NULL == file )
        {
            serial_control_reply( "cannot open %s", a_argv[ 2 ] );
            return;
        }
        const long offset = a_argc > 3 ? atol( a_argv[ 3 ] ) : 0L;
        size_t limit = a_argc > 4 ? (size_t)atol( a_argv[ 4 ] ) : SD_CAT_MAX;
        if( limit > SD_CAT_MAX )
            limit = SD_CAT_MAX;
        if( offset < 0 )
            (void)fseek( file, offset, SEEK_END );
        else
            (void)fseek( file, offset, SEEK_SET );
        static char buffer[ SD_CAT_MAX + 1U ];
        const size_t length = fread( buffer, 1U, limit, file );
        fclose( file );
        buffer[ length ] = '\0';
        char line[ 150 ];
        size_t used = 0U;
        for( size_t index = 0U; index < length; ++index )
        {
            const unsigned char byte = (unsigned char)buffer[ index ];
            if( '\n' == byte || used + 5U >= sizeof( line ) )
            {
                line[ used ] = '\0';
                serial_control_reply( "%s", line );
                used = 0U;
                if( '\n' == byte )
                    continue;
            }
            if( byte >= 0x20U && byte < 0x7FU )
                line[ used++ ] = (char)byte;
            else
                used += (size_t)snprintf( &line[ used ], sizeof( line ) - used, "\\x%02x", byte );
        }
        if( 0U < used )
        {
            line[ used ] = '\0';
            serial_control_reply( "%s", line );
        }
        return;
    }
    if( a_argc >= 3 && 0 == strcmp( a_argv[ 1 ], "hex" ) )
    {
        char path[ 200 ];
        snprintf( path, sizeof( path ), STORAGE_MOUNT_POINT "/%s", a_argv[ 2 ] );
        FILE *file = fopen( path, "rb" );
        if( NULL == file )
        {
            serial_control_reply( "cannot open %s", a_argv[ 2 ] );
            return;
        }
        const long offset = a_argc > 3 ? atol( a_argv[ 3 ] ) : 0L;
        size_t limit = a_argc > 4 ? (size_t)atol( a_argv[ 4 ] ) : 256U;
        if( limit > 4096U )
            limit = 4096U;
        (void)fseek( file, offset, SEEK_SET );
        uint8_t bytes[ 32 ];
        size_t done = 0U;
        while( done < limit )
        {
            const size_t want = limit - done < sizeof( bytes ) ? limit - done : sizeof( bytes );
            const size_t got = fread( bytes, 1U, want, file );
            if( 0U == got )
                break;
            char line[ 80 ];
            size_t used = 0U;
            for( size_t index = 0U; index < got; ++index )
                used += (size_t)snprintf(
                    &line[ used ], sizeof( line ) - used, "%02x", bytes[ index ] );
            serial_control_reply( "x %08lx %s", (unsigned long)( offset + (long)done ), line );
            done += got;
        }
        fclose( file );
        return;
    }
    if( a_argc >= 2 && 0 == strcmp( a_argv[ 1 ], "ls" ) )
    {
        char path[ 200 ];
        snprintf( path,
                  sizeof( path ),
                  STORAGE_MOUNT_POINT "%s%s",
                  a_argc >= 3 ? "/" : "",
                  a_argc >= 3 ? a_argv[ 2 ] : "" );
        sd_list( path, 0 );
        return;
    }
    uint64_t total = 0U;
    uint64_t free_bytes = 0U;
    (void)storage_get_capacity( &total, &free_bytes );
    serial_control_reply( "encrypted=%d total=%llu free=%llu (sd ls [dir] | sd cat <path> [offset] "
                          "[bytes] | sd hex <path> [offset] [bytes])",
                          storage_is_encrypted() ? 1 : 0,
                          (unsigned long long)total,
                          (unsigned long long)free_bytes );
}

static void aps_command( int a_argc, char *const a_argv[] )
{
    (void)a_argc;
    (void)a_argv;
    const size_t count = characterization_service_access_point_count();
    for( size_t index = 0U; index < count && index < 40U; ++index )
    {
        const characterization_ap_view_t *ap = characterization_service_access_point_at( index );
        if( NULL == ap )
            continue;
        serial_control_reply( "%02X:%02X:%02X:%02X:%02X:%02X %4d ch%-2u %-6s status=%d checked=%d "
                              "eligible=%d activity=%d \"%s\"",
                              ap->bssid[ 0 ],
                              ap->bssid[ 1 ],
                              ap->bssid[ 2 ],
                              ap->bssid[ 3 ],
                              ap->bssid[ 4 ],
                              ap->bssid[ 5 ],
                              ap->rssi_dbm,
                              ap->channel,
                              ap->security_label,
                              (int)ap->status,
                              ap->characterized ? 1 : 0,
                              ap->eligible ? 1 : 0,
                              (int)ap->characterization_activity,
                              ap->ssid );
    }
    serial_control_reply( "%u access points", (unsigned)count );
}

/* cred <password> <ssid words...>: save a password for the network with that SSID, then check it. */
static void cred_command( int a_argc, char *const a_argv[] )
{
    if( a_argc < 3 )
    {
        serial_control_reply( "usage: cred <password|-> <ssid>   (- forgets the password)" );
        return;
    }
    char ssid[ 33 ] = "";
    for( int word = 2; word < a_argc; ++word )
    {
        if( word > 2 )
            strlcat( ssid, " ", sizeof( ssid ) );
        strlcat( ssid, a_argv[ word ], sizeof( ssid ) );
    }
    const size_t count = characterization_service_known_access_point_count();
    for( size_t index = 0U; index < count; ++index )
    {
        const characterization_ap_view_t *ap =
            characterization_service_known_access_point_at( index );
        if( NULL == ap || 0 != strcmp( ap->ssid, ssid ) )
            continue;
        esp_err_t result = ESP_OK;
        if( 0 == strcmp( a_argv[ 1 ], "-" ) )
        {
            const hotspotter_network_profile_t *profile =
                profile_service_find( ssid, ap->auth_mode );
            result = NULL != profile ? profile_service_remove( profile->id ) : ESP_ERR_NOT_FOUND;
        }
        else
            result = profile_service_save( ssid, ap->auth_mode, a_argv[ 1 ], NULL );
        characterization_service_profiles_changed();
        if( ESP_OK == result && 0 != strcmp( a_argv[ 1 ], "-" ) )
            (void)characterization_service_request( ap->bssid );
        serial_control_reply( "%s", esp_err_to_name( result ) );
        return;
    }
    serial_control_reply( "no known network \"%s\"", ssid );
}

static void check_command( int a_argc, char *const a_argv[] )
{
    if( a_argc < 2 )
    {
        serial_control_reply( "usage: check <ssid>" );
        return;
    }
    char ssid[ 33 ] = "";
    for( int word = 1; word < a_argc; ++word )
    {
        if( word > 1 )
            strlcat( ssid, " ", sizeof( ssid ) );
        strlcat( ssid, a_argv[ word ], sizeof( ssid ) );
    }
    const characterization_ap_view_t *best = NULL;
    const size_t count = characterization_service_access_point_count();
    for( size_t index = 0U; index < count; ++index )
    {
        const characterization_ap_view_t *ap = characterization_service_access_point_at( index );
        if( NULL != ap && 0 == strcmp( ap->ssid, ssid ) &&
            ( NULL == best || ap->rssi_dbm > best->rssi_dbm ) )
            best = ap;
    }
    serial_control_reply( "%s",
                          NULL != best
                              ? esp_err_to_name( characterization_service_request( best->bssid ) )
                              : "not in range" );
}

static void profiles_command( int a_argc, char *const a_argv[] )
{
    (void)a_argc;
    (void)a_argv;
    for( size_t index = 0U; index < profile_service_count(); ++index )
    {
        const hotspotter_network_profile_t *profile = profile_service_at( index );
        serial_control_reply( "profile id=%s ssid=\"%s\" min=%s bssids=%u",
                              profile->id,
                              profile->ssid,
                              profile_service_security_label( profile->min_security ),
                              (unsigned)profile->bssid_count );
    }
    const size_t count = characterization_service_access_point_count();
    for( size_t index = 0U; index < count; ++index )
    {
        const characterization_ap_view_t *ap = characterization_service_access_point_at( index );
        if( NULL == ap || CREDENTIAL_NOT_NEEDED == ap->credential )
            continue;
        serial_control_reply( "ap %02X:%02X:%02X:%02X:%02X:%02X cred=%s profile=%s last=%s \"%s\"",
                              ap->bssid[ 0 ],
                              ap->bssid[ 1 ],
                              ap->bssid[ 2 ],
                              ap->bssid[ 3 ],
                              ap->bssid[ 4 ],
                              ap->bssid[ 5 ],
                              characterization_credential_label( ap->credential ),
                              '\0' != ap->profile_id[ 0 ] ? ap->profile_id : "-",
                              characterization_attempt_label( ap->last_attempt ),
                              ap->ssid );
    }
}

static void checking_command( int a_argc, char *const a_argv[] )
{
    characterization_settings_t settings;
    characterization_service_settings( &settings );
    for( int word = 1; word + 1 < a_argc; word += 2 )
    {
        if( 0 == strcmp( a_argv[ word ], "auto" ) )
            settings.auto_check = 0 == strcmp( a_argv[ word + 1 ], "on" );
        else if( 0 == strcmp( a_argv[ word ], "match" ) )
            settings.match_distance_m = (uint16_t)atoi( a_argv[ word + 1 ] );
    }
    if( a_argc > 1 )
        serial_control_reply(
            "%s", esp_err_to_name( characterization_service_set_settings( &settings ) ) );
    characterization_service_settings( &settings );
    serial_control_reply( "auto=%d match_m=%u busy=%d",
                          settings.auto_check ? 1 : 0,
                          settings.match_distance_m,
                          characterization_service_busy() ? 1 : 0 );
}

static void display_command( int a_argc, char *const a_argv[] )
{
    display_idle_policy_t policy;
    display_idle_get_policy( &policy );
    for( int word = 1; word + 1 < a_argc; word += 2 )
    {
        const int value = atoi( a_argv[ word + 1 ] );
        if( 0 == strcmp( a_argv[ word ], "brightness" ) )
            policy.brightness_percent = (uint8_t)value;
        else if( 0 == strcmp( a_argv[ word ], "dim" ) )
            policy.dim_timeout_seconds = (uint16_t)value;
        else if( 0 == strcmp( a_argv[ word ], "off" ) )
            policy.off_timeout_seconds = (uint16_t)value;
    }
    if( a_argc > 1 )
        serial_control_reply( "%s", esp_err_to_name( display_idle_set_policy( &policy ) ) );
    display_idle_get_policy( &policy );
    serial_control_reply( "brightness=%u dim_s=%u off_s=%u",
                          policy.brightness_percent,
                          policy.dim_timeout_seconds,
                          policy.off_timeout_seconds );
}

static void reboot_command( int a_argc, char *const a_argv[] )
{
    (void)a_argc;
    (void)a_argv;
    serial_control_reply( "rebooting" );
    vTaskDelay( pdMS_TO_TICKS( 100U ) );
    esp_restart();
}

void serial_commands_register( void )
{
    (void)serial_control_register(
        "status", "device, view, radio, storage, capture, upload, home", status_command );
    (void)serial_control_register( "heap", "free internal, DMA and PSRAM memory", heap_command );
    (void)serial_control_register( "release-key",
                                   ": fingerprint of the key OTA builds must be signed with",
                                   release_key_command );
    (void)serial_control_register( "view", "[name|1-6]: list or show a view", view_command );
    (void)serial_control_register( "back", "close the top page", back_command );
    (void)serial_control_register( "tap", "<x> <y> [ms]: touch the screen", tap_command );
    (void)serial_control_register(
        "swipe", "<x0> <y0> <x1> <y1> [ms]: drag on the screen", swipe_command );
    (void)serial_control_register( "key", "<name> [count]: trackball or special key", key_command );
    (void)serial_control_register( "type", "<text>: type on the keyboard", type_command );
    (void)serial_control_register(
        "screen", "dump the framebuffer (tools/serial_control.py --screenshot)", screen_command );
    (void)serial_control_register(
        "sd", "[ls [dir] | cat <path> [offset] [bytes]]: SD card", sd_command );
    (void)serial_control_register(
        "aps", "access points the scanner currently knows", aps_command );
    (void)serial_control_register(
        "cred", "<password|-> <ssid>: save or forget a password", cred_command );
    (void)serial_control_register(
        "check", "<ssid>: check the strongest AP of a network now", check_command );
    (void)serial_control_register( "reboot", "restart the device", reboot_command );
    (void)serial_control_register( "profiles", "saved passwords (no secrets)", profiles_command );
    (void)serial_control_register(
        "display", "[brightness <pct>] [dim <s>] [off <s>]: display timeouts", display_command );
    (void)serial_control_register( "checking",
                                   "[auto on|off] [match <m>]: automatic checks and Match distance",
                                   checking_command );
}
