#pragma once

#include "driver/spi_master.h"
#include "esp_err.h"

#include <stdbool.h>
#include <stdint.h>

#define BSP_SPI_WAIT_FOREVER UINT32_MAX

esp_err_t bsp_spi_init( void );
spi_host_device_t bsp_spi_host( void );

/**
 * @brief Serialize whole operations on the shared T-Deck SPI bus (display + SD card).
 * @details The ST7789 streams frames as queued DMA transactions that keep running after
 *          esp_lcd releases the driver's bus lock, while sdspi issues polling transactions
 *          from other tasks. Holding this recursive lock across a complete display update
 *          (until its DMA completes) or a complete SD/filesystem operation keeps the two
 *          from ever starting a transaction while the other still owns the hardware.
 */
bool bsp_spi_bus_lock( uint32_t a_timeout_ms );
void bsp_spi_bus_unlock( void );
