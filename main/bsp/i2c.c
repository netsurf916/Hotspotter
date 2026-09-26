#include "i2c.h"
#include "tdeck.h"

#define I2C_FREQUENCY_HZ 400000U
#define I2C_PROBE_TIMEOUT_MS 50
#define I2C_TRANSFER_TIMEOUT_MS 100

static i2c_master_bus_handle_t bus;

esp_err_t bsp_i2c_init( void )
{
    if( bus )
        return ESP_OK;
    i2c_master_bus_config_t cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = TDECK_I2C_SDA_PIN,
        .scl_io_num = TDECK_I2C_SCL_PIN,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    return i2c_new_master_bus( &cfg, &bus );
}

i2c_master_bus_handle_t bsp_i2c_handle( void )
{
    return ESP_OK == bsp_i2c_init() ? bus : NULL;
}

esp_err_t bsp_i2c_probe( uint16_t address )
{
    esp_err_t err = bsp_i2c_init();
    return err == ESP_OK ? i2c_master_probe( bus, address, I2C_PROBE_TIMEOUT_MS ) : err;
}

esp_err_t bsp_i2c_add_device( uint16_t address, i2c_master_dev_handle_t *device )
{
    if( !device )
        return ESP_ERR_INVALID_ARG;
    esp_err_t err = bsp_i2c_init();
    if( err != ESP_OK )
        return err;
    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = address,
        .scl_speed_hz = I2C_FREQUENCY_HZ,
    };
    return i2c_master_bus_add_device( bus, &cfg, device );
}

esp_err_t bsp_i2c_transmit( i2c_master_dev_handle_t device, const uint8_t *data, size_t length )
{
    if( !device || !data || !length )
        return ESP_ERR_INVALID_ARG;
    return i2c_master_transmit( device, data, length, I2C_TRANSFER_TIMEOUT_MS );
}

esp_err_t bsp_i2c_receive( i2c_master_dev_handle_t device, uint8_t *data, size_t length )
{
    if( !device || !data || !length )
        return ESP_ERR_INVALID_ARG;
    return i2c_master_receive( device, data, length, I2C_TRANSFER_TIMEOUT_MS );
}

esp_err_t bsp_i2c_transmit_receive( i2c_master_dev_handle_t device,
                                    const uint8_t *write_data,
                                    size_t write_length,
                                    uint8_t *read_data,
                                    size_t read_length )
{
    if( !device || !write_data || !write_length || !read_data || !read_length )
        return ESP_ERR_INVALID_ARG;
    return i2c_master_transmit_receive(
        device, write_data, write_length, read_data, read_length, I2C_TRANSFER_TIMEOUT_MS );
}
