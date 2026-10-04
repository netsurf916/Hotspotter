#include "storage.h"
#include "storage_internal.h"

#include "bsp/spi.h"
#include "bsp/tdeck.h"
#include "core/event.h"
#include "driver/sdspi_host.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define STORAGE_PROBE_INTERVAL_US 1000000LL
#define STORAGE_REMOUNT_INTERVAL_US 2000000LL
#define STORAGE_PROBE_IO_TIMEOUT_MS 250U

static const char *TAG = "storage";
static sdmmc_card_t *card;
static bool initialized;
static bool mounted;
static bool media_lost;
static bool mount_failure_logged;
static int64_t last_media_check_us;

/*
 * SD I/O arbitration is the shared SPI bus lock: the SD card sits on the same SPI host as
 * the display, so filesystem operations must also exclude in-flight display DMA.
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

static void storage_unmount( void )
{
    if( mounted && card && storage_io_acquire( STORAGE_WAIT_FOREVER ) )
    {
        esp_vfs_fat_sdcard_unmount( STORAGE_MOUNT_POINT, card );
        storage_io_release();
    }
    card = NULL;
    mounted = false;
}

static esp_err_t storage_mount( bool log_failure )
{
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = bsp_spi_host();
    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.host_id = bsp_spi_host();
    slot.gpio_cs = TDECK_SD_CS_PIN;
    esp_vfs_fat_sdmmc_mount_config_t cfg = {
        .format_if_mount_failed = false, .max_files = 8, .allocation_unit_size = 16U * 1024U };
    if( !storage_io_acquire( STORAGE_WAIT_FOREVER ) )
        return ESP_ERR_NO_MEM;
    esp_err_t err = esp_vfs_fat_sdspi_mount( STORAGE_MOUNT_POINT, &host, &slot, &cfg, &card );
    storage_io_release();
    if( err != ESP_OK )
    {
        card = NULL;
        if( log_failure || !mount_failure_logged )
        {
            ESP_LOGW( TAG, "SD unavailable: %s", esp_err_to_name( err ) );
            mount_failure_logged = true;
        }
        return err;
    }
    mounted = true;
    media_lost = false;
    mount_failure_logged = false;
    last_media_check_us = esp_timer_get_time();
    event_emit( EVENT_STORAGE_MOUNTED, EVENT_SOURCE_STORAGE, ESP_OK );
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
    err = storage_mount( true );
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
    storage_unmount();
    media_lost = false;
    return storage_mount( true );
}

bool storage_is_available( void )
{
    return mounted && !media_lost;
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

    if( !allow_recovery || media_lost )
        return;

    /*
     * If no card was mounted at startup, allow later insertion. Once mounted media is lost,
     * keep the loss latched for the running session so open files are never invalidated by
     * an implicit unmount/remount underneath storage consumers.
     */
    if( mounted )
        return;

    if( now - last_media_check_us < STORAGE_REMOUNT_INTERVAL_US )
        return;
    last_media_check_us = now;

    esp_err_t err = storage_mount( false );
    if( err == ESP_OK )
        ESP_LOGI( TAG, "SD media mounted" );
}

esp_err_t storage_get_capacity( uint64_t *total_bytes, uint64_t *free_bytes )
{
    if( !storage_is_available() )
        return ESP_ERR_INVALID_STATE;
    if( !storage_io_acquire( STORAGE_WAIT_FOREVER ) )
        return ESP_ERR_NO_MEM;
    uint64_t total = 0;
    uint64_t free = 0;
    esp_err_t err = esp_vfs_fat_info( STORAGE_MOUNT_POINT, &total, &free );
    storage_io_release();
    if( err == ESP_OK )
    {
        if( total_bytes )
            *total_bytes = total;
        if( free_bytes )
            *free_bytes = free;
    }
    return err;
}
