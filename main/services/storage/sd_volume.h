/**
    sd_volume.h : Hotspotter encrypted SD volume header and mount decision
    Description: Card header layout and the rule that decides between mount, failure and format.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#ifndef _HOTSPOTTER_SD_VOLUME_H_
#define _HOTSPOTTER_SD_VOLUME_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** SD sector size; the only size the encrypted volume supports. */
#define SD_VOLUME_SECTOR_BYTES 512U
/** Header layout version written by this firmware. */
#define SD_VOLUME_FORMAT_VERSION 1U
#define SD_VOLUME_MAGIC_BYTES 8U
#define SD_VOLUME_CARD_ID_BYTES 16U
/** AES-256-CBC-ESSIV data key: the sector key followed by the IV key. */
#define SD_VOLUME_DATA_KEY_BYTES 64U
/** The data key wrapped with AES Key Wrap (RFC 3394) adds one 8-byte semiblock. */
#define SD_VOLUME_WRAPPED_KEY_BYTES ( SD_VOLUME_DATA_KEY_BYTES + 8U )
#define SD_VOLUME_MAC_BYTES 16U
/** The AES-CMAC covers every header byte before it. */
#define SD_VOLUME_MAC_OFFSET ( SD_VOLUME_SECTOR_BYTES - SD_VOLUME_MAC_BYTES )
/** Sectors reserved outside the FAT volume: the primary header first, the backup last. */
#define SD_VOLUME_RESERVED_SECTORS 2U
/** First card sector of the FAT volume, immediately after the primary header. */
#define SD_VOLUME_FIRST_DATA_SECTOR 1U

/** Header fields chosen at format time; written once and never rewritten. */
typedef struct
{
    uint8_t card_id[ SD_VOLUME_CARD_ID_BYTES ];
    uint8_t wrapped_key[ SD_VOLUME_WRAPPED_KEY_BYTES ];
} sd_volume_header_t;

/** What one header copy proves about the card. */
typedef enum
{
    /** The sector could not be read, or its MAC could not be computed: no evidence either way. */
    SD_VOLUME_COPY_UNKNOWN = 0,
    /** Read successfully and carries no Hotspotter header magic. */
    SD_VOLUME_COPY_FOREIGN,
    /** Hotspotter magic with a layout version this firmware does not know. */
    SD_VOLUME_COPY_NEWER,
    /** Hotspotter magic and this version, but the MAC does not verify with this device's key. */
    SD_VOLUME_COPY_UNVERIFIED,
    /** The MAC verifies: this device formatted the card. */
    SD_VOLUME_COPY_VERIFIED,
} sd_volume_copy_t;

/** What to do with the card after reading both header copies. */
typedef enum
{
    /** Unwrap the data key from the verified copy and mount. */
    SD_VOLUME_ACTION_MOUNT = 0,
    /** At least one copy gave no evidence; fail the mount and retry later. Never format. */
    SD_VOLUME_ACTION_RETRY,
    /** Written by newer firmware; fail the mount and leave the card alone. */
    SD_VOLUME_ACTION_REFUSE_NEWER,
    /** Both copies were read and neither verifies: erase and format with a new data key. */
    SD_VOLUME_ACTION_FORMAT,
} sd_volume_action_t;

/**
 * @brief Compute the 16-byte AES-CMAC of @p a_data with the device's header MAC key.
 * @return false when the MAC could not be computed; the copy then gives no evidence.
 */
typedef bool ( *sd_volume_mac_fn )( void *a_context,
                                    const uint8_t *a_data,
                                    size_t a_length,
                                    uint8_t a_mac[ SD_VOLUME_MAC_BYTES ] );

/**
 * @brief Encode @p a_header into one sector and seal it with its MAC.
 * @return false when the MAC could not be computed; @p a_sector is then unspecified.
 */
bool sd_volume_header_seal( const sd_volume_header_t *a_header,
                            uint8_t a_sector[ SD_VOLUME_SECTOR_BYTES ],
                            sd_volume_mac_fn a_mac,
                            void *a_context );

/**
 * @brief Classify one header copy.
 * @param a_sector The sector as read, or NULL when the read failed.
 * @param a_header Receives the header fields when the copy verifies; may be NULL.
 */
sd_volume_copy_t sd_volume_classify( const uint8_t *a_sector,
                                     sd_volume_mac_fn a_mac,
                                     void *a_context,
                                     sd_volume_header_t *a_header );

/**
 * @brief Decide what to do from both copies. Rows are checked in order: any verified copy
 *        mounts; any copy without evidence retries; any newer copy refuses; otherwise format.
 * @param a_use_backup Set when the backup copy is the verified one; may be NULL.
 */
sd_volume_action_t
sd_volume_decide( sd_volume_copy_t a_primary, sd_volume_copy_t a_backup, bool *a_use_backup );

/** @brief Card sector that holds the backup header, or 0 when the card is too small. */
uint32_t sd_volume_backup_sector( uint32_t a_card_sectors );

/** @brief Number of sectors in the FAT volume, or 0 when the card is too small. */
uint32_t sd_volume_data_sectors( uint32_t a_card_sectors );

#endif // _HOTSPOTTER_SD_VOLUME_H_
