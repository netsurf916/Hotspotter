/**
    upload_record.h : SD line to RFScoutWeb record translation for the upload service
    Description: Pure functions that turn one JSONL line or gateway probe report from the SD
                 card into a schema 3 RFScoutWeb record, build record sequence numbers, and
                 recognize the names of the files each upload source reads. Nothing here touches files, the network
                 or shared state, so every rule can be exercised off-target.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "cJSON.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** Record schema the RFScoutWeb /v1/records endpoint requires. */
#define UPLOAD_RECORD_SCHEMA 3
/** "aa:bb:cc:dd:ee:ff" plus the terminator. */
#define UPLOAD_RECORD_MAC_TEXT 18U
/** Longest gateway probe report name, "gw-<stamp>-<BSSID>-<uptime>.http". */
#define UPLOAD_RECORD_PROBE_NAME_MAX 63U
/** Largest seq epoch; epochs run 1..UPLOAD_RECORD_EPOCH_MAX, 0 is never produced. */
#define UPLOAD_RECORD_EPOCH_MAX 4095U

/** Source tags stored in bits 48..50 of every seq; each must stay below 8. */
typedef enum
{
    UPLOAD_RECORD_TAG_HISTORY = 1,
    UPLOAD_RECORD_TAG_SIGHTINGS = 2,
    UPLOAD_RECORD_TAG_TRACK = 3,
    UPLOAD_RECORD_TAG_LOGS = 4,
    UPLOAD_RECORD_TAG_PROBES = 5,
    UPLOAD_RECORD_TAG_LORA = 6,
} upload_record_tag_t;

/** How a line is translated. */
typedef enum
{
    UPLOAD_RECORD_KIND_HISTORY = 0, /**< Hotspots history segment line: "hotspot_" + its type. */
    UPLOAD_RECORD_KIND_SIGHTING,    /**< Sightings segment line. */
    UPLOAD_RECORD_KIND_BREADCRUMB,  /**< Daily breadcrumb file line. */
    UPLOAD_RECORD_KIND_LOG,         /**< Device log line. */
    UPLOAD_RECORD_KIND_LORA,        /**< LoRa journal line: "lora_packet". */
} upload_record_kind_t;

typedef enum
{
    UPLOAD_RECORD_BUILT = 0, /**< *a_record holds a new object owned by the caller. */
    UPLOAD_RECORD_SKIPPED,   /**< Well-formed JSON that maps to no record; skip the line. */
    UPLOAD_RECORD_UNPARSED,  /**< The parser failed: a malformed line or an allocation
                                   failure, which cJSON cannot tell apart. The caller decides
                                   from the heap state whether skipping is safe. */
    UPLOAD_RECORD_NO_MEMORY, /**< Building the record failed; the line must not be skipped. */
} upload_record_result_t;

/**
 * @brief Compose a record seq: epoch << 51 | tag << 48 | (segment & 0xFFFF) << 32 | line.
 * @param a_epoch Card epoch, 1..UPLOAD_RECORD_EPOCH_MAX (masked to 12 bits).
 * @param a_tag Source tag, 0..7 (masked to 3 bits).
 */
uint64_t upload_record_seq( uint32_t a_epoch, uint32_t a_tag, uint32_t a_segment, uint32_t a_line );

/**
 * @brief Translate one line into a record object.
 * @param a_kind Translation rules to apply.
 * @param a_line Line text without its newline; need not be NUL-terminated.
 * @param a_length Bytes in a_line.
 * @param a_seq Sequence number written into the record as an integer literal.
 * @param a_record Receives the record on UPLOAD_RECORD_BUILT, NULL otherwise.
 */
upload_record_result_t upload_record_build( upload_record_kind_t a_kind,
                                            const char *a_line,
                                            size_t a_length,
                                            uint64_t a_seq,
                                            cJSON **a_record );

/**
 * @brief Format a MAC given as 12 hex digits or colon-separated as lowercase "aa:bb:..".
 * @return false unless a_text is one of those two forms.
 */
bool upload_record_format_mac( const char *a_text, char a_out[ UPLOAD_RECORD_MAC_TEXT ] );

/** @brief Days since 1970-01-01 of a proleptic Gregorian date; false when out of range. */
bool upload_record_days_from_civil( int a_year, unsigned a_month, unsigned a_day, int32_t *a_days );

/** @brief Parse "YYYY-MM-DDTHH:MM:SSZ" to seconds since 1970; false when malformed. */
bool upload_record_parse_iso8601( const char *a_text, int64_t *a_utc );

/** @brief "hotspots-NNNNNNNN.jsonl" (8 decimal digits, not 0) to its history segment number. */
bool upload_record_history_key( const char *a_name, uint32_t *a_key );

/** @brief "sightings-NNNNNNNN.jsonl" (8 decimal digits) to its segment number. */
bool upload_record_sightings_key( const char *a_name, uint32_t *a_key );

/** @brief "lora-NNNNNNNN.jsonl" (8 decimal digits) to its LoRa journal segment number. */
bool upload_record_lora_key( const char *a_name, uint32_t *a_key );

/** @brief "breadcrumbs-YYYY-MM-DD.jsonl" to days since 1970-01-01. */
bool upload_record_breadcrumbs_key( const char *a_name, uint32_t *a_key );

/** @brief True for a log ring slot name "hotspotter-NN.log". */
bool upload_record_log_name( const char *a_name );

/** @brief Sequence number from a log file's first line {"type":"sequence","sequence":N}. */
bool upload_record_log_sequence( const char *a_first_line, uint32_t *a_sequence );

/** @brief "drive-NNNNNNNN.pcapng" (canonical, 8 digits) to its segment number. */
bool upload_record_capture_number( const char *a_name, uint32_t *a_number );

/** @brief True for a gateway probe report name "gw-....http" of at most
 *         UPLOAD_RECORD_PROBE_NAME_MAX characters. */
bool upload_record_probe_name( const char *a_name );

/** @brief 64-bit FNV-1a of a report name; probe receipts and seqs are keyed by it. */
uint64_t upload_record_name_hash( const char *a_name );

/**
 * @brief Seq of a gateway probe report: epoch << 51 | UPLOAD_RECORD_TAG_PROBES << 48 | the low
 *        48 bits of its name hash.
 */
uint64_t upload_record_probe_seq( uint32_t a_epoch, uint64_t a_name_hash );

/**
 * @brief Build the "hotspot_gateway_probe" record of one report, sent whole.
 * @details "gw-<YYYYMMDDTHHMMSSZ|u<uptime s>>-<BSSID 12 hex>-<uptime us>.http": utc comes from
 *          the stamp unless the time was untrusted ("u..."), bssid from the name; raw is
 *          {"name": a_name, "text": a_text}.
 * @return UPLOAD_RECORD_BUILT, or UPLOAD_RECORD_NO_MEMORY.
 */
upload_record_result_t upload_record_build_probe( const char *a_name,
                                                  const char *a_text,
                                                  uint64_t a_seq,
                                                  cJSON **a_record );
