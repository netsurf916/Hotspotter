#include "spi.h"
#include "tdeck.h"
#include <stdbool.h>

#define SPI_MAX_TRANSFER_SIZE ( TDECK_DISPLAY_WIDTH * 10U * sizeof( uint16_t ) )
static bool initialized;

esp_err_t bsp_spi_init( void )
{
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
