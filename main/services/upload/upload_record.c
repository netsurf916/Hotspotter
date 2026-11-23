/**
    upload_record.c : SD line to RFScoutWeb record translation for the upload service
    Description: Maps Hotspotter's history, sightings, breadcrumb and log lines and gateway probe
                 reports onto the schema 3 record shape RFScoutWeb stores (seq, type, utc, lat,
                 lon, bssid, ssid, rssi, raw), as RFScout's uploader does. The server decodes
                 utc, rssi and seq as integers, so those are written as integer literals rather
                 than through cJSON's double formatting.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "upload_record.h"

#include <ctype.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/** Record types of Hotspots history lines are this prefix plus the line's own "type". */
#define UPLOAD_RECORD_HISTORY_TYPE_PREFIX "hotspot_"
#define UPLOAD_RECORD_TYPE_MAX 40U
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

/* --- History, sightings, breadcrumbs and logs: the parsed line itself is "raw" ---------------- */

static upload_record_result_t
build_line_record( upload_record_kind_t a_kind, cJSON *a_parsed, uint64_t a_seq, cJSON **a_out )
{
    upload_record_fields_t fields = { 0 };
    const char *type = "log";
    char type_text[ UPLOAD_RECORD_TYPE_MAX ];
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

    if( UPLOAD_RECORD_KIND_HISTORY == a_kind )
    {
        /* characterization, location or summary; the server reads the rest from raw. */
        const char *line_type = json_string( a_parsed, "type" );
        const int length = NULL == line_type || '\0' == line_type[ 0 ]
                               ? -1
                               : snprintf( type_text,
                                           sizeof( type_text ),
                                           UPLOAD_RECORD_HISTORY_TYPE_PREFIX "%s",
                                           line_type );
        if( length < 0 || (size_t)length >= sizeof( type_text ) )
        {
            cJSON_Delete( a_parsed );
            return UPLOAD_RECORD_SKIPPED;
        }
        type = type_text;
        double min_latitude = 0.0;
        double max_latitude = 0.0;
        double min_longitude = 0.0;
        double max_longitude = 0.0;
        if( !fields.position_valid && json_number( a_parsed, "min_lat", &min_latitude ) &&
            json_number( a_parsed, "max_lat", &max_latitude ) &&
            json_number( a_parsed, "min_lon", &min_longitude ) &&
            json_number( a_parsed, "max_lon", &max_longitude ) )
        {
            /* A compacted summary keeps its location as bounds; their center is the location. */
            fields.latitude_deg = ( min_latitude + max_latitude ) / 2.0;
            fields.longitude_deg = ( min_longitude + max_longitude ) / 2.0;
            fields.position_valid = position_valid( fields.latitude_deg, fields.longitude_deg );
        }
        if( upload_record_format_mac( json_string( a_parsed, "bssid" ), bssid ) )
        {
            fields.bssid = bssid;
        }
        fields.ssid = json_string( a_parsed, "ssid" );
        fields.rssi_valid = json_number( a_parsed, "rssi", &value );
        fields.rssi = fields.rssi_valid ? (int64_t)lround( value ) : 0;
    }
    else if( UPLOAD_RECORD_KIND_SIGHTING == a_kind )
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
    else if( UPLOAD_RECORD_KIND_LORA == a_kind )
    {
        /* The server reads the frame from raw; the line's own type is checked so a stray file
           in the directory cannot pass for LoRa packets. */
        const char *line_type = json_string( a_parsed, "type" );
        if( NULL == line_type || 0 != strcmp( line_type, "lora_packet" ) )
        {
            cJSON_Delete( a_parsed );
            return UPLOAD_RECORD_SKIPPED;
        }
        type = "lora_packet";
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

bool upload_record_history_key( const char *a_name, uint32_t *a_key )
{
    unsigned long number = 0UL;
    char trailing = '\0';
    char canonical[ UPLOAD_RECORD_NAME_MAX ];
    if( NULL == a_name || NULL == a_key ||
        1 != sscanf( a_name, "hotspots-%8lu.jsonl%c", &number, &trailing ) || 0UL == number )
    {
        return false;
    }
    (void)snprintf( canonical, sizeof( canonical ), "hotspots-%08lu.jsonl", number );
    if( 0 != strcmp( canonical, a_name ) )
    {
        return false;
    }
    *a_key = (uint32_t)number;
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

bool upload_record_lora_key( const char *a_name, uint32_t *a_key )
{
    unsigned long number = 0UL;
    char trailing = '\0';
    char canonical[ UPLOAD_RECORD_NAME_MAX ];
    if( NULL == a_name || NULL == a_key ||
        1 != sscanf( a_name, "lora-%8lu.jsonl%c", &number, &trailing ) )
    {
        return false;
    }
    (void)snprintf( canonical, sizeof( canonical ), "lora-%08lu.jsonl", number );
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

/* --- Gateway probe reports -------------------------------------------------------------------- */

bool upload_record_probe_name( const char *a_name )
{
    if( NULL == a_name )
    {
        return false;
    }
    const size_t length = strnlen( a_name, UPLOAD_RECORD_PROBE_NAME_MAX + 1U );
    return length > 8U && length <= UPLOAD_RECORD_PROBE_NAME_MAX &&
           0 == strncmp( a_name, "gw-", 3U ) && 0 == strcmp( a_name + length - 5U, ".http" );
}

uint64_t upload_record_name_hash( const char *a_name )
{
    uint64_t hash = UINT64_C( 14695981039346656037 );
    if( NULL == a_name )
    {
        return hash;
    }
    for( const unsigned char *cursor = (const unsigned char *)a_name; '\0' != *cursor; ++cursor )
    {
        hash = ( hash ^ *cursor ) * UINT64_C( 1099511628211 );
    }
    return hash;
}

uint64_t upload_record_probe_seq( uint32_t a_epoch, uint64_t a_name_hash )
{
    return ( (uint64_t)( a_epoch & 0xFFFU ) << 51 ) | ( (uint64_t)UPLOAD_RECORD_TAG_PROBES << 48 ) |
           ( a_name_hash & UINT64_C( 0xFFFFFFFFFFFF ) );
}

/** @brief "YYYYMMDDTHHMMSSZ" to seconds since 1970; false for "u<uptime>" or anything else. */
static bool probe_stamp_utc( const char *a_stamp, int64_t *a_utc )
{
    int year = 0;
    unsigned month = 0U;
    unsigned day = 0U;
    unsigned hour = 0U;
    unsigned minute = 0U;
    unsigned second = 0U;
    char zone = '\0';
    int32_t days = 0;
    if( 16U != strlen( a_stamp ) ||
        7 != sscanf( a_stamp,
                     "%4d%2u%2uT%2u%2u%2u%c",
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

upload_record_result_t upload_record_build_probe( const char *a_name,
                                                  const char *a_text,
                                                  uint64_t a_seq,
                                                  cJSON **a_record )
{
    if( NULL == a_record )
    {
        return UPLOAD_RECORD_SKIPPED;
    }
    *a_record = NULL;
    if( NULL == a_name || NULL == a_text )
    {
        return UPLOAD_RECORD_SKIPPED;
    }
    upload_record_fields_t fields = { 0 };
    char stamp[ 20 ] = { 0 };
    char address[ 13 ] = { 0 };
    char bssid[ UPLOAD_RECORD_MAC_TEXT ];
    if( 2 == sscanf( a_name, "gw-%19[^-]-%12[0-9A-Fa-f]-", stamp, address ) )
    {
        fields.utc_valid = probe_stamp_utc( stamp, &fields.utc );
        if( upload_record_format_mac( address, bssid ) )
        {
            fields.bssid = bssid;
        }
    }
    cJSON *raw = cJSON_CreateObject();
    if( NULL == raw || NULL == cJSON_AddStringToObject( raw, "name", a_name ) ||
        NULL == cJSON_AddStringToObject( raw, "text", a_text ) )
    {
        cJSON_Delete( raw );
        return UPLOAD_RECORD_NO_MEMORY;
    }
    return record_finish( record_begin( a_seq, "hotspot_gateway_probe", &fields ), raw, a_record );
}
