#pragma once

#include "driver/spi_master.h"
#include "esp_err.h"

esp_err_t bsp_spi_init( void );
spi_host_device_t bsp_spi_host( void );
