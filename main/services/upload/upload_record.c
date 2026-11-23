/**
    upload_record.c : SD line to RFScoutWeb record translation for the upload service
    Description: Maps Hotspotter's history, sightings, breadcrumb and log lines onto the schema 3
                 record shape RFScoutWeb stores (seq, type, utc, lat, lon, bssid, ssid, rssi,
                 raw). The server decodes utc, rssi and seq as integers, so those are written
                 as integer literals rather than through cJSON's double formatting.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "upload_record.h"

#include <ctype.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/** Hotspotter characterization history line format this translation understands. */
#define UPLOAD_RECORD_HISTORY_FORMAT 1
/** Characterization status codes as written by the history journal. */
#define UPLOAD_RECORD_STATUS_RED 0
#define UPLOAD_RECORD_STATUS_YELLOW 1
#define UPLOAD_RECORD_STATUS_GREEN 2
/** Prefix of the first line of every log ring file. */
#define UPLOAD_RECORD_LOG_SEQUENCE_PREFIX "{\"type\":\"sequence\",\"sequence\":"
/** Longest file name the name rules compare against. */
#define UPLOAD_RECORD_NAME_MAX 48U

/* --- Small JSON helpers ----------------------------------------------------------------------- */

static bool json_number( const cJSON *a_object, const char *a_key, double *a_value )
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive( a_object, a_key );
    if( !cJSON_IsNumber( item ) || !isfinite( item->valuedouble ) )
    {
        return false;
    }
    *a_value = item->valuedouble;
    return true;
}

static const char *json_string( const cJSON *a_object, const char *a_key )
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive( a_object, a_key );
    return cJSON_IsString( item ) && NULL != item->valuestring ? item->valuestring : NULL;
}

/** @brief Whole part of a finite number, clamped to the int64_t range. */
static int64_t whole_number( double a_value )
{
    const double floored = floor( a_value );
    if( floored >= 9.2e18 )
    {
        return INT64_MAX;
    }
    if( floored <= -9.2e18 )
    {
        return INT64_MIN;
    }
    return (int64_t)floored;
}

/** @brief Add an exact integer literal; cJSON prints large doubles in exponent form. */
static bool add_integer( cJSON *a_object, const char *a_key, int64_t a_value )
{
    char text[ 24 ];
    (void)snprintf( text, sizeof( text ), "%" PRId64, a_value );
    return NULL != cJSON_AddRawToObject( a_object, a_key, text );
}

static bool add_seq( cJSON *a_object, uint64_t a_seq )
{
    char text[ 24 ];
    (void)snprintf( text, sizeof( text ), "%" PRIu64, a_seq );
    return NULL != cJSON_AddRawToObject( a_object, "seq", text );
}

/** @brief Read an IPv4 address stored as an lwIP u32; false when absent or out of range. */
static bool json_ipv4( const cJSON *a_object, const char *a_key, int64_t *a_value )
{
    double value = 0.0;
    if( !json_number( a_object, a_key, &value ) || value < 0.0 || value > (double)UINT32_MAX )
    {
        return false;
    }
    *a_value = whole_number( value );
    return true;
}

static bool position_valid( double a_latitude_deg, double a_longitude_deg )
{
    return isfinite( a_latitude_deg ) && isfinite( a_longitude_deg ) && a_latitude_deg >= -90.0 &&
           a_latitude_deg <= 90.0 && a_longitude_deg >= -180.0 && a_longitude_deg <= 180.0;
}

/** Fields every record type may carry, in the order they are written. */
typedef struct
{
    bool utc_valid;
    int64_t utc;
    bool position_valid;
    double latitude_deg;
    double longitude_deg;
    const char *bssid; /**< Lowercase colon form, or NULL. */
    const char *ssid;  /**< Non-empty network name, or NULL. */
    bool rssi_valid;
    int64_t rssi;
} upload_record_fields_t;

/**
 * @brief Create a record with its seq, type and the common fields.
 * @return The record, or NULL when an allocation failed.
 */
static cJSON *
record_begin( uint64_t a_seq, const char *a_type, const upload_record_fields_t *a_fields )
{
    cJSON *record = cJSON_CreateObject();
    if( NULL == record )
    {
        return NULL;
    }
    bool ok = add_seq( record, a_seq ) && NULL != cJSON_AddStringToObject( record, "type", a_type );
    if( ok && a_fields->utc_valid && a_fields->utc > 0 )
    {
        ok = add_integer( record, "utc", a_fields->utc );
    }
    if( ok && a_fields->position_valid )
    {
        ok = NULL != cJSON_AddNumberToObject( record, "lat", a_fields->latitude_deg ) &&
             NULL != cJSON_AddNumberToObject( record, "lon", a_fields->longitude_deg );
    }
    if( ok && NULL != a_fields->bssid )
    {
        ok = NULL != cJSON_AddStringToObject( record, "bssid", a_fields->bssid );
    }
    if( ok && NULL != a_fields->ssid && '\0' != a_fields->ssid[ 0 ] )
    {
        ok = NULL != cJSON_AddStringToObject( record, "ssid", a_fields->ssid );
    }
    if( ok && a_fields->rssi_valid )
    {
        ok = add_integer( record, "rssi", a_fields->rssi );
    }
    if( !ok )
    {
        cJSON_Delete( record );
        return NULL;
    }
    return record;
}

/**
 * @brief Attach a_raw as the record's "raw" member and hand the record out.
 * @details Takes ownership of both objects in every case.
 */
static upload_record_result_t record_finish( cJSON *a_record, cJSON *a_raw, cJSON **a_out )
{
    if( NULL == a_record || NULL == a_raw || !cJSON_AddItemToObject( a_record, "raw", a_raw ) )
    {
        cJSON_Delete( a_raw );
        cJSON_Delete( a_record );
        return UPLOAD_RECORD_NO_MEMORY;
    }
    *a_out = a_record;
    return UPLOAD_RECORD_BUILT;
}

/* --- Hotspots history ------------------------------------------------------------------------- */

static const char *status_name( double a_status )
{
    switch( (int)a_status )
    {
        case UPLOAD_RECORD_STATUS_GREEN:
            return "green";
        case UPLOAD_RECORD_STATUS_YELLOW:
            return "yellow";
        case UPLOAD_RECORD_STATUS_RED:
            return "red";
        default:
            return NULL;
    }
}

/**
 * @brief Add the network evidence of a characterization in the shape RFScoutWeb's identity
 *        reader expects: gateway, netmask, dns [main, backup], gateway_mac, public_ip, colo.
 * @details Older lines may lack any of these; whatever is missing is simply left out.
 */
static bool add_network( cJSON *a_raw, const cJSON *a_network )
{
    if( !cJSON_IsObject( a_network ) )
    {
        return true;
    }
    int64_t address = 0;
    bool ok = true;
    if( ok && json_ipv4( a_network, "client_ip", &address ) )
    {
        ok = add_integer( a_raw, "client_ip", address );
    }
    if( ok && json_ipv4( a_network, "gateway", &address ) )
    {
        ok = add_integer( a_raw, "gateway", address );
    }
    if( ok && json_ipv4( a_network, "netmask", &address ) )
    {
        ok = add_integer( a_raw, "netmask", address );
    }

    int64_t dns_main = 0;
    int64_t dns_backup = 0;
    const bool main_valid = json_ipv4( a_network, "dns_main", &dns_main );
    const bool backup_valid = json_ipv4( a_network, "dns_backup", &dns_backup );
    if( ok && ( main_valid || backup_valid ) )
    {
        cJSON *dns = cJSON_AddArrayToObject( a_raw, "dns" );
        ok = NULL != dns;
        const int64_t servers[ 2 ] = { main_valid ? dns_main : 0, backup_valid ? dns_backup : 0 };
        for( size_t index = 0U; ok && index < 2U; ++index )
        {
            char text[ 24 ];
            (void)snprintf( text, sizeof( text ), "%" PRId64, servers[ index ] );
            cJSON *server = cJSON_CreateRaw( text );
            ok = NULL != server && cJSON_AddItemToArray( dns, server );
            if( !ok )
            {
                cJSON_Delete( server );
            }
        }
    }
    if( ok && json_ipv4( a_network, "dns_fallback", &address ) && 0 != address )
    {
        ok = add_integer( a_raw, "dns_fallback", address );
    }

    char gateway_mac[ UPLOAD_RECORD_MAC_TEXT ];
    if( ok && upload_record_format_mac( json_string( a_network, "gateway_mac" ), gateway_mac ) )
    {
        ok = NULL != cJSON_AddStringToObject( a_raw, "gateway_mac", gateway_mac );
    }
    const char *public_ip = json_string( a_network, "public_ip" );
    if( ok && NULL != public_ip && '\0' != public_ip[ 0 ] )
    {
        ok = NULL != cJSON_AddStringToObject( a_raw, "public_ip", public_ip );
    }
    const char *colo = json_string( a_network, "cloudflare_colo" );
    if( ok && NULL != colo && '\0' != colo[ 0 ] )
    {
        ok = NULL != cJSON_AddStringToObject( a_raw, "colo", colo );
    }
    return ok;
}

/** @brief Start the normalized raw object every history record carries. */
static cJSON *history_raw_begin( const cJSON *a_line )
{
    cJSON *raw = cJSON_CreateObject();
    if( NULL == raw )
    {
        return NULL;
    }
    bool ok = NULL != cJSON_AddStringToObject( raw, "source", "hotspotter" ) &&
              add_integer( raw, "format", UPLOAD_RECORD_HISTORY_FORMAT );
    double auth_mode = 0.0;
    if( ok && json_number( a_line, "auth_mode", &auth_mode ) )
    {
        ok = add_integer( raw, "auth_mode", whole_number( auth_mode ) );
    }
    if( !ok )
    {
        cJSON_Delete( raw );
        return NULL;
    }
    return raw;
}

static bool line_location( const cJSON *a_line, double *a_latitude_deg, double *a_longitude_deg )
{
    const cJSON *location = cJSON_GetObjectItemCaseSensitive( a_line, "location" );
    return cJSON_IsObject( location ) && json_number( location, "latitude_deg", a_latitude_deg ) &&
           json_number( location, "longitude_deg", a_longitude_deg ) &&
           position_valid( *a_latitude_deg, *a_longitude_deg );
}

static upload_record_result_t
build_characterization( const cJSON *a_line, const char *a_bssid, uint64_t a_seq, cJSON **a_out )
{
    upload_record_fields_t fields = { .bssid = a_bssid, .ssid = json_string( a_line, "ssid" ) };
    double validated_at = 0.0;
    fields.utc_valid = json_number( a_line, "validated_at", &validated_at ) && validated_at > 0.0;
    fields.utc = fields.utc_valid ? whole_number( validated_at ) : 0;
    double rssi = 0.0;
    fields.rssi_valid = json_number( a_line, "rssi_dbm", &rssi );
    fields.rssi = fields.rssi_valid ? (int64_t)lround( rssi ) : 0;
    fields.position_valid = line_location( a_line, &fields.latitude_deg, &fields.longitude_deg );

    cJSON *raw = history_raw_begin( a_line );
    if( NULL == raw )
    {
        return UPLOAD_RECORD_NO_MEMORY;
    }
    bool ok = true;
    double status = 0.0;
    const char *status_text =
        json_number( a_line, "status", &status ) ? status_name( status ) : NULL;
    if( NULL != status_text )
    {
        ok = NULL != cJSON_AddStringToObject( raw, "status", status_text );
    }
    if( ok && fields.rssi_valid )
    {
        ok = add_integer( raw, "rssi", fields.rssi );
    }
    if( ok && fields.utc_valid )
    {
        ok = add_integer( raw, "validated_at", fields.utc );
    }
    if( ok )
    {
        ok = add_network( raw, cJSON_GetObjectItemCaseSensitive( a_line, "network" ) );
    }
    if( !ok )
    {
        cJSON_Delete( raw );
        return UPLOAD_RECORD_NO_MEMORY;
    }
    return record_finish( record_begin( a_seq, "hotspot_characterization", &fields ), raw, a_out );
}

static upload_record_result_t
build_history_location( const cJSON *a_line, const char *a_bssid, uint64_t a_seq, cJSON **a_out )
{
    upload_record_fields_t fields = { .bssid = a_bssid, .ssid = json_string( a_line, "ssid" ) };
    fields.position_valid = line_location( a_line, &fields.latitude_deg, &fields.longitude_deg );
    if( !fields.position_valid )
    {
        return UPLOAD_RECORD_SKIPPED; /* A location backfill without a position says nothing. */
    }
    cJSON *raw = history_raw_begin( a_line );
    if( NULL == raw )
    {
        return UPLOAD_RECORD_NO_MEMORY;
    }
    return record_finish( record_begin( a_seq, "hotspot_location", &fields ), raw, a_out );
}

static upload_record_result_t build_history( const cJSON *a_line, uint64_t a_seq, cJSON **a_out )
{
    double format = 0.0;
    const char *type = json_string( a_line, "type" );
    char bssid[ UPLOAD_RECORD_MAC_TEXT ];
    if( !json_number( a_line, "format", &format ) || UPLOAD_RECORD_HISTORY_FORMAT != (int)format ||
        NULL == type || !upload_record_format_mac( json_string( a_line, "bssid" ), bssid ) )
    {
        return UPLOAD_RECORD_SKIPPED;
    }
    if( 0 == strcmp( type, "characterization" ) )
    {
        return build_characterization( a_line, bssid, a_seq, a_out );
    }
    if( 0 == strcmp( type, "location" ) )
    {
        return build_history_location( a_line, bssid, a_seq, a_out );
    }
    return UPLOAD_RECORD_SKIPPED;
}

/* --- Sightings, breadcrumbs and logs: the parsed line itself is "raw" ------------------------- */

static upload_record_result_t
build_line_record( upload_record_kind_t a_kind, cJSON *a_parsed, uint64_t a_seq, cJSON **a_out )
{
    upload_record_fields_t fields = { 0 };
    const char *type = "log";
    char bssid[ UPLOAD_RECORD_MAC_TEXT ];
    double value = 0.0;

    if( UPLOAD_RECORD_KIND_LOG == a_kind )
    {
        fields.utc_valid =
            upload_record_parse_iso8601( json_string( a_parsed, "time" ), &fields.utc );
    }
    else
    {
        fields.utc_valid = json_number( a_parsed, "utc", &value ) && value > 0.0;
        fields.utc = fields.utc_valid ? whole_number( value ) : 0;
        fields.position_valid = json_number( a_parsed, "lat", &fields.latitude_deg ) &&
                                json_number( a_parsed, "lon", &fields.longitude_deg ) &&
                                position_valid( fields.latitude_deg, fields.longitude_deg );
    }

    if( UPLOAD_RECORD_KIND_SIGHTING == a_kind )
    {
        type = "hotspot_observation";
        if( upload_record_format_mac( json_string( a_parsed, "address" ), bssid ) )
        {
            fields.bssid = bssid;
        }
        fields.ssid = json_string( a_parsed, "ssid" );
        fields.rssi_valid = json_number( a_parsed, "rssi", &value );
        fields.rssi = fields.rssi_valid ? (int64_t)lround( value ) : 0;
    }
    else if( UPLOAD_RECORD_KIND_BREADCRUMB == a_kind )
    {
        type = "breadcrumb";
        if( !fields.position_valid )
        {
            /* RFScoutWeb drops a breadcrumb without a position; do not spend the uplink on it. */
            cJSON_Delete( a_parsed );
            return UPLOAD_RECORD_SKIPPED;
        }
    }
    return record_finish( record_begin( a_seq, type, &fields ), a_parsed, a_out );
}

/* --- Public ----------------------------------------------------------------------------------- */

uint64_t upload_record_seq( uint32_t a_epoch, uint32_t a_tag, uint32_t a_segment, uint32_t a_line )
{
    return ( (uint64_t)( a_epoch & 0xFFFU ) << 51 ) | ( (uint64_t)( a_tag & 0x7U ) << 48 ) |
           ( (uint64_t)( a_segment & 0xFFFFU ) << 32 ) | (uint64_t)a_line;
}

upload_record_result_t upload_record_build( upload_record_kind_t a_kind,
                                            const char *a_line,
                                            size_t a_length,
                                            uint64_t a_seq,
                                            cJSON **a_record )
{
    if( NULL == a_record )
    {
        return UPLOAD_RECORD_SKIPPED;
    }
    *a_record = NULL;
    if( NULL == a_line )
    {
        return UPLOAD_RECORD_SKIPPED;
    }

    size_t start = 0U;
    while( start < a_length && 0 != isspace( (unsigned char)a_line[ start ] ) )
    {
        ++start;
    }
    if( start == a_length )
    {
        return UPLOAD_RECORD_SKIPPED; /* A blank line. */
    }

    const char *end = NULL;
    cJSON *parsed = cJSON_ParseWithLengthOpts( a_line, a_length, &end, false );
    if( NULL == parsed )
    {
        return UPLOAD_RECORD_UNPARSED;
    }
    /* Anything but whitespace after the value is a torn or merged line. */
    const char *const limit = a_line + a_length;
    while( NULL != end && end < limit && 0 != isspace( (unsigned char)*end ) )
    {
        ++end;
    }
    if( !cJSON_IsObject( parsed ) || NULL == end || end != limit )
    {
        cJSON_Delete( parsed );
        return UPLOAD_RECORD_SKIPPED;
    }

    if( UPLOAD_RECORD_KIND_HISTORY == a_kind )
    {
        const upload_record_result_t result = build_history( parsed, a_seq, a_record );
        cJSON_Delete( parsed );
        return result;
    }
    return build_line_record( a_kind, parsed, a_seq, a_record );
}

bool upload_record_format_mac( const char *a_text, char a_out[ UPLOAD_RECORD_MAC_TEXT ] )
{
    if( NULL == a_text || NULL == a_out )
    {
        return false;
    }
    const size_t length = strnlen( a_text, UPLOAD_RECORD_MAC_TEXT );
    if( 12U == length )
    {
        size_t out = 0U;
        for( size_t index = 0U; index < 12U; ++index )
        {
            if( 0 == isxdigit( (unsigned char)a_text[ index ] ) )
            {
                return false;
            }
            if( index > 0U && 0U == ( index % 2U ) )
            {
                a_out[ out++ ] = ':';
            }
            a_out[ out++ ] = (char)tolower( (unsigned char)a_text[ index ] );
        }
        a_out[ out ] = '\0';
        return true;
    }
    if( 17U != length )
    {
        return false;
    }
    for( size_t index = 0U; index < 17U; ++index )
    {
        const bool separator = 2U == ( index % 3U );
        if( separator ? ':' != a_text[ index ] : 0 == isxdigit( (unsigned char)a_text[ index ] ) )
        {
            return false;
        }
        a_out[ index ] = (char)tolower( (unsigned char)a_text[ index ] );
    }
    a_out[ 17 ] = '\0';
    return true;
}

bool upload_record_days_from_civil( int a_year, unsigned a_month, unsigned a_day, int32_t *a_days )
{
    static const uint8_t month_days[ 12 ] = { 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if( NULL == a_days || a_year < 1970 || a_year > 9999 || a_month < 1U || a_month > 12U ||
        a_day < 1U || a_day > month_days[ a_month - 1U ] )
    {
        return false;
    }
    const bool leap = ( 0 == a_year % 4 && 0 != a_year % 100 ) || 0 == a_year % 400;
    if( 2U == a_month && 29U == a_day && !leap )
    {
        return false;
    }
    /* Howard Hinnant's days_from_civil. */
    const int year = a_year - ( a_month <= 2U ? 1 : 0 );
    const int era = year / 400; /* year >= 1969, never negative. */
    const unsigned year_of_era = (unsigned)( year - era * 400 );
    const unsigned month_index = a_month > 2U ? a_month - 3U : a_month + 9U;
    const unsigned day_of_year = ( 153U * month_index + 2U ) / 5U + a_day - 1U;
    const unsigned day_of_era =
        year_of_era * 365U + year_of_era / 4U - year_of_era / 100U + day_of_year;
    *a_days = (int32_t)( era * 146097 + (int)day_of_era - 719468 );
    return true;
}

bool upload_record_parse_iso8601( const char *a_text, int64_t *a_utc )
{
    if( NULL == a_text || NULL == a_utc || 20U != strnlen( a_text, 21U ) )
    {
        return false;
    }
    int year = 0;
    unsigned month = 0U;
    unsigned day = 0U;
    unsigned hour = 0U;
    unsigned minute = 0U;
    unsigned second = 0U;
    char zone = '\0';
    int32_t days = 0;
    if( 7 != sscanf( a_text,
                     "%4d-%2u-%2uT%2u:%2u:%2u%c",
                     &year,
                     &month,
                     &day,
                     &hour,
                     &minute,
                     &second,
                     &zone ) ||
        'Z' != zone || hour > 23U || minute > 59U || second > 60U ||
        !upload_record_days_from_civil( year, month, day, &days ) )
    {
        return false;
    }
    *a_utc = (int64_t)days * 86400 + (int64_t)hour * 3600 + (int64_t)minute * 60 + second;
    return true;
}

bool upload_record_sightings_key( const char *a_name, uint32_t *a_key )
{
    unsigned long number = 0UL;
    char trailing = '\0';
    char canonical[ UPLOAD_RECORD_NAME_MAX ];
    if( NULL == a_name || NULL == a_key ||
        1 != sscanf( a_name, "sightings-%8lu.jsonl%c", &number, &trailing ) )
    {
        return false;
    }
    (void)snprintf( canonical, sizeof( canonical ), "sightings-%08lu.jsonl", number );
    if( 0 != strcmp( canonical, a_name ) )
    {
        return false;
    }
    *a_key = (uint32_t)number;
    return true;
}

bool upload_record_breadcrumbs_key( const char *a_name, uint32_t *a_key )
{
    int year = 0;
    unsigned month = 0U;
    unsigned day = 0U;
    char trailing = '\0';
    char canonical[ UPLOAD_RECORD_NAME_MAX ];
    int32_t days = 0;
    if( NULL == a_name || NULL == a_key ||
        3 != sscanf( a_name, "breadcrumbs-%4d-%2u-%2u.jsonl%c", &year, &month, &day, &trailing ) ||
        !upload_record_days_from_civil( year, month, day, &days ) || days < 0 )
    {
        return false;
    }
    (void)snprintf(
        canonical, sizeof( canonical ), "breadcrumbs-%04d-%02u-%02u.jsonl", year, month, day );
    if( 0 != strcmp( canonical, a_name ) )
    {
        return false;
    }
    *a_key = (uint32_t)days;
    return true;
}

bool upload_record_log_name( const char *a_name )
{
    unsigned slot = 0U;
    char trailing = '\0';
    char canonical[ UPLOAD_RECORD_NAME_MAX ];
    if( NULL == a_name || 1 != sscanf( a_name, "hotspotter-%2u.log%c", &slot, &trailing ) )
    {
        return false;
    }
    (void)snprintf( canonical, sizeof( canonical ), "hotspotter-%02u.log", slot );
    return 0 == strcmp( canonical, a_name );
}

bool upload_record_log_sequence( const char *a_first_line, uint32_t *a_sequence )
{
    const size_t prefix_length = sizeof( UPLOAD_RECORD_LOG_SEQUENCE_PREFIX ) - 1U;
    if( NULL == a_first_line || NULL == a_sequence ||
        0 != strncmp( a_first_line, UPLOAD_RECORD_LOG_SEQUENCE_PREFIX, prefix_length ) )
    {
        return false;
    }
    const char *cursor = a_first_line + prefix_length;
    uint64_t sequence = 0U;
    size_t digits = 0U;
    while( 0 != isdigit( (unsigned char)*cursor ) && digits < 11U )
    {
        sequence = sequence * 10U + (uint64_t)( *cursor - '0' );
        ++cursor;
        ++digits;
    }
    if( 0U == digits || '}' != *cursor || sequence > UINT32_MAX )
    {
        return false;
    }
    *a_sequence = (uint32_t)sequence;
    return true;
}

bool upload_record_capture_number( const char *a_name, uint32_t *a_number )
{
    unsigned long number = 0UL;
    char trailing = '\0';
    char canonical[ UPLOAD_RECORD_NAME_MAX ];
    if( NULL == a_name || NULL == a_number ||
        1 != sscanf( a_name, "drive-%8lu.pcapng%c", &number, &trailing ) )
    {
        return false;
    }
    (void)snprintf( canonical, sizeof( canonical ), "drive-%08lu.pcapng", number );
    if( 0 != strcmp( canonical, a_name ) )
    {
        return false;
    }
    *a_number = (uint32_t)number;
    return true;
}
