/**
    gateway_probe_rules.h : Gateway camera hint classification rules
    Description: Pure, bounded target eligibility and camera-evidence rules ported from RFScout's
                 service_fingerprint and camera_probe_rules. Performs no I/O and never assumes
                 NUL termination. Only an explicit camera/ONVIF Server or WWW-Authenticate banner,
                 matched as a whole word, counts; generic HTTP, HTTP 401 or media types do not.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "gateway_probe.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/** Header names or values longer than this are ignored by the classifier (not the capture). */
#define GATEWAY_PROBE_RULES_FIELD_MAX_LENGTH 256U

static inline unsigned char gateway_probe_rules_lower( unsigned char a_value )
{
    if( ( a_value >= 'A' ) && ( a_value <= 'Z' ) )
    {
        return (unsigned char)( a_value + ( 'a' - 'A' ) );
    }
    return a_value;
}

/** @brief ASCII case-insensitive match of an entire bounded field against a trusted literal. */
static inline bool
gateway_probe_rules_equals( const char *a_text, size_t a_length, const char *a_literal )
{
    const size_t expected = strlen( a_literal );
    if( a_length != expected )
    {
        return false;
    }
    for( size_t index = 0U; index < expected; ++index )
    {
        if( gateway_probe_rules_lower( (unsigned char)a_text[ index ] ) !=
            gateway_probe_rules_lower( (unsigned char)a_literal[ index ] ) )
        {
            return false;
        }
    }
    return true;
}

/** @brief Bounded ASCII case-insensitive phrase search. */
static inline bool
gateway_probe_rules_contains( const char *a_text, size_t a_length, const char *a_literal )
{
    const size_t expected = strlen( a_literal );
    if( ( 0U == expected ) || ( expected > a_length ) )
    {
        return false;
    }
    for( size_t index = 0U; index <= a_length - expected; ++index )
    {
        if( gateway_probe_rules_equals( &a_text[ index ], expected, a_literal ) )
        {
            return true;
        }
    }
    return false;
}

static inline bool gateway_probe_rules_token_before( char a_char )
{
    return ( ' ' == a_char ) || ( '\t' == a_char ) || ( '"' == a_char ) || ( '\'' == a_char ) ||
           ( '(' == a_char ) || ( '[' == a_char ) || ( '=' == a_char ) || ( ',' == a_char ) ||
           ( ';' == a_char ) || ( ':' == a_char );
}

static inline bool gateway_probe_rules_token_after( char a_char )
{
    return gateway_probe_rules_token_before( a_char ) || ( ')' == a_char ) || ( ']' == a_char ) ||
           ( '/' == a_char ) || ( '-' == a_char );
}

/**
 * @brief Accept ONVIF only as a separate word: "ONVIF/1.0" qualifies, "nonvif-proxy",
 *        "not-onvif" and "onvifproxy" do not.
 */
static inline bool gateway_probe_rules_onvif_token( const char *a_text, size_t a_length )
{
    static const char TOKEN[] = "onvif";
    const size_t token_length = sizeof( TOKEN ) - 1U;
    if( a_length < token_length )
    {
        return false;
    }
    for( size_t index = 0U; index <= a_length - token_length; ++index )
    {
        if( ( ( 0U == index ) || gateway_probe_rules_token_before( a_text[ index - 1U ] ) ) &&
            ( ( index + token_length == a_length ) ||
              gateway_probe_rules_token_after( a_text[ index + token_length ] ) ) &&
            gateway_probe_rules_equals( &a_text[ index ], token_length, TOKEN ) )
        {
            return true;
        }
    }
    return false;
}

/** @brief True when a banner value names a camera product class or ONVIF. */
static inline bool gateway_probe_rules_camera_banner( const char *a_value, size_t a_length )
{
    return gateway_probe_rules_contains( a_value, a_length, "ip camera" ) ||
           gateway_probe_rules_contains( a_value, a_length, "network camera" ) ||
           gateway_probe_rules_onvif_token( a_value, a_length );
}

/**
 * @brief Camera evidence flags (GATEWAY_PROBE_EVIDENCE_*) contributed by one response header.
 * @details Overlong fields and NULL pointers contribute nothing. Header names compare
 *          ASCII case-insensitively.
 */
static inline uint32_t gateway_probe_rules_header_evidence( const char *a_name,
                                                            size_t a_name_length,
                                                            const char *a_value,
                                                            size_t a_value_length )
{
    if( ( NULL == a_name ) || ( NULL == a_value ) || ( 0U == a_name_length ) ||
        ( a_name_length > GATEWAY_PROBE_RULES_FIELD_MAX_LENGTH ) ||
        ( a_value_length > GATEWAY_PROBE_RULES_FIELD_MAX_LENGTH ) )
    {
        return 0U;
    }
    if( !gateway_probe_rules_camera_banner( a_value, a_value_length ) )
    {
        return 0U;
    }
    if( gateway_probe_rules_equals( a_name, a_name_length, "Server" ) )
    {
        return GATEWAY_PROBE_EVIDENCE_SERVER;
    }
    if( gateway_probe_rules_equals( a_name, a_name_length, "WWW-Authenticate" ) )
    {
        return GATEWAY_PROBE_EVIDENCE_REALM;
    }
    return 0U;
}

/** @brief A received HTTP status (100..599) is a precondition, never evidence by itself. */
static inline bool gateway_probe_rules_status_valid( int a_status )
{
    return ( a_status >= 100 ) && ( a_status <= 599 );
}

/**
 * @brief Only probe a unicast DHCP gateway on the connected local subnet.
 * @details All addresses are IPv4 in lwIP network byte order (first octet in the low byte on
 *          the little-endian ESP32-S3).
 */
static inline bool
gateway_probe_rules_gateway_eligible( uint32_t a_address, uint32_t a_netmask, uint32_t a_gateway )
{
    const uint32_t first_octet = a_gateway & 0xFFU;
    return ( 0U != a_address ) && ( 0U != a_netmask ) && ( 0U != a_gateway ) &&
           ( UINT32_MAX != a_gateway ) && ( a_gateway != a_address ) && ( 127U != first_octet ) &&
           ( first_octet < 224U ) && ( ( a_gateway & a_netmask ) == ( a_address & a_netmask ) ) &&
           ( ( a_gateway | a_netmask ) != UINT32_MAX );
}
