#pragma once

#include "driver/i2c_master.h"
#include "esp_err.h"
#include <stddef.h>
#include <stdint.h>

esp_err_t bsp_i2c_init( void );
i2c_master_bus_handle_t bsp_i2c_handle( void );
esp_err_t bsp_i2c_probe( uint16_t address );
esp_err_t bsp_i2c_add_device( uint16_t address, i2c_master_dev_handle_t *device );
esp_err_t bsp_i2c_transmit( i2c_master_dev_handle_t device, const uint8_t *data, size_t length );
esp_err_t bsp_i2c_receive( i2c_master_dev_handle_t device, uint8_t *data, size_t length );
esp_err_t bsp_i2c_transmit_receive( i2c_master_dev_handle_t device,
                                    const uint8_t *write_data,
                                    size_t write_length,
                                    uint8_t *read_data,
                                    size_t read_length );
