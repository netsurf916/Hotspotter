#include "audio_output.h"

#include "bsp/tdeck.h"
#include "core/event.h"
#include "driver/i2s_std.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <string.h>

static i2s_chan_handle_t tx_channel;
static bool initialized;
static bool opened;
static audio_format_t active_format;
static StaticSemaphore_t output_mutex_storage;
static SemaphoreHandle_t output_mutex;

static bool output_lock( void )
{
    return output_mutex && xSemaphoreTake( output_mutex, portMAX_DELAY ) == pdTRUE;
}

static void output_unlock( void )
{
    if( output_mutex )
        (void)xSemaphoreGive( output_mutex );
}

esp_err_t audio_output_init( void )
{
    if( initialized )
        return ESP_OK;
    output_mutex = xSemaphoreCreateMutexStatic( &output_mutex_storage );
    if( !output_mutex )
        return ESP_ERR_NO_MEM;
    initialized = true;
    return ESP_OK;
}

bool audio_output_available( void )
{
    return initialized;
}

esp_err_t audio_output_open( const audio_format_t *format )
{
    if( !format || format->bits_per_sample != 16U || format->sample_rate_hz < 8000U ||
        format->sample_rate_hz > 48000U || ( format->channels != 1U && format->channels != 2U ) )
        return ESP_ERR_INVALID_ARG;

    esp_err_t err = audio_output_init();
    if( err != ESP_OK )
        return err;
    if( !output_lock() )
        return ESP_ERR_INVALID_STATE;
    if( opened )
    {
        output_unlock();
        return ESP_ERR_INVALID_STATE;
    }

    i2s_chan_config_t channel_cfg = I2S_CHANNEL_DEFAULT_CONFIG( I2S_NUM_1, I2S_ROLE_MASTER );
    err = i2s_new_channel( &channel_cfg, &tx_channel, NULL );
    if( err != ESP_OK )
    {
        tx_channel = NULL;
        output_unlock();
        return err;
    }
    i2s_std_slot_config_t slot = I2S_STD_MSB_SLOT_DEFAULT_CONFIG(
        I2S_DATA_BIT_WIDTH_16BIT,
        format->channels == 1U ? I2S_SLOT_MODE_MONO : I2S_SLOT_MODE_STEREO );
    i2s_std_config_t cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG( format->sample_rate_hz ),
        .slot_cfg = slot,
        .gpio_cfg = { .mclk = I2S_GPIO_UNUSED,
                      .bclk = TDECK_SPEAKER_BCLK_PIN,
                      .ws = TDECK_SPEAKER_LRCLK_PIN,
                      .dout = TDECK_SPEAKER_DATA_PIN,
                      .din = I2S_GPIO_UNUSED,
                      .invert_flags = { 0 } },
    };
    err = i2s_channel_init_std_mode( tx_channel, &cfg );
    if( err == ESP_OK )
        err = i2s_channel_enable( tx_channel );
    if( err != ESP_OK )
    {
        (void)i2s_del_channel( tx_channel );
        tx_channel = NULL;
        output_unlock();
        return err;
    }

    active_format = *format;
    opened = true;
    output_unlock();
    event_emit( EVENT_AUDIO_OUTPUT_STARTED, EVENT_SOURCE_SYSTEM, (int32_t)format->sample_rate_hz );
    return ESP_OK;
}

esp_err_t audio_output_write( const int16_t *samples, size_t sample_count, uint32_t timeout_ms )
{
    if( !samples || !sample_count )
        return ESP_ERR_INVALID_ARG;
    if( !output_lock() )
        return ESP_ERR_INVALID_STATE;
    if( !opened || !tx_channel )
    {
        output_unlock();
        return ESP_ERR_INVALID_STATE;
    }

    size_t bytes_written = 0;
    size_t bytes = sample_count * sizeof( *samples );
    esp_err_t err = i2s_channel_write( tx_channel, samples, bytes, &bytes_written, timeout_ms );
    output_unlock();
    return err == ESP_OK && bytes_written != bytes ? ESP_ERR_INVALID_SIZE : err;
}

void audio_output_close( void )
{
    if( !output_lock() )
        return;

    bool was_open = opened;
    if( tx_channel )
    {
        if( opened )
            (void)i2s_channel_disable( tx_channel );
        (void)i2s_del_channel( tx_channel );
    }
    tx_channel = NULL;
    opened = false;
    memset( &active_format, 0, sizeof( active_format ) );
    output_unlock();

    if( was_open )
        event_emit( EVENT_AUDIO_OUTPUT_STOPPED, EVENT_SOURCE_SYSTEM, 0 );
}

bool audio_output_is_open( void )
{
    if( !output_lock() )
        return false;
    bool result = opened;
    output_unlock();
    return result;
}
