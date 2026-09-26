#include "gps.h"

#include "bsp/tdeck.h"
#include "core/event.h"
#include "services/time/time_service.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define GPS_UART UART_NUM_1
#define GPS_BAUD_PRIMARY 38400
#define GPS_BAUD_FALLBACK 9600
#define GPS_BAUD_PROBE_MS 1500U
#define GPS_RX_BUFFER 1024
#define GPS_LINE_MAX 128
#define GPS_FIX_STALE_MS 5000U
#define GPS_TIME_STALE_MS 5000U

static const char *TAG = "gps";
static bool initialized;
static bool baud_locked;
static int active_baud;
static int64_t baud_probe_started_us;
static char line[ GPS_LINE_MAX ];
static size_t line_length;
static gps_snapshot_t snapshot;
static int64_t location_updated_us;
static int64_t time_updated_us;
static bool fix_was_valid;

static bool checksum_valid( const char *text )
{
    if( !text || text[ 0 ] != '$' )
        return false;
    const char *star = strchr( text, '*' );
    if( !star || strlen( star ) < 3U )
        return false;
    unsigned checksum = 0U;
    for( const char *p = text + 1; p < star; ++p )
        checksum ^= (unsigned char)*p;
    char *end = NULL;
    unsigned expected = (unsigned)strtoul( star + 1, &end, 16 );
    return end == star + 3 && checksum == expected;
}
static bool parse_double( const char *text, double *value )
{
    if( !text || !value || !text[ 0 ] )
        return false;
    char *end = NULL;
    double parsed = strtod( text, &end );
    if( end == text || *end || !isfinite( parsed ) )
        return false;
    *value = parsed;
    return true;
}
static bool parse_long( const char *text, long *value )
{
    if( !text || !value || !text[ 0 ] )
        return false;
    char *end = NULL;
    long parsed = strtol( text, &end, 10 );
    if( end == text || *end )
        return false;
    *value = parsed;
    return true;
}
static bool coordinate( const char *value, char hemisphere, bool latitude, double *result )
{
    if( !result || ( latitude && hemisphere != 'N' && hemisphere != 'S' ) ||
        ( !latitude && hemisphere != 'E' && hemisphere != 'W' ) )
        return false;
    double raw;
    if( !parse_double( value, &raw ) || raw < 0.0 )
        return false;
    double degrees = floor( raw / 100.0 );
    double minutes = raw - degrees * 100.0;
    double max_degrees = latitude ? 90.0 : 180.0;
    if( minutes < 0.0 || minutes >= 60.0 || degrees > max_degrees ||
        ( degrees == max_degrees && minutes > 0.0 ) )
        return false;
    double converted = degrees + minutes / 60.0;
    if( hemisphere == 'S' || hemisphere == 'W' )
        converted = -converted;
    *result = converted;
    return true;
}
static int64_t days_from_civil( int year, unsigned month, unsigned day )
{
    year -= month <= 2U;
    int era = ( year >= 0 ? year : year - 399 ) / 400;
    unsigned yoe = (unsigned)( year - era * 400 );
    int adjusted_month = (int)month + ( month > 2U ? -3 : 9 );
    unsigned doy = ( 153U * (unsigned)adjusted_month + 2U ) / 5U + day - 1U;
    unsigned doe = yoe * 365U + yoe / 4U - yoe / 100U + doy;
    return (int64_t)era * 146097LL + (int64_t)doe - 719468LL;
}
static bool digits( const char *text, size_t count )
{
    if( !text )
        return false;
    for( size_t i = 0; i < count; ++i )
        if( text[ i ] < '0' || text[ i ] > '9' )
            return false;
    return true;
}
static bool leap( int year )
{
    return year % 4 == 0 && ( year % 100 != 0 || year % 400 == 0 );
}
static unsigned month_days( int year, unsigned month )
{
    static const uint8_t days[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if( month < 1U || month > 12U )
        return 0U;
    return month == 2U && leap( year ) ? 29U : days[ month - 1U ];
}
static bool parse_epoch( const char *time_text, const char *date_text, time_t *epoch )
{
    if( !time_text || !date_text || !epoch || strlen( time_text ) < 6U ||
        strlen( date_text ) != 6U || !digits( time_text, 6U ) || !digits( date_text, 6U ) )
        return false;
    int hour = ( time_text[ 0 ] - '0' ) * 10 + ( time_text[ 1 ] - '0' );
    int minute = ( time_text[ 2 ] - '0' ) * 10 + ( time_text[ 3 ] - '0' );
    int second = ( time_text[ 4 ] - '0' ) * 10 + ( time_text[ 5 ] - '0' );
    unsigned day = (unsigned)( ( date_text[ 0 ] - '0' ) * 10 + ( date_text[ 1 ] - '0' ) );
    unsigned month = (unsigned)( ( date_text[ 2 ] - '0' ) * 10 + ( date_text[ 3 ] - '0' ) );
    int yy = ( date_text[ 4 ] - '0' ) * 10 + ( date_text[ 5 ] - '0' );
    int year = yy >= 80 ? 1900 + yy : 2000 + yy;
    if( hour > 23 || minute > 59 || second > 60 || year < 2020 || year > 2099 || day < 1U ||
        day > month_days( year, month ) )
        return false;
    *epoch = (time_t)( days_from_civil( year, month, day ) * 86400LL + hour * 3600LL +
                       minute * 60LL + second );
    return true;
}
static size_t split( char *payload, char *fields[], size_t capacity )
{
    size_t count = 0;
    char *p = payload;
    while( p && count < capacity )
    {
        fields[ count++ ] = p;
        char *comma = strchr( p, ',' );
        if( !comma )
            break;
        *comma = '\0';
        p = comma + 1;
    }
    return count;
}
static void parse_rmc( char *payload )
{
    char *fields[ 16 ];
    size_t count = split( payload, fields, 16U );
    if( count < 9U || fields[ 1 ][ 0 ] != 'A' )
        return;
    double lat, lon;
    if( coordinate( fields[ 2 ], fields[ 3 ][ 0 ], true, &lat ) &&
        coordinate( fields[ 4 ], fields[ 5 ][ 0 ], false, &lon ) )
    {
        snapshot.latitude_deg = lat;
        snapshot.longitude_deg = lon;
        snapshot.location_valid = true;
        location_updated_us = esp_timer_get_time();
    }
    double knots;
    if( parse_double( fields[ 6 ], &knots ) && knots >= 0.0 )
        snapshot.speed_mps = (float)( knots * 0.514444 );
    time_t epoch;
    if( parse_epoch( fields[ 0 ], fields[ 8 ], &epoch ) )
    {
        snapshot.utc_epoch = epoch;
        snapshot.time_valid = true;
        time_updated_us = esp_timer_get_time();
        (void)time_service_offer( epoch, TIME_SOURCE_GPS );
    }
}
static void parse_gga( char *payload )
{
    char *fields[ 16 ];
    size_t count = split( payload, fields, 16U );
    long quality;
    if( count < 9U || !parse_long( fields[ 5 ], &quality ) || quality <= 0 )
        return;
    double lat, lon;
    if( coordinate( fields[ 1 ], fields[ 2 ][ 0 ], true, &lat ) &&
        coordinate( fields[ 3 ], fields[ 4 ][ 0 ], false, &lon ) )
    {
        snapshot.latitude_deg = lat;
        snapshot.longitude_deg = lon;
        snapshot.location_valid = true;
        location_updated_us = esp_timer_get_time();
    }
    long satellites;
    if( parse_long( fields[ 6 ], &satellites ) )
        snapshot.satellites = (uint8_t)( satellites < 0 ? 0 : satellites > 255 ? 255 : satellites );
    double altitude;
    if( parse_double( fields[ 8 ], &altitude ) )
        snapshot.altitude_m = (float)altitude;
}
static void parse_line( char *text )
{
    if( !checksum_valid( text ) )
        return;
    char *star = strchr( text, '*' );
    *star = '\0';
    char *payload = text + 1;
    char *comma = strchr( payload, ',' );
    if( !comma )
        return;
    *comma = '\0';
    size_t len = strlen( payload );
    if( len >= 3U && strcmp( payload + len - 3U, "RMC" ) == 0 )
    {
        baud_locked = true;
        snapshot.available = true;
        parse_rmc( comma + 1 );
    }
    else if( len >= 3U && strcmp( payload + len - 3U, "GGA" ) == 0 )
    {
        baud_locked = true;
        snapshot.available = true;
        parse_gga( comma + 1 );
    }
}

esp_err_t gps_init( void )
{
    memset( &snapshot, 0, sizeof( snapshot ) );
    line_length = 0;
    baud_locked = false;
    active_baud = GPS_BAUD_PRIMARY;
    uart_config_t cfg = { .baud_rate = GPS_BAUD_PRIMARY,
                          .data_bits = UART_DATA_8_BITS,
                          .parity = UART_PARITY_DISABLE,
                          .stop_bits = UART_STOP_BITS_1,
                          .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
                          .source_clk = UART_SCLK_DEFAULT };
    esp_err_t err = uart_driver_install( GPS_UART, GPS_RX_BUFFER, 0, 0, NULL, 0 );
    if( err != ESP_OK )
        return err;
    if( ( err = uart_param_config( GPS_UART, &cfg ) ) != ESP_OK ||
        ( err = uart_set_pin( GPS_UART,
                              TDECK_GPS_TX_PIN,
                              TDECK_GPS_RX_PIN,
                              UART_PIN_NO_CHANGE,
                              UART_PIN_NO_CHANGE ) ) != ESP_OK )
    {
        uart_driver_delete( GPS_UART );
        return err;
    }
    baud_probe_started_us = esp_timer_get_time();
    initialized = true;
    ESP_LOGI( TAG, "GPS UART1 RX=%d TX=%d", TDECK_GPS_RX_PIN, TDECK_GPS_TX_PIN );
    return ESP_OK;
}

void gps_poll( void )
{
    if( !initialized )
        return;
    uint8_t buffer[ 128 ];
    int received = uart_read_bytes( GPS_UART, buffer, sizeof( buffer ), 0 );
    for( int i = 0; i < received; ++i )
    {
        char c = (char)buffer[ i ];
        if( c == '\n' )
        {
            line[ line_length ] = '\0';
            if( line_length )
                parse_line( line );
            line_length = 0;
        }
        else if( c != '\r' )
        {
            if( line_length + 1U < sizeof( line ) )
                line[ line_length++ ] = c;
            else
                line_length = 0;
        }
    }
    int64_t now = esp_timer_get_time();
    if( !baud_locked && ( now - baud_probe_started_us ) / 1000LL >= GPS_BAUD_PROBE_MS )
    {
        active_baud = active_baud == GPS_BAUD_PRIMARY ? GPS_BAUD_FALLBACK : GPS_BAUD_PRIMARY;
        if( uart_set_baudrate( GPS_UART, active_baud ) == ESP_OK )
            uart_flush_input( GPS_UART );
        baud_probe_started_us = now;
        line_length = 0;
    }
    if( snapshot.location_valid && ( now - location_updated_us ) / 1000LL > GPS_FIX_STALE_MS )
        snapshot.location_valid = false;
    if( snapshot.time_valid && ( now - time_updated_us ) / 1000LL > GPS_TIME_STALE_MS )
        snapshot.time_valid = false;
    if( snapshot.location_valid != fix_was_valid )
    {
        event_emit( snapshot.location_valid ? EVENT_GPS_FIX_ACQUIRED : EVENT_GPS_FIX_LOST,
                    EVENT_SOURCE_SYSTEM,
                    0 );
        fix_was_valid = snapshot.location_valid;
    }
}

bool gps_snapshot_get( gps_snapshot_t *out )
{
    if( !out || !initialized )
        return false;
    *out = snapshot;
    int64_t now = esp_timer_get_time();
    out->location_age_ms =
        location_updated_us ? (uint32_t)( ( now - location_updated_us ) / 1000LL ) : UINT32_MAX;
    out->time_age_ms =
        time_updated_us ? (uint32_t)( ( now - time_updated_us ) / 1000LL ) : UINT32_MAX;
    return true;
}

bool gps_available( void )
{
    return initialized;
}
