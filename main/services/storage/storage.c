/**
    storage.c : Hotspotter encrypted SD card storage
    Description: Mounts the SD card through the AES-256-CBC-ESSIV volume (sd_crypt). A card with
                 no Hotspotter header is formatted with a fresh key; when it held a plaintext
                 Hotspotter history, that history is carried across the conversion.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "storage.h"
#include "storage_internal.h"

#include "bsp/spi.h"
#include "bsp/tdeck.h"
#include "core/event.h"
#include "sd_crypt.h"

#include "diskio_impl.h"
#include "diskio_sdmmc.h"
#include "driver/sdspi_host.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "ff.h"
#include "sdmmc_cmd.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define STORAGE_PROBE_INTERVAL_US 1000000LL
#define STORAGE_REMOUNT_INTERVAL_US 3000000LL
#define STORAGE_PROBE_IO_TIMEOUT_MS 250U
#define STORAGE_MAX_OPEN_FILES 10U
#define STORAGE_LEGACY_HISTORY "/history/hotspotter.jsonl"
#define STORAGE_LEGACY_HISTORY_MAX ( 8U * 1024U * 1024U )

static const char *TAG = "storage";
static sdmmc_card_t *card;
static bool initialized;
static bool mounted;
static bool media_lost;
static bool mount_failure_logged;
static int64_t last_media_check_us;
static esp_err_t last_mount_result = ESP_ERR_NOT_FOUND;
static char *legacy_history;
static size_t legacy_history_length;

/*
 * SD I/O arbitration is the shared SPI bus lock: the SD card sits on the same SPI host as
 * the display. The encrypted volume driver also takes it for every sector transfer.
 */
_Static_assert( STORAGE_WAIT_FOREVER == BSP_SPI_WAIT_FOREVER,
                "storage and SPI bus wait sentinels must match" );

bool storage_io_acquire( uint32_t a_timeout_ms )
{
    return bsp_spi_bus_lock( a_timeout_ms );
}

void storage_io_release( void )
{
    bsp_spi_bus_unlock();
}

static void release_card( void )
{
    if( NULL == card )
        return;
    if( card->host.flags & SDMMC_HOST_FLAG_DEINIT_ARG )
        (void)card->host.deinit_p( card->host.slot );
    else
        (void)card->host.deinit();
    free( card );
    card = NULL;
}

/* Read a plaintext card's Hotspotter history before the card is formatted. Best effort. */
static void preserve_legacy_history( sdmmc_card_t *a_card, void *a_context )
{
    (void)a_context;
    BYTE drive = FF_DRV_NOT_USED;
    if( ESP_OK != ff_diskio_get_drive( &drive ) || FF_DRV_NOT_USED == drive )
        return;
    ff_diskio_register_sdmmc( drive, a_card );
    FATFS *fs = heap_caps_calloc( 1U, sizeof( FATFS ), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
    FIL *file = heap_caps_calloc( 1U, sizeof( FIL ), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
    char path[ 48 ];
    snprintf( path, sizeof( path ), "%u:%s", (unsigned)drive, STORAGE_LEGACY_HISTORY );
    char root[ 4 ] = { (char)( '0' + drive ), ':', '\0', '\0' };
    if( NULL != fs && NULL != file && FR_OK == f_mount( fs, root, 1 ) )
    {
        if( FR_OK == f_open( file, path, FA_READ ) )
        {
            const FSIZE_t size = f_size( file );
            if( 0U < size && size <= STORAGE_LEGACY_HISTORY_MAX )
            {
                legacy_history =
                    heap_caps_malloc( (size_t)size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
                UINT read = 0U;
                if( NULL != legacy_history &&
                    FR_OK == f_read( file, legacy_history, (UINT)size, &read ) &&
                    read == (UINT)size )
                {
                    legacy_history_length = read;
                    ESP_LOGW( TAG,
                              "kept %u bytes of plaintext history to re-write encrypted",
                              (unsigned)read );
                }
                else
                {
                    heap_caps_free( legacy_history );
                    legacy_history = NULL;
                }
            }
            (void)f_close( file );
        }
        (void)f_mount( NULL, root, 0 );
    }
    heap_caps_free( file );
    heap_caps_free( fs );
    ff_diskio_unregister( drive );
}

static void restore_legacy_history( void )
{
    if( NULL == legacy_history )
        return;
    (void)mkdir( STORAGE_MOUNT_POINT "/history", 0755 );
    FILE *file = fopen( STORAGE_MOUNT_POINT STORAGE_LEGACY_HISTORY, "w" );
    if( NULL != file )
    {
        const size_t written = fwrite( legacy_history, 1U, legacy_history_length, file );
        fclose( file );
        ESP_LOGI( TAG, "restored %u bytes of history onto the encrypted card", (unsigned)written );
    }
    memset( legacy_history, 0, legacy_history_length );
    heap_caps_free( legacy_history );
    legacy_history = NULL;
    legacy_history_length = 0U;
}

static esp_err_t mount_encrypted( bool a_force_format, bool *a_formatted )
{
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = bsp_spi_host();
    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.host_id = bsp_spi_host();
    slot.gpio_cs = TDECK_SD_CS_PIN;

    card = calloc( 1U, sizeof( *card ) );
    if( NULL == card )
        return ESP_ERR_NO_MEM;
    esp_err_t result = host.init();
    sdspi_dev_handle_t device = -1;
    if( ESP_OK == result )
        result = sdspi_host_init_device( &slot, &device );
    if( ESP_OK != result )
    {
        free( card );
        card = NULL;
        return result;
    }
    host.slot = device;
    result = sdmmc_card_init( &host, card );
    if( ESP_OK != result )
    {
        (void)sdspi_host_remove_device( device );
        free( card );
        card = NULL;
        return result;
    }
    result = sd_crypt_mount( card,
                             STORAGE_MOUNT_POINT,
                             STORAGE_MAX_OPEN_FILES,
                             a_force_format,
                             preserve_legacy_history,
                             NULL,
                             a_formatted );
    if( ESP_OK != result )
        release_card();
    return result;
}

static void unmount( void )
{
    if( mounted && storage_io_acquire( STORAGE_WAIT_FOREVER ) )
    {
        (void)sd_crypt_unmount( STORAGE_MOUNT_POINT );
        release_card();
        storage_io_release();
    }
    mounted = false;
}

static esp_err_t storage_mount( bool a_log_failure, bool a_force_format )
{
    if( !storage_io_acquire( STORAGE_WAIT_FOREVER ) )
        return ESP_ERR_TIMEOUT;
    bool formatted = false;
    /* Formatting a large card takes longer than the main-loop watchdog allows. */
    const bool watched = ESP_OK == esp_task_wdt_status( NULL );
    if( watched )
        (void)esp_task_wdt_delete( NULL );
    const esp_err_t result = mount_encrypted( a_force_format, &formatted );
    if( watched )
        (void)esp_task_wdt_add( NULL );
    storage_io_release();
    last_mount_result = result;
    if( ESP_OK != result )
    {
        if( NULL != legacy_history )
        {
            heap_caps_free( legacy_history );
            legacy_history = NULL;
        }
        if( a_log_failure || !mount_failure_logged )
        {
            ESP_LOGW( TAG, "SD unavailable: %s", esp_err_to_name( result ) );
            mount_failure_logged = true;
        }
        return result;
    }
    mounted = true;
    media_lost = false;
    mount_failure_logged = false;
    last_media_check_us = esp_timer_get_time();
    if( formatted )
        restore_legacy_history();
    ESP_LOGI( TAG,
              "encrypted SD mounted%s: %llu MiB",
              formatted ? " (newly formatted)" : "",
              (unsigned long long)( ( (uint64_t)card->csd.capacity * card->csd.sector_size ) /
                                    ( 1024ULL * 1024ULL ) ) );
    event_emit( EVENT_STORAGE_MOUNTED, EVENT_SOURCE_STORAGE, formatted ? 1 : 0 );
    return ESP_OK;
}

esp_err_t storage_init( void )
{
    if( initialized )
        return ESP_OK;
    esp_err_t err = bsp_spi_init();
    if( err != ESP_OK )
        return err;
    initialized = true;
    last_media_check_us = esp_timer_get_time();
    err = storage_mount( true, false );
    if( err != ESP_OK )
        ESP_LOGW( TAG, "storage provider ready without mounted media" );
    return ESP_OK;
}

esp_err_t storage_ensure_available( void )
{
    if( !initialized )
    {
        esp_err_t err = storage_init();
        if( err != ESP_OK )
            return err;
    }
    if( mounted && !media_lost )
        return ESP_OK;
    unmount();
    media_lost = false;
    return storage_mount( true, false );
}

bool storage_is_available( void )
{
    return mounted && !media_lost;
}

bool storage_is_encrypted( void )
{
    /* Every mounted volume goes through sd_crypt; plaintext cards are converted, never mounted. */
    return storage_is_available();
}

const char *storage_status_text( void )
{
    if( storage_is_available() )
        return "Mounted, encrypted";
    if( media_lost )
        return "Card removed or failed; reinsert and restart";
    switch( last_mount_result )
    {
        case ESP_ERR_NOT_SUPPORTED:
            return "Card formatted by newer firmware or unsupported";
        case ESP_ERR_INVALID_RESPONSE:
            return "Card header unreadable; retrying";
        case ESP_ERR_INVALID_VERSION:
            return "Card key record unusable";
        case ESP_ERR_NO_MEM:
            return "Not enough memory to mount";
        case ESP_ERR_TIMEOUT:
        case ESP_ERR_NOT_FOUND:
        case ESP_FAIL:
        default:
            return "No card detected";
    }
}

esp_err_t storage_probe_card( void )
{
    if( !storage_is_available() || !card )
        return ESP_ERR_INVALID_STATE;
    if( !storage_io_acquire( STORAGE_PROBE_IO_TIMEOUT_MS ) )
        return ESP_OK;
    if( !storage_is_available() || !card )
    {
        storage_io_release();
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = sdmmc_get_status( card );
    if( err != ESP_OK )
    {
        media_lost = true;
        event_emit( EVENT_STORAGE_LOST, EVENT_SOURCE_STORAGE, (int32_t)err );
    }
    storage_io_release();
    return err;
}

void storage_poll( bool allow_recovery )
{
    if( !initialized )
        return;
    int64_t now = esp_timer_get_time();
    if( storage_is_available() )
    {
        if( now - last_media_check_us < STORAGE_PROBE_INTERVAL_US )
            return;
        last_media_check_us = now;
        esp_err_t err = storage_probe_card();
        if( err != ESP_OK )
            ESP_LOGW( TAG, "SD media lost: %s", esp_err_to_name( err ) );
        return;
    }
    if( !allow_recovery || media_lost || mounted )
        return;
    if( now - last_media_check_us < STORAGE_REMOUNT_INTERVAL_US )
        return;
    last_media_check_us = now;
    (void)storage_mount( false, false );
}

esp_err_t storage_get_capacity( uint64_t *total_bytes, uint64_t *free_bytes )
{
    if( !storage_is_available() )
        return ESP_ERR_INVALID_STATE;
    uint64_t total = 0;
    uint64_t free_space = 0;
    esp_err_t err = esp_vfs_fat_info( STORAGE_MOUNT_POINT, &total, &free_space );
    if( err == ESP_OK )
    {
        if( total_bytes )
            *total_bytes = total;
        if( free_bytes )
            *free_bytes = free_space;
    }
    return err;
}

esp_err_t storage_erase_card( void )
{
    if( !initialized || !mounted )
        return ESP_ERR_INVALID_STATE;
    /* Writers must let go of their files first; the volume vanishes underneath them. */
    event_emit( EVENT_STORAGE_LOST, EVENT_SOURCE_STORAGE, ESP_ERR_INVALID_STATE );
    unmount();
    media_lost = false;
    const esp_err_t result = storage_mount( true, true );
    return result;
}
