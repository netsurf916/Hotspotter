#include "spi.h"
#include "tdeck.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <stdbool.h>

#define SPI_MAX_TRANSFER_SIZE ( TDECK_DISPLAY_WIDTH * 10U * sizeof( uint16_t ) )
static bool initialized;
static StaticSemaphore_t bus_mutex_buffer;
static SemaphoreHandle_t bus_mutex;

static void ensure_bus_mutex( void )
{
    /* Created from bsp_spi_init() during single-threaded boot; lazy creation is a fallback. */
    if( NULL == bus_mutex )
        bus_mutex = xSemaphoreCreateRecursiveMutexStatic( &bus_mutex_buffer );
}

esp_err_t bsp_spi_init( void )
{
    ensure_bus_mutex();
    if( initialized )
        return ESP_OK;
    spi_bus_config_t cfg = {
        .mosi_io_num = TDECK_SPI_MOSI_PIN,
        .miso_io_num = TDECK_SPI_MISO_PIN,
        .sclk_io_num = TDECK_SPI_SCLK_PIN,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = SPI_MAX_TRANSFER_SIZE,
    };
    esp_err_t err = spi_bus_initialize( TDECK_SPI_HOST, &cfg, SPI_DMA_CH_AUTO );
    if( err == ESP_OK )
        initialized = true;
    return err;
}

spi_host_device_t bsp_spi_host( void )
{
    return TDECK_SPI_HOST;
}

bool bsp_spi_bus_lock( uint32_t a_timeout_ms )
{
    ensure_bus_mutex();
    if( NULL == bus_mutex )
        return false;

    TickType_t timeout = portMAX_DELAY;
    if( BSP_SPI_WAIT_FOREVER != a_timeout_ms )
    {
        timeout = pdMS_TO_TICKS( a_timeout_ms );
        if( a_timeout_ms > 0U && 0U == timeout )
            timeout = 1U;
    }
    return pdTRUE == xSemaphoreTakeRecursive( bus_mutex, timeout );
}

void bsp_spi_bus_unlock( void )
{
    if( NULL != bus_mutex )
        (void)xSemaphoreGiveRecursive( bus_mutex );
}
