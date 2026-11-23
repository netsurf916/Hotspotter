/**
    sd_crypt.c : Hotspotter encrypted SD volume
    Description: FatFs disk driver that encrypts every SD sector with AES-256-CBC-ESSIV, plus the card
                 header that holds the wrapped data key and decides between mount and format.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "sd_crypt.h"

#include "persistent_store.h"
#include "sd_volume.h"
#include "storage_internal.h"

#include "aes/esp_aes.h"
#include "diskio_impl.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "ff.h"
#include "mbedtls/nist_kw.h"
#include "psa/crypto.h"

#include <inttypes.h>
#include <string.h>

/* Sectors moved per SD transaction through the single internal DMA buffer. */
#define SD_CRYPT_BUFFER_SECTORS 8U
#define SD_CRYPT_BUFFER_BYTES ( SD_CRYPT_BUFFER_SECTORS * SD_VOLUME_SECTOR_BYTES )
#define SD_CRYPT_KEY_BYTES 32U
#define SD_CRYPT_ALLOCATION_UNIT_BYTES ( 16U * 1024U )
#define SD_CRYPT_MKFS_WORK_BYTES 4096U

/* The device keys live in the system persistent store (internal flash). */
#define SD_CRYPT_KEY_RECORD "sd.keys"
#define SD_CRYPT_KEY_RECORD_VERSION 1U

typedef struct
{
    uint8_t version;
    uint8_t reserved[ 3 ];
    /** Wraps the card's data key (AES Key Wrap). */
    uint8_t kek[ SD_CRYPT_KEY_BYTES ];
    /** Authenticates the card header (AES-CMAC). */
    uint8_t mac_key[ SD_CRYPT_KEY_BYTES ];
} sd_crypt_key_record_t;

static const char *TAG = "sd_crypt";

static sdmmc_card_t *volume_card;
static uint8_t *dma_buffer;
static esp_aes_context sector_cipher;
static esp_aes_context iv_cipher;
static bool cipher_ready;
/* Static, so they are in internal RAM where the AES DMA can reach them without a copy. */
static uint8_t sector_number[ 16 ];
static uint8_t sector_iv[ 16 ];
static uint32_t volume_sectors;
static BYTE volume_drive = FF_DRV_NOT_USED;
static FATFS *volume_fs;

static void wipe( void *a_data, size_t a_length )
{
    volatile uint8_t *bytes = (volatile uint8_t *)a_data;
    while( a_length-- > 0U )
        *bytes++ = 0U;
}

/* Load this device's keys, creating them on first use. Any failure to read or persist them is
   an error: a card must never be formatted with keys that will not survive a reboot. */
static esp_err_t load_device_keys( sd_crypt_key_record_t *a_keys )
{
    if( !persistent_store_is_available() )
        return ESP_ERR_INVALID_STATE;
    size_t length = 0U;
    esp_err_t result = system_store_read( SD_CRYPT_KEY_RECORD, a_keys, sizeof( *a_keys ), &length );
    if( ESP_OK == result && sizeof( *a_keys ) == length &&
        SD_CRYPT_KEY_RECORD_VERSION == a_keys->version )
        return ESP_OK;
    if( ESP_OK == result || ESP_ERR_NOT_FOUND != result )
    {
        /* A record that exists but is not ours, or an I/O failure: never invent new keys. */
        wipe( a_keys, sizeof( *a_keys ) );
        return ESP_OK == result ? ESP_ERR_INVALID_VERSION : result;
    }

    memset( a_keys, 0, sizeof( *a_keys ) );
    a_keys->version = SD_CRYPT_KEY_RECORD_VERSION;
    if( PSA_SUCCESS != psa_generate_random( a_keys->kek, sizeof( a_keys->kek ) ) ||
        PSA_SUCCESS != psa_generate_random( a_keys->mac_key, sizeof( a_keys->mac_key ) ) )
    {
        wipe( a_keys, sizeof( *a_keys ) );
        return ESP_FAIL;
    }
    result = system_store_write( SD_CRYPT_KEY_RECORD, a_keys, sizeof( *a_keys ) );
    if( ESP_OK != result )
    {
        wipe( a_keys, sizeof( *a_keys ) );
        return result;
    }
    ESP_LOGW( TAG, "created new SD card keys; cards written with earlier keys will be formatted" );
    return ESP_OK;
}

static psa_status_t import_aes_key( const uint8_t a_key[ SD_CRYPT_KEY_BYTES ],
                                    psa_algorithm_t a_algorithm,
                                    psa_key_usage_t a_usage,
                                    psa_key_id_t *a_id )
{
    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type( &attributes, PSA_KEY_TYPE_AES );
    psa_set_key_bits( &attributes, SD_CRYPT_KEY_BYTES * 8U );
    psa_set_key_algorithm( &attributes, a_algorithm );
    psa_set_key_usage_flags( &attributes, a_usage );
    const psa_status_t status = psa_import_key( &attributes, a_key, SD_CRYPT_KEY_BYTES, a_id );
    psa_reset_key_attributes( &attributes );
    return status;
}

static bool header_mac( void *a_context,
                        const uint8_t *a_data,
                        size_t a_length,
                        uint8_t a_mac[ SD_VOLUME_MAC_BYTES ] )
{
    const sd_crypt_key_record_t *keys = (const sd_crypt_key_record_t *)a_context;
    psa_key_id_t key = PSA_KEY_ID_NULL;
    if( PSA_SUCCESS !=
        import_aes_key( keys->mac_key, PSA_ALG_CMAC, PSA_KEY_USAGE_SIGN_MESSAGE, &key ) )
    {
        return false;
    }
    size_t length = 0U;
    const psa_status_t status =
        psa_mac_compute( key, PSA_ALG_CMAC, a_data, a_length, a_mac, SD_VOLUME_MAC_BYTES, &length );
    (void)psa_destroy_key( key );
    return PSA_SUCCESS == status && SD_VOLUME_MAC_BYTES == length;
}

static esp_err_t key_wrap( const sd_crypt_key_record_t *a_keys,
                           bool a_wrap,
                           const uint8_t *a_input,
                           size_t a_input_length,
                           uint8_t *a_output,
                           size_t a_output_size )
{
    psa_key_id_t key = PSA_KEY_ID_NULL;
    if( PSA_SUCCESS != import_aes_key( a_keys->kek,
                                       PSA_ALG_ECB_NO_PADDING,
                                       a_wrap ? PSA_KEY_USAGE_ENCRYPT : PSA_KEY_USAGE_DECRYPT,
                                       &key ) )
    {
        return ESP_FAIL;
    }
    size_t length = 0U;
    const psa_status_t status = a_wrap ? mbedtls_nist_kw_wrap( key,
                                                               MBEDTLS_KW_MODE_KW,
                                                               a_input,
                                                               a_input_length,
                                                               a_output,
                                                               a_output_size,
                                                               &length )
                                       : mbedtls_nist_kw_unwrap( key,
                                                                 MBEDTLS_KW_MODE_KW,
                                                                 a_input,
                                                                 a_input_length,
                                                                 a_output,
                                                                 a_output_size,
                                                                 &length );
    (void)psa_destroy_key( key );
    const size_t expected = a_wrap ? a_input_length + 8U : a_input_length - 8U;
    return ( PSA_SUCCESS == status && expected == length ) ? ESP_OK : ESP_FAIL;
}

static esp_err_t set_data_key( const uint8_t a_key[ SD_VOLUME_DATA_KEY_BYTES ] )
{
    esp_aes_init( &sector_cipher );
    esp_aes_init( &iv_cipher );
    cipher_ready = true;
    if( 0 != esp_aes_setkey( &sector_cipher, a_key, SD_CRYPT_KEY_BYTES * 8U ) ||
        0 != esp_aes_setkey( &iv_cipher, a_key + SD_CRYPT_KEY_BYTES, SD_CRYPT_KEY_BYTES * 8U ) )
    {
        return ESP_FAIL;
    }
    return ESP_OK;
}

static void clear_data_key( void )
{
    if( cipher_ready )
    {
        esp_aes_free( &sector_cipher );
        esp_aes_free( &iv_cipher );
        cipher_ready = false;
    }
    wipe( sector_iv, sizeof( sector_iv ) );
}

/* ESSIV: the sector's IV is the card sector number, as a 128-bit little-endian block, encrypted
   with the IV key. Each sector therefore has a secret, distinct IV. */
static bool sector_iv_for( uint32_t a_card_sector )
{
    memset( sector_number, 0, sizeof( sector_number ) );
    sector_number[ 0 ] = (uint8_t)( a_card_sector );
    sector_number[ 1 ] = (uint8_t)( a_card_sector >> 8 );
    sector_number[ 2 ] = (uint8_t)( a_card_sector >> 16 );
    sector_number[ 3 ] = (uint8_t)( a_card_sector >> 24 );
    return 0 == esp_aes_crypt_ecb( &iv_cipher, ESP_AES_ENCRYPT, sector_number, sector_iv );
}

/* Encrypt or decrypt @p a_count sectors of the DMA buffer in place with AES-256-CBC. Working only
   in internal RAM keeps the AES driver from allocating its own bounce buffer on every call. */
static bool crypt_buffer( bool a_encrypt, uint32_t a_first_card_sector, UINT a_count )
{
    const int mode = a_encrypt ? ESP_AES_ENCRYPT : ESP_AES_DECRYPT;
    for( UINT i = 0U; i < a_count; ++i )
    {
        uint8_t *sector = dma_buffer + (size_t)i * SD_VOLUME_SECTOR_BYTES;
        if( !sector_iv_for( a_first_card_sector + i ) ||
            0 != esp_aes_crypt_cbc(
                     &sector_cipher, mode, SD_VOLUME_SECTOR_BYTES, sector_iv, sector, sector ) )
        {
            return false;
        }
    }
    return true;
}

static DSTATUS sd_crypt_disk_status( BYTE a_drive )
{
    (void)a_drive;
    return ( NULL == volume_card || !cipher_ready ) ? STA_NOINIT : 0;
}

static DSTATUS sd_crypt_disk_initialize( BYTE a_drive )
{
    if( NULL == volume_card || !cipher_ready )
    {
        return STA_NOINIT;
    }
    (void)a_drive;
    if( !storage_io_acquire( STORAGE_WAIT_FOREVER ) )
        return STA_NOINIT;
    const esp_err_t result = sdmmc_get_status( volume_card );
    storage_io_release();
    return ESP_OK == result ? 0 : STA_NOINIT;
}

static bool volume_range_valid( uint32_t a_sector, UINT a_count )
{
    return a_count > 0U && a_sector < volume_sectors && a_count <= volume_sectors - a_sector;
}

static DRESULT sd_crypt_disk_read( BYTE a_drive, BYTE *a_buffer, uint32_t a_sector, UINT a_count )
{
    (void)a_drive;
    if( NULL == volume_card || !cipher_ready )
    {
        return RES_NOTRDY;
    }
    if( !volume_range_valid( a_sector, a_count ) )
    {
        return RES_PARERR;
    }
    while( a_count > 0U )
    {
        const UINT chunk =
            ( a_count > SD_CRYPT_BUFFER_SECTORS ) ? SD_CRYPT_BUFFER_SECTORS : a_count;
        const uint32_t card_sector = a_sector + SD_VOLUME_FIRST_DATA_SECTOR;
        /* The card shares the SPI bus with the display: hold the bus for each transfer. */
        if( !storage_io_acquire( STORAGE_WAIT_FOREVER ) )
            return RES_ERROR;
        const esp_err_t result = sdmmc_read_sectors( volume_card, dma_buffer, card_sector, chunk );
        storage_io_release();
        if( ESP_OK != result )
        {
            ESP_LOGE( TAG,
                      "read of sector %" PRIu32 " failed: %s",
                      card_sector,
                      esp_err_to_name( result ) );
            return RES_ERROR;
        }
        if( !crypt_buffer( false, card_sector, chunk ) )
        {
            return RES_ERROR;
        }
        memcpy( a_buffer, dma_buffer, (size_t)chunk * SD_VOLUME_SECTOR_BYTES );
        a_buffer += (size_t)chunk * SD_VOLUME_SECTOR_BYTES;
        a_sector += chunk;
        a_count -= chunk;
    }
    return RES_OK;
}

static DRESULT
sd_crypt_disk_write( BYTE a_drive, const BYTE *a_buffer, uint32_t a_sector, UINT a_count )
{
    (void)a_drive;
    if( NULL == volume_card || !cipher_ready )
    {
        return RES_NOTRDY;
    }
    if( !volume_range_valid( a_sector, a_count ) )
    {
        return RES_PARERR;
    }
    while( a_count > 0U )
    {
        const UINT chunk =
            ( a_count > SD_CRYPT_BUFFER_SECTORS ) ? SD_CRYPT_BUFFER_SECTORS : a_count;
        const uint32_t card_sector = a_sector + SD_VOLUME_FIRST_DATA_SECTOR;
        memcpy( dma_buffer, a_buffer, (size_t)chunk * SD_VOLUME_SECTOR_BYTES );
        if( !crypt_buffer( true, card_sector, chunk ) )
        {
            return RES_ERROR;
        }
        if( !storage_io_acquire( STORAGE_WAIT_FOREVER ) )
            return RES_ERROR;
        const esp_err_t result = sdmmc_write_sectors( volume_card, dma_buffer, card_sector, chunk );
        storage_io_release();
        if( ESP_OK != result )
        {
            ESP_LOGE( TAG,
                      "write of sector %" PRIu32 " failed: %s",
                      card_sector,
                      esp_err_to_name( result ) );
            return RES_ERROR;
        }
        a_buffer += (size_t)chunk * SD_VOLUME_SECTOR_BYTES;
        a_sector += chunk;
        a_count -= chunk;
    }
    return RES_OK;
}

static DRESULT sd_crypt_disk_ioctl( BYTE a_drive, BYTE a_command, void *a_data )
{
    (void)a_drive;
    if( NULL == volume_card )
    {
        return RES_NOTRDY;
    }
    switch( a_command )
    {
        case CTRL_SYNC:
            return RES_OK;
        case GET_SECTOR_COUNT:
            *(LBA_t *)a_data = volume_sectors;
            return RES_OK;
        case GET_SECTOR_SIZE:
            *(WORD *)a_data = (WORD)SD_VOLUME_SECTOR_BYTES;
            return RES_OK;
#if FF_USE_TRIM
        case CTRL_TRIM:
        {
            /* Freed clusters may be discarded; their old ciphertext is meaningless anyway. */
            const LBA_t *range = (const LBA_t *)a_data;
            if( range[ 1 ] < range[ 0 ] ||
                !volume_range_valid( (uint32_t)range[ 0 ],
                                     (UINT)( range[ 1 ] - range[ 0 ] + 1U ) ) )
            {
                return RES_PARERR;
            }
            if( ESP_OK != sdmmc_can_trim( volume_card ) )
            {
                return RES_PARERR;
            }
            /* The same choice as ESP-IDF's own SD disk driver. */
            const sdmmc_erase_arg_t argument = ( ESP_OK == sdmmc_can_discard( volume_card ) )
                                                   ? SDMMC_DISCARD_ARG
                                                   : SDMMC_ERASE_ARG;
            if( !storage_io_acquire( STORAGE_WAIT_FOREVER ) )
                return RES_ERROR;
            const esp_err_t result =
                sdmmc_erase_sectors( volume_card,
                                     (size_t)range[ 0 ] + SD_VOLUME_FIRST_DATA_SECTOR,
                                     (size_t)( range[ 1 ] - range[ 0 ] + 1U ),
                                     argument );
            storage_io_release();
            return ( ESP_OK == result ) ? RES_OK : RES_ERROR;
        }
#endif
        default:
            return RES_ERROR;
    }
}

static const ff_diskio_impl_t sd_crypt_disk = {
    .init = &sd_crypt_disk_initialize,
    .status = &sd_crypt_disk_status,
    .read = &sd_crypt_disk_read,
    .write = &sd_crypt_disk_write,
    .ioctl = &sd_crypt_disk_ioctl,
};

static sd_volume_copy_t
read_header_copy( uint32_t a_sector, sd_crypt_key_record_t *a_keys, sd_volume_header_t *a_header )
{
    const esp_err_t result = sdmmc_read_sectors( volume_card, dma_buffer, a_sector, 1U );
    if( ESP_OK != result )
    {
        ESP_LOGW(
            TAG, "header sector %" PRIu32 " unreadable: %s", a_sector, esp_err_to_name( result ) );
        return SD_VOLUME_COPY_UNKNOWN;
    }
    return sd_volume_classify( dma_buffer, header_mac, a_keys, a_header );
}

static esp_err_t write_header_copy( uint32_t a_sector,
                                    const sd_volume_header_t *a_header,
                                    sd_crypt_key_record_t *a_keys )
{
    if( !sd_volume_header_seal( a_header, dma_buffer, header_mac, a_keys ) )
    {
        return ESP_FAIL;
    }
    return sdmmc_write_sectors( volume_card, dma_buffer, a_sector, 1U );
}

/* Erase the whole card so nothing written before (including earlier plaintext) survives, then
   reinitialize it: SD cards in SPI mode need that after an erase. Best effort, because not
   every card accepts a whole-card erase; the new data key already makes old ciphertext unreadable. */
static esp_err_t erase_card( void )
{
    const int64_t started = esp_timer_get_time();
    const esp_err_t erase_result = sdmmc_full_erase( volume_card );
    if( ESP_OK != erase_result )
    {
        ESP_LOGW( TAG, "whole-card erase failed: %s", esp_err_to_name( erase_result ) );
    }
    else
    {
        ESP_LOGI(
            TAG, "erased card in %" PRId64 " ms", ( esp_timer_get_time() - started ) / 1000LL );
    }
    const sdmmc_host_t host = volume_card->host;
    return sdmmc_card_init( &host, volume_card );
}

static esp_err_t format_volume( const char *a_drive, sd_crypt_key_record_t *a_keys )
{
    const uint32_t backup = sd_volume_backup_sector( (uint32_t)volume_card->csd.capacity );
    uint8_t data_key[ SD_VOLUME_DATA_KEY_BYTES ];
    sd_volume_header_t header;
    esp_err_t result = ESP_FAIL;
    void *work = NULL;

    if( PSA_SUCCESS != psa_generate_random( data_key, sizeof( data_key ) ) ||
        PSA_SUCCESS != psa_generate_random( header.card_id, sizeof( header.card_id ) ) )
    {
        goto done;
    }
    result = key_wrap( a_keys,
                       true,
                       data_key,
                       sizeof( data_key ),
                       header.wrapped_key,
                       sizeof( header.wrapped_key ) );
    if( ESP_OK != result )
    {
        goto done;
    }
    result = erase_card();
    if( ESP_OK != result )
    {
        goto done;
    }
    result = set_data_key( data_key );
    if( ESP_OK != result )
    {
        goto done;
    }

    work = heap_caps_malloc( SD_CRYPT_MKFS_WORK_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
    if( NULL == work )
    {
        result = ESP_ERR_NO_MEM;
        goto done;
    }
    const int64_t started = esp_timer_get_time();
    const MKFS_PARM options = {
        .fmt = (BYTE)( FM_ANY | FM_SFD ),
        .n_fat = 2U,
        .align = 0U,
        .n_root = 0U,
        .au_size = SD_CRYPT_ALLOCATION_UNIT_BYTES,
    };
    const FRESULT made = f_mkfs( a_drive, &options, work, SD_CRYPT_MKFS_WORK_BYTES );
    if( FR_OK != made )
    {
        ESP_LOGE( TAG, "f_mkfs failed (%d)", (int)made );
        result = ESP_FAIL;
        goto done;
    }

    /* Headers last: until both are written the card still fails verification and a later
       mount formats it again, so an interrupted format never leaves a half-made volume. */
    result = write_header_copy( backup, &header, a_keys );
    if( ESP_OK == result )
    {
        result = write_header_copy( 0U, &header, a_keys );
    }
    if( ESP_OK == result )
    {
        ESP_LOGW( TAG,
                  "formatted encrypted SD volume in %" PRId64 " ms",
                  ( esp_timer_get_time() - started ) / 1000LL );
    }

done:
    free( work );
    wipe( data_key, sizeof( data_key ) );
    wipe( &header, sizeof( header ) );
    return result;
}

static void release_volume( const char *a_base_path )
{
    if( FF_DRV_NOT_USED != volume_drive )
    {
        const char drive[ 3 ] = { (char)( '0' + volume_drive ), ':', '\0' };
        if( NULL != volume_fs )
        {
            (void)f_mount( NULL, drive, 0 );
            (void)esp_vfs_fat_unregister_path( a_base_path );
            volume_fs = NULL;
        }
        ff_diskio_unregister( volume_drive );
        volume_drive = FF_DRV_NOT_USED;
    }
    clear_data_key();
    if( NULL != dma_buffer )
    {
        wipe( dma_buffer, SD_CRYPT_BUFFER_BYTES );
        heap_caps_free( dma_buffer );
        dma_buffer = NULL;
    }
    volume_card = NULL;
    volume_sectors = 0U;
}

esp_err_t sd_crypt_mount( sdmmc_card_t *a_card,
                          const char *a_base_path,
                          size_t a_max_files,
                          bool a_force_format,
                          sd_crypt_format_hook_t a_before_format,
                          void *a_hook_context,
                          bool *a_formatted )
{
    if( NULL != a_formatted )
    {
        *a_formatted = false;
    }
    if( NULL == a_card || NULL == a_base_path )
    {
        return ESP_ERR_INVALID_ARG;
    }
    if( NULL != volume_card )
    {
        return ESP_ERR_INVALID_STATE;
    }
    if( SD_VOLUME_SECTOR_BYTES != (uint32_t)a_card->csd.sector_size )
    {
        ESP_LOGE( TAG, "unsupported SD sector size %d", a_card->csd.sector_size );
        return ESP_ERR_NOT_SUPPORTED;
    }
    const uint32_t card_sectors = (uint32_t)a_card->csd.capacity;
    const uint32_t backup_sector = sd_volume_backup_sector( card_sectors );
    if( 0U == backup_sector )
    {
        ESP_LOGE( TAG, "SD card too small (%" PRIu32 " sectors)", card_sectors );
        return ESP_ERR_NOT_SUPPORTED;
    }

    /* The one internal DMA-capable buffer for the whole mount; nothing is allocated per I/O. */
    dma_buffer = heap_caps_aligned_alloc(
        4U, SD_CRYPT_BUFFER_BYTES, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT );
    if( NULL == dma_buffer )
    {
        return ESP_ERR_NO_MEM;
    }
    volume_card = a_card;
    volume_sectors = sd_volume_data_sectors( card_sectors );

    sd_crypt_key_record_t keys;
    esp_err_t result = load_device_keys( &keys );
    if( ESP_OK != result )
    {
        ESP_LOGE( TAG, "SD card keys unavailable: %s", esp_err_to_name( result ) );
        release_volume( a_base_path );
        return result;
    }

    sd_volume_header_t primary_header;
    sd_volume_header_t backup_header;
    const sd_volume_copy_t primary = read_header_copy( 0U, &keys, &primary_header );
    const sd_volume_copy_t backup = read_header_copy( backup_sector, &keys, &backup_header );
    bool use_backup = false;
    sd_volume_action_t action = sd_volume_decide( primary, backup, &use_backup );
    if( a_force_format && SD_VOLUME_ACTION_MOUNT == action )
        action = SD_VOLUME_ACTION_FORMAT;
    ESP_LOGI( TAG, "header copies %d/%d -> action %d", (int)primary, (int)backup, (int)action );

    if( SD_VOLUME_ACTION_RETRY == action )
    {
        /* No evidence about the card: an ordinary mount failure, retried after the cooldown. */
        result = ESP_ERR_INVALID_RESPONSE;
        goto fail;
    }
    if( SD_VOLUME_ACTION_REFUSE_NEWER == action )
    {
        ESP_LOGE( TAG, "SD card was formatted by newer firmware; not mounting it" );
        result = ESP_ERR_NOT_SUPPORTED;
        goto fail;
    }
    if( SD_VOLUME_ACTION_MOUNT == action )
    {
        uint8_t data_key[ SD_VOLUME_DATA_KEY_BYTES ];
        const sd_volume_header_t *header = use_backup ? &backup_header : &primary_header;
        result = key_wrap( &keys,
                           false,
                           header->wrapped_key,
                           sizeof( header->wrapped_key ),
                           data_key,
                           sizeof( data_key ) );
        if( ESP_OK == result )
        {
            result = set_data_key( data_key );
        }
        wipe( data_key, sizeof( data_key ) );
        if( ESP_OK != result )
        {
            /* The header verified, so the card is ours: never format it over a key error. */
            ESP_LOGE( TAG, "SD data key could not be unwrapped" );
            goto fail;
        }
    }

    result = ff_diskio_get_drive( &volume_drive );
    if( ESP_OK != result || FF_DRV_NOT_USED == volume_drive )
    {
        volume_drive = FF_DRV_NOT_USED;
        result = ESP_ERR_NO_MEM;
        goto fail;
    }
    ff_diskio_register( volume_drive, &sd_crypt_disk );
    const char drive[ 3 ] = { (char)( '0' + volume_drive ), ':', '\0' };
    const esp_vfs_fat_conf_t vfs = {
        .base_path = a_base_path,
        .fat_drive = drive,
        .max_files = a_max_files,
    };
    result = esp_vfs_fat_register( &vfs, &volume_fs );
    if( ESP_OK != result )
    {
        volume_fs = NULL;
        goto fail;
    }

    if( SD_VOLUME_ACTION_FORMAT == action && NULL != a_before_format &&
        SD_VOLUME_COPY_FOREIGN == primary )
        a_before_format( a_card, a_hook_context );

    if( SD_VOLUME_ACTION_FORMAT == action )
    {
        ESP_LOGW( TAG,
                  "SD card has no header this device can verify (%d/%d); formatting it",
                  (int)primary,
                  (int)backup );
        result = format_volume( drive, &keys );
        if( ESP_OK != result )
        {
            goto fail;
        }
        if( NULL != a_formatted )
        {
            *a_formatted = true;
        }
    }

    const FRESULT mounted = f_mount( volume_fs, drive, 1 );
    if( FR_OK != mounted )
    {
        /* A verified card with an unreadable FAT is reported, never formatted. */
        ESP_LOGE( TAG, "f_mount failed (%d)", (int)mounted );
        result = ESP_FAIL;
        goto fail;
    }
    wipe( &keys, sizeof( keys ) );
    return ESP_OK;

fail:
    wipe( &keys, sizeof( keys ) );
    release_volume( a_base_path );
    return result;
}

esp_err_t sd_crypt_unmount( const char *a_base_path )
{
    if( NULL == volume_card )
    {
        return ESP_ERR_INVALID_STATE;
    }
    release_volume( a_base_path );
    return ESP_OK;
}
