#include "display.h"

#include "bsp/spi.h"
#include "bsp/tdeck.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

#define DMA_ROWS 10U
#define PIXEL_COUNT ( DISPLAY_WIDTH * DISPLAY_HEIGHT )
#define DMA_PIXEL_COUNT ( DISPLAY_WIDTH * DMA_ROWS )
#define PULSE_STEPS 16U
#define TDECK_ST7789_RESET_SETTLE_MS 120U
#define TDECK_ST7789_SLEEP_OUT_SETTLE_MS 120U
#define TDECK_ST7789_DISPLAY_ON_SETTLE_MS 120U
#define BURN_IN_SHIFT_INTERVAL_US 30000000LL
#define DISPLAY_BUS_LOCK_TIMEOUT_MS 250U
#define DISPLAY_TRANSFER_TIMEOUT_US 200000LL

typedef struct
{
    uint8_t command;
    uint8_t data[ 14 ];
    uint8_t length;
} st7789_init_command_t;

/*
 * LilyGO T-Deck Setup210 selects INIT_SEQUENCE_2 from its bundled TFT_eSPI.
 * ESP-IDF's generic ST7789 driver intentionally performs only basic setup, so
 * keep the board-specific voltage, frame-rate, porch, and gamma tuning here.
 */
static const st7789_init_command_t tdeck_st7789_init[] = {
    { 0x13, { 0 }, 0 },
    { 0x3A, { 0x55 }, 1 },
    { 0xB2, { 0x0C, 0x0C, 0x00, 0x33, 0x33 }, 5 },
    { 0xB7, { 0x75 }, 1 },
    { 0xBB, { 0x1A }, 1 },
    { 0xC0, { 0x2C }, 1 },
    { 0xC2, { 0x01 }, 1 },
    { 0xC3, { 0x13 }, 1 },
    { 0xC4, { 0x20 }, 1 },
    { 0xC6, { 0x0F }, 1 },
    { 0xD0, { 0xA4, 0xA1 }, 2 },
    { 0xE0,
      { 0xD0, 0x0D, 0x14, 0x0D, 0x0D, 0x09, 0x38, 0x44, 0x4E, 0x3A, 0x17, 0x18, 0x2F, 0x30 },
      14 },
    { 0xE1,
      { 0xD0, 0x09, 0x0F, 0x08, 0x07, 0x14, 0x37, 0x44, 0x4D, 0x38, 0x15, 0x16, 0x2C, 0x3E },
      14 },
};

_Static_assert( DISPLAY_WIDTH == TDECK_DISPLAY_WIDTH,
                "display service width must match the T-Deck BSP" );
_Static_assert( DISPLAY_HEIGHT == TDECK_DISPLAY_HEIGHT,
                "display service height must match the T-Deck BSP" );

static esp_lcd_panel_handle_t panel;
static uint16_t *framebuffer;
static uint16_t *dma_buffer;
static volatile bool transfer_done;
static bool output_enabled;
static uint8_t pulse_level;
static int64_t presentation_epoch_us;
static size_t last_presentation_index;

static bool transfer_complete( esp_lcd_panel_io_handle_t io,
                               esp_lcd_panel_io_event_data_t *event,
                               void *context )
{
    (void)io;
    (void)event;
    *(volatile bool *)context = true;
    return false;
}

static esp_err_t wait_transfer( void )
{
    /* One 10-row chunk takes ~2.5 ms at 20 MHz; never spin forever on a lost completion. */
    const int64_t deadline_us = esp_timer_get_time() + DISPLAY_TRANSFER_TIMEOUT_US;
    while( !transfer_done )
    {
        if( esp_timer_get_time() >= deadline_us )
            return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

static esp_err_t apply_tdeck_st7789_init( esp_lcd_panel_io_handle_t io )
{
    for( size_t index = 0U; index < sizeof( tdeck_st7789_init ) / sizeof( tdeck_st7789_init[ 0 ] );
         ++index )
    {
        const st7789_init_command_t *entry = &tdeck_st7789_init[ index ];
        esp_err_t result = esp_lcd_panel_io_tx_param(
            io, entry->command, entry->length ? entry->data : NULL, entry->length );
        if( result != ESP_OK )
            return result;
    }
    return ESP_OK;
}

static void cleanup_failed_init( esp_lcd_panel_io_handle_t io )
{
    gpio_set_level( TDECK_DISPLAY_BACKLIGHT_PIN, 0 );
    output_enabled = false;
    pulse_level = 0;

    if( panel )
    {
        (void)esp_lcd_panel_del( panel );
        panel = NULL;
    }
    if( io )
    {
        (void)esp_lcd_panel_io_del( io );
    }
    if( dma_buffer )
    {
        heap_caps_free( dma_buffer );
        dma_buffer = NULL;
    }
    if( framebuffer )
    {
        heap_caps_free( framebuffer );
        framebuffer = NULL;
    }
}

esp_err_t display_init( void )
{
    esp_err_t err = bsp_spi_init();
    if( err != ESP_OK )
        return err;

    gpio_config_t bl = { .pin_bit_mask = 1ULL << TDECK_DISPLAY_BACKLIGHT_PIN,
                         .mode = GPIO_MODE_OUTPUT };
    err = gpio_config( &bl );
    if( err != ESP_OK )
        return err;
    gpio_set_level( TDECK_DISPLAY_BACKLIGHT_PIN, 0 );

    framebuffer =
        heap_caps_calloc( PIXEL_COUNT, sizeof( uint16_t ), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
    dma_buffer = heap_caps_malloc( DMA_PIXEL_COUNT * sizeof( uint16_t ),
                                   MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL );
    if( !framebuffer || !dma_buffer )
    {
        cleanup_failed_init( NULL );
        return ESP_ERR_NO_MEM;
    }

    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_io_spi_config_t io_cfg = { .dc_gpio_num = TDECK_DISPLAY_DC_PIN,
                                             .cs_gpio_num = TDECK_DISPLAY_CS_PIN,
                                             .pclk_hz = 20000000,
                                             .lcd_cmd_bits = 8,
                                             .lcd_param_bits = 8,
                                             .spi_mode = 0,
                                             .trans_queue_depth = 10 };
    err = esp_lcd_new_panel_io_spi( (esp_lcd_spi_bus_handle_t)bsp_spi_host(), &io_cfg, &io );
    if( err != ESP_OK )
    {
        cleanup_failed_init( io );
        return err;
    }

    esp_lcd_panel_io_callbacks_t callbacks = { .on_color_trans_done = transfer_complete };
    err = esp_lcd_panel_io_register_event_callbacks( io, &callbacks, (void *)&transfer_done );
    if( err != ESP_OK )
    {
        cleanup_failed_init( io );
        return err;
    }

    esp_lcd_panel_dev_config_t panel_cfg = { .reset_gpio_num = -1,
                                             .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
                                             .data_endian = LCD_RGB_DATA_ENDIAN_LITTLE,
                                             .bits_per_pixel = 16 };
    err = esp_lcd_new_panel_st7789( io, &panel_cfg, &panel );
    if( err != ESP_OK )
    {
        cleanup_failed_init( io );
        return err;
    }

    err = esp_lcd_panel_reset( panel );
    if( err == ESP_OK )
    {
        vTaskDelay( pdMS_TO_TICKS( TDECK_ST7789_RESET_SETTLE_MS ) );
        err = esp_lcd_panel_init( panel );
    }
    if( err == ESP_OK )
    {
        vTaskDelay( pdMS_TO_TICKS( TDECK_ST7789_SLEEP_OUT_SETTLE_MS ) );
        err = apply_tdeck_st7789_init( io );
    }
    if( err == ESP_OK )
        err = esp_lcd_panel_swap_xy( panel, true );
    if( err == ESP_OK )
        err = esp_lcd_panel_mirror( panel, true, false );
    if( err == ESP_OK )
        err = esp_lcd_panel_invert_color( panel, true );
    if( err == ESP_OK )
    {
        vTaskDelay( pdMS_TO_TICKS( TDECK_ST7789_DISPLAY_ON_SETTLE_MS ) );
        err = esp_lcd_panel_disp_on_off( panel, true );
    }
    if( err == ESP_OK )
        vTaskDelay( pdMS_TO_TICKS( TDECK_ST7789_DISPLAY_ON_SETTLE_MS ) );
    if( err != ESP_OK )
    {
        cleanup_failed_init( io );
        return err;
    }

    output_enabled = true;
    presentation_epoch_us = esp_timer_get_time();
    last_presentation_index = 0U;
    display_clear( 0 );
    err = display_present();
    if( err != ESP_OK )
    {
        cleanup_failed_init( io );
        return err;
    }

    display_set_brightness( 100 );
    return ESP_OK;
}

void display_set_brightness( uint8_t percent )
{
    if( percent > 100U )
        percent = 100U;
    uint8_t target = (uint8_t)( ( (uint32_t)percent * PULSE_STEPS + 99U ) / 100U );
    if( target > PULSE_STEPS )
        target = PULSE_STEPS;
    if( !target )
    {
        gpio_set_level( TDECK_DISPLAY_BACKLIGHT_PIN, 0 );
        vTaskDelay( pdMS_TO_TICKS( 3 ) );
        pulse_level = 0;
        return;
    }
    if( !pulse_level )
    {
        gpio_set_level( TDECK_DISPLAY_BACKLIGHT_PIN, 1 );
        pulse_level = PULSE_STEPS;
        esp_rom_delay_us( 30 );
    }
    uint8_t from = PULSE_STEPS - pulse_level;
    uint8_t to = PULSE_STEPS - target;
    uint8_t pulses = (uint8_t)( ( PULSE_STEPS + to - from ) % PULSE_STEPS );
    for( uint8_t i = 0; i < pulses; ++i )
    {
        gpio_set_level( TDECK_DISPLAY_BACKLIGHT_PIN, 0 );
        gpio_set_level( TDECK_DISPLAY_BACKLIGHT_PIN, 1 );
    }
    pulse_level = target;
}

esp_err_t display_set_output_enabled( bool enabled )
{
    if( !panel )
        return ESP_ERR_INVALID_STATE;
    if( !bsp_spi_bus_lock( BSP_SPI_WAIT_FOREVER ) )
        return ESP_ERR_INVALID_STATE;
    esp_err_t err = esp_lcd_panel_disp_on_off( panel, enabled );
    bsp_spi_bus_unlock();
    if( err == ESP_OK )
        output_enabled = enabled;
    return err;
}

bool display_output_enabled( void )
{
    return output_enabled;
}

esp_err_t display_enter_low_power( void )
{
    if( !panel )
        return ESP_ERR_INVALID_STATE;
    display_set_brightness( 0 );
    esp_err_t err = display_set_output_enabled( false );
    if( err == ESP_OK )
    {
        if( !bsp_spi_bus_lock( BSP_SPI_WAIT_FOREVER ) )
            return ESP_ERR_INVALID_STATE;
        err = esp_lcd_panel_disp_sleep( panel, true );
        bsp_spi_bus_unlock();
        if( err == ESP_OK )
            vTaskDelay( pdMS_TO_TICKS( 20U ) );
    }
    return err;
}

esp_err_t display_exit_low_power( void )
{
    if( !panel )
        return ESP_ERR_INVALID_STATE;
    if( !bsp_spi_bus_lock( BSP_SPI_WAIT_FOREVER ) )
        return ESP_ERR_INVALID_STATE;
    esp_err_t err = esp_lcd_panel_disp_sleep( panel, false );
    bsp_spi_bus_unlock();
    if( err == ESP_OK )
    {
        vTaskDelay( pdMS_TO_TICKS( 20U ) );
        err = display_set_output_enabled( true );
    }
    if( err == ESP_OK )
        vTaskDelay( pdMS_TO_TICKS( TDECK_ST7789_DISPLAY_ON_SETTLE_MS ) );
    return err;
}

uint16_t *display_framebuffer( void )
{
    return framebuffer;
}
size_t display_framebuffer_pixels( void )
{
    return PIXEL_COUNT;
}
void display_clear( uint16_t color )
{
    if( !framebuffer )
        return;
    for( size_t i = 0; i < PIXEL_COUNT; ++i )
        framebuffer[ i ] = color;
}

void display_fill_rect( int x, int y, int width, int height, uint16_t color )
{
    if( !framebuffer || width <= 0 || height <= 0 )
        return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + width;
    int y1 = y + height;
    if( x1 > (int)DISPLAY_WIDTH )
        x1 = DISPLAY_WIDTH;
    if( y1 > (int)DISPLAY_HEIGHT )
        y1 = DISPLAY_HEIGHT;
    if( x0 >= x1 || y0 >= y1 )
        return;
    for( int row = y0; row < y1; ++row )
        for( int column = x0; column < x1; ++column )
            framebuffer[ (size_t)row * DISPLAY_WIDTH + (size_t)column ] = color;
}

esp_err_t
display_write_rect( int x, int y, int width, int height, const uint16_t *pixels, size_t count )
{
    if( !framebuffer || !pixels || x < 0 || y < 0 || width <= 0 || height <= 0 ||
        x + width > (int)DISPLAY_WIDTH || y + height > (int)DISPLAY_HEIGHT ||
        count < (size_t)width * height )
        return ESP_ERR_INVALID_ARG;
    for( int row = 0; row < height; ++row )
        memcpy( &framebuffer[ ( y + row ) * DISPLAY_WIDTH + x ],
                &pixels[ row * width ],
                (size_t)width * sizeof( uint16_t ) );
    return ESP_OK;
}

static size_t presentation_index( void )
{
    const int64_t elapsed = esp_timer_get_time() - presentation_epoch_us;
    return (size_t)( elapsed / BURN_IN_SHIFT_INTERVAL_US ) % 9U;
}

static void presentation_offset( int *a_x_offset, int *a_y_offset )
{
    static const int8_t offsets[][ 2 ] = {
        { 0, 0 },
        { 1, 0 },
        { 1, 1 },
        { 0, 1 },
        { -1, 1 },
        { -1, 0 },
        { -1, -1 },
        { 0, -1 },
        { 1, -1 },
    };

    const size_t index = presentation_index();
    *a_x_offset = offsets[ index ][ 0 ];
    *a_y_offset = offsets[ index ][ 1 ];
}

esp_err_t display_present( void )
{
    if( !panel || !framebuffer || !dma_buffer || !output_enabled )
        return ESP_ERR_INVALID_STATE;

    /*
     * The SD card shares this SPI host. Hold the bus lock for the whole frame, including
     * waiting for each chunk's DMA to finish, so an SD command from another task cannot
     * start while display data is still on the wire. If storage holds the bus for longer
     * than the timeout, skip this frame; the UI re-renders on its next cycle.
     */
    if( !bsp_spi_bus_lock( DISPLAY_BUS_LOCK_TIMEOUT_MS ) )
        return ESP_ERR_TIMEOUT;

    int x_offset;
    int y_offset;
    presentation_offset( &x_offset, &y_offset );
    const size_t index = presentation_index();

    for( unsigned y = 0; y < DISPLAY_HEIGHT; y += DMA_ROWS )
    {
        unsigned rows = DISPLAY_HEIGHT - y;
        if( rows > DMA_ROWS )
            rows = DMA_ROWS;

        for( unsigned row = 0U; row < rows; ++row )
        {
            const int source_y = (int)y + (int)row - y_offset;
            uint16_t *destination = &dma_buffer[ row * DISPLAY_WIDTH ];

            for( unsigned x = 0U; x < DISPLAY_WIDTH; ++x )
            {
                const int source_x = (int)x - x_offset;
                destination[ x ] =
                    source_x >= 0 && source_x < (int)DISPLAY_WIDTH && source_y >= 0 &&
                            source_y < (int)DISPLAY_HEIGHT
                        ? framebuffer[ (size_t)source_y * DISPLAY_WIDTH + (size_t)source_x ]
                        : 0U;
            }
        }

        transfer_done = false;
        esp_err_t err = esp_lcd_panel_draw_bitmap(
            panel, 0, (int)y, DISPLAY_WIDTH, (int)( y + rows ), dma_buffer );
        if( ESP_OK == err )
            err = wait_transfer();
        if( ESP_OK != err )
        {
            bsp_spi_bus_unlock();
            return err;
        }
    }
    bsp_spi_bus_unlock();
    last_presentation_index = index;
    return ESP_OK;
}

esp_err_t display_present_area( int a_x, int a_y, int a_width, int a_height )
{
    if( !panel || !framebuffer || !dma_buffer || !output_enabled )
        return ESP_ERR_INVALID_STATE;
    if( presentation_index() != last_presentation_index )
        return display_present();

    int x_offset;
    int y_offset;
    presentation_offset( &x_offset, &y_offset );

    /* Screen rectangle covering the shifted source area, clipped to the panel. */
    int x0 = a_x + x_offset;
    int y0 = a_y + y_offset;
    int x1 = a_x + a_width + x_offset;
    int y1 = a_y + a_height + y_offset;
    if( x0 < 0 )
        x0 = 0;
    if( y0 < 0 )
        y0 = 0;
    if( x1 > (int)DISPLAY_WIDTH )
        x1 = DISPLAY_WIDTH;
    if( y1 > (int)DISPLAY_HEIGHT )
        y1 = DISPLAY_HEIGHT;
    if( x0 >= x1 || y0 >= y1 )
        return ESP_OK;

    const unsigned width = (unsigned)( x1 - x0 );
    const unsigned rows_per_chunk = DMA_PIXEL_COUNT / width;
    if( !bsp_spi_bus_lock( DISPLAY_BUS_LOCK_TIMEOUT_MS ) )
        return ESP_ERR_TIMEOUT;
    for( int y = y0; y < y1; y += (int)rows_per_chunk )
    {
        int rows = y1 - y;
        if( rows > (int)rows_per_chunk )
            rows = (int)rows_per_chunk;
        for( int row = 0; row < rows; ++row )
        {
            const int source_y = y + row - y_offset;
            uint16_t *destination = &dma_buffer[ (size_t)row * width ];
            for( unsigned column = 0U; column < width; ++column )
            {
                const int source_x = x0 + (int)column - x_offset;
                destination[ column ] =
                    source_x >= 0 && source_x < (int)DISPLAY_WIDTH && source_y >= 0 &&
                            source_y < (int)DISPLAY_HEIGHT
                        ? framebuffer[ (size_t)source_y * DISPLAY_WIDTH + (size_t)source_x ]
                        : 0U;
            }
        }
        transfer_done = false;
        esp_err_t err = esp_lcd_panel_draw_bitmap( panel, x0, y, x1, y + rows, dma_buffer );
        if( ESP_OK == err )
            err = wait_transfer();
        if( ESP_OK != err )
        {
            bsp_spi_bus_unlock();
            return err;
        }
    }
    bsp_spi_bus_unlock();
    return ESP_OK;
}

void display_poll( void )
{
    if( !output_enabled )
        return;

    const size_t index = presentation_index();
    if( index != last_presentation_index )
        (void)display_present();
}
