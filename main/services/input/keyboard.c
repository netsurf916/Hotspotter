#include "keyboard.h"

#include "bsp/i2c.h"
#include "bsp/tdeck.h"
#include "driver/i2c_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define KEY_QUEUE_CAPACITY 16U
#define KEYBOARD_BACKLIGHT_COMMAND 0x01U
#define KEYBOARD_DEFAULT_BACKLIGHT_COMMAND 0x02U
#define KEYBOARD_POWERUP_DELAY_MS 500U

static i2c_master_dev_handle_t keyboard;
static bool available;
static uint8_t queue[ KEY_QUEUE_CAPACITY ];
static unsigned q_read, q_write;

static bool enqueue( uint8_t key )
{
    unsigned next = ( q_write + 1U ) % KEY_QUEUE_CAPACITY;
    if( next == q_read )
        return false;
    queue[ q_write ] = key;
    q_write = next;
    return true;
}

esp_err_t keyboard_init( void )
{
    if( available )
        return ESP_OK;
    vTaskDelay( pdMS_TO_TICKS( KEYBOARD_POWERUP_DELAY_MS ) );
    esp_err_t err = bsp_i2c_probe( TDECK_KEYBOARD_I2C_ADDRESS );
    if( err != ESP_OK )
        return err;
    err = bsp_i2c_add_device( TDECK_KEYBOARD_I2C_ADDRESS, &keyboard );
    if( err == ESP_OK )
        available = true;
    return err;
}

void keyboard_poll( void )
{
    if( !available )
        return;
    uint8_t key = 0;
    if( bsp_i2c_receive( keyboard, &key, 1U ) == ESP_OK && key != 0U )
        (void)enqueue( key );
}

bool keyboard_available( void )
{
    return available;
}
bool keyboard_get( uint8_t *key )
{
    if( !key || q_read == q_write )
        return false;
    *key = queue[ q_read ];
    q_read = ( q_read + 1U ) % KEY_QUEUE_CAPACITY;
    return true;
}

static esp_err_t set_brightness_command( uint8_t command, uint8_t brightness )
{
    if( !available )
        return ESP_ERR_INVALID_STATE;
    uint8_t data[ 2 ] = { command, brightness };
    return bsp_i2c_transmit( keyboard, data, sizeof( data ) );
}

esp_err_t keyboard_set_backlight( uint8_t brightness )
{
    return set_brightness_command( KEYBOARD_BACKLIGHT_COMMAND, brightness );
}

esp_err_t keyboard_set_default_backlight( uint8_t brightness )
{
    if( brightness < 30U )
        return ESP_ERR_INVALID_ARG;
    return set_brightness_command( KEYBOARD_DEFAULT_BACKLIGHT_COMMAND, brightness );
}
