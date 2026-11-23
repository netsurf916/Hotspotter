/**
    sd_volume.c : Hotspotter encrypted SD volume header and mount decision
    Description: Pure header encoding, verification and the mount/format rule; no I/O or crypto.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "sd_volume.h"

#include <string.h>

/* Header layout (little-endian):
     0  magic          8
     8  version        2
    10  reserved       6   zero
    16  card ID       16
    32  wrapped key   72
   104  reserved     392   zero
   496  AES-CMAC      16   over bytes 0..495 */
#define HEADER_VERSION_OFFSET 8U
#define HEADER_CARD_ID_OFFSET 16U
#define HEADER_WRAPPED_KEY_OFFSET 32U

/* Smallest card worth formatting: the two headers plus a FAT volume of a few MiB. */
#define SD_VOLUME_MIN_CARD_SECTORS 16384U

static const uint8_t header_magic[ SD_VOLUME_MAGIC_BYTES ] = {
    'H', 'S', 'P', 'T', 'V', 'O', 'L', 0x1AU };

static bool mac_equal( const uint8_t *a_left, const uint8_t *a_right )
{
    /* Constant time, so a forged header learns nothing from timing. */
    uint8_t difference = 0U;
    for( size_t i = 0U; i < SD_VOLUME_MAC_BYTES; ++i )
        difference |= (uint8_t)( a_left[ i ] ^ a_right[ i ] );
    return 0U == difference;
}

bool sd_volume_header_seal( const sd_volume_header_t *a_header,
                            uint8_t a_sector[ SD_VOLUME_SECTOR_BYTES ],
                            sd_volume_mac_fn a_mac,
                            void *a_context )
{
    if( NULL == a_header || NULL == a_sector || NULL == a_mac )
    {
        return false;
    }
    memset( a_sector, 0, SD_VOLUME_SECTOR_BYTES );
    memcpy( a_sector, header_magic, sizeof( header_magic ) );
    a_sector[ HEADER_VERSION_OFFSET ] = (uint8_t)( SD_VOLUME_FORMAT_VERSION & 0xFFU );
    a_sector[ HEADER_VERSION_OFFSET + 1U ] = (uint8_t)( SD_VOLUME_FORMAT_VERSION >> 8 );
    memcpy( a_sector + HEADER_CARD_ID_OFFSET, a_header->card_id, SD_VOLUME_CARD_ID_BYTES );
    memcpy(
        a_sector + HEADER_WRAPPED_KEY_OFFSET, a_header->wrapped_key, SD_VOLUME_WRAPPED_KEY_BYTES );
    return a_mac( a_context, a_sector, SD_VOLUME_MAC_OFFSET, a_sector + SD_VOLUME_MAC_OFFSET );
}

sd_volume_copy_t sd_volume_classify( const uint8_t *a_sector,
                                     sd_volume_mac_fn a_mac,
                                     void *a_context,
                                     sd_volume_header_t *a_header )
{
    if( NULL == a_sector || NULL == a_mac )
    {
        return SD_VOLUME_COPY_UNKNOWN;
    }
    if( 0 != memcmp( a_sector, header_magic, sizeof( header_magic ) ) )
    {
        return SD_VOLUME_COPY_FOREIGN;
    }
    const uint16_t version = (uint16_t)( a_sector[ HEADER_VERSION_OFFSET ] |
                                         ( a_sector[ HEADER_VERSION_OFFSET + 1U ] << 8 ) );
    if( version > SD_VOLUME_FORMAT_VERSION )
    {
        return SD_VOLUME_COPY_NEWER;
    }

    uint8_t expected[ SD_VOLUME_MAC_BYTES ];
    if( !a_mac( a_context, a_sector, SD_VOLUME_MAC_OFFSET, expected ) )
    {
        return SD_VOLUME_COPY_UNKNOWN;
    }
    /* An older or damaged version field fails the MAC, as does another device's key. */
    if( SD_VOLUME_FORMAT_VERSION != version ||
        !mac_equal( expected, a_sector + SD_VOLUME_MAC_OFFSET ) )
    {
        return SD_VOLUME_COPY_UNVERIFIED;
    }
    if( NULL != a_header )
    {
        memcpy( a_header->card_id, a_sector + HEADER_CARD_ID_OFFSET, SD_VOLUME_CARD_ID_BYTES );
        memcpy( a_header->wrapped_key,
                a_sector + HEADER_WRAPPED_KEY_OFFSET,
                SD_VOLUME_WRAPPED_KEY_BYTES );
    }
    return SD_VOLUME_COPY_VERIFIED;
}

sd_volume_action_t
sd_volume_decide( sd_volume_copy_t a_primary, sd_volume_copy_t a_backup, bool *a_use_backup )
{
    if( NULL != a_use_backup )
    {
        *a_use_backup = false;
    }
    if( SD_VOLUME_COPY_VERIFIED == a_primary )
    {
        return SD_VOLUME_ACTION_MOUNT;
    }
    if( SD_VOLUME_COPY_VERIFIED == a_backup )
    {
        if( NULL != a_use_backup )
        {
            *a_use_backup = true;
        }
        return SD_VOLUME_ACTION_MOUNT;
    }
    /* Only a successful read is evidence: a timeout or I/O error must never lead to a format. */
    if( SD_VOLUME_COPY_UNKNOWN == a_primary || SD_VOLUME_COPY_UNKNOWN == a_backup )
    {
        return SD_VOLUME_ACTION_RETRY;
    }
    if( SD_VOLUME_COPY_NEWER == a_primary || SD_VOLUME_COPY_NEWER == a_backup )
    {
        return SD_VOLUME_ACTION_REFUSE_NEWER;
    }
    return SD_VOLUME_ACTION_FORMAT;
}

uint32_t sd_volume_backup_sector( uint32_t a_card_sectors )
{
    return ( a_card_sectors < SD_VOLUME_MIN_CARD_SECTORS ) ? 0U : a_card_sectors - 1U;
}

uint32_t sd_volume_data_sectors( uint32_t a_card_sectors )
{
    return ( a_card_sectors < SD_VOLUME_MIN_CARD_SECTORS )
               ? 0U
               : a_card_sectors - SD_VOLUME_RESERVED_SECTORS;
}
