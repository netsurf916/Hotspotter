#include "bsp.h"
#include "tdeck.h"
#include "driver/gpio.h"

esp_err_t bsp_init( void )
{
    gpio_config_t config = {
        .pin_bit_mask = ( 1ULL << TDECK_POWER_ENABLE_PIN ) | ( 1ULL << TDECK_DISPLAY_CS_PIN ) |
                        ( 1ULL << TDECK_SD_CS_PIN ) | ( 1ULL << TDECK_SX1262_CS_PIN ),
        .mode = GPIO_MODE_OUTPUT,
    };

    esp_err_t result = gpio_config( &config );
    if( result != ESP_OK )
    {
        return result;
    }

    gpio_set_level( TDECK_POWER_ENABLE_PIN, 1 );
    gpio_set_level( TDECK_DISPLAY_CS_PIN, 1 );
    gpio_set_level( TDECK_SD_CS_PIN, 1 );
    gpio_set_level( TDECK_SX1262_CS_PIN, 1 );
    return ESP_OK;
}
