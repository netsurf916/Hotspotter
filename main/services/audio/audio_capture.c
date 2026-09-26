#include "audio_capture.h"

#include "bsp/i2c.h"
#include "bsp/tdeck.h"
#include "core/event.h"
#include "services/input/input.h"
#include "driver/i2s_tdm.h"
#include "esp_codec_dev_defaults.h"
#include "es7210_adc.h"
#include <stdbool.h>

#define ES7210_INPUT_GAIN_DB 6.0f
#define ES7210_INPUT_MIC_SELECTION                                                                 \
    ( ES7210_SEL_MIC1 | ES7210_SEL_MIC2 | ES7210_SEL_MIC3 | ES7210_SEL_MIC4 )
#define ES7210_INPUT_I2C_ADDRESS_7BIT ( ES7210_CODEC_DEFAULT_ADDR >> 1U )
#define ES7210_TDM_SLOTS 4U
#define ES7210_RAW_FRAMES 512U

static i2s_chan_handle_t rx_channel;
static const audio_codec_ctrl_if_t *ctrl_if;
static const audio_codec_if_t *codec_if;
static bool codec_enabled;
static int16_t raw_frames[ ES7210_RAW_FRAMES * ES7210_TDM_SLOTS ];

esp_err_t audio_capture_init( void )
{
    return bsp_i2c_init();
}
esp_err_t audio_capture_probe( void )
{
    return audio_capture_is_open() ? ESP_ERR_INVALID_STATE
                                   : bsp_i2c_probe( ES7210_INPUT_I2C_ADDRESS_7BIT );
}

static void release_codec( void )
{
    codec_enabled = false;
    if( codec_if )
    {
        (void)audio_codec_delete_codec_if( codec_if );
        codec_if = NULL;
    }
    if( ctrl_if )
    {
        (void)audio_codec_delete_ctrl_if( ctrl_if );
        ctrl_if = NULL;
    }
}

void audio_capture_close( void )
{
    release_codec();
    if( rx_channel )
    {
        (void)i2s_channel_disable( rx_channel );
        (void)i2s_del_channel( rx_channel );
        rx_channel = NULL;
    }
    input_primary_select_resume();
    event_emit( EVENT_AUDIO_CAPTURE_STOPPED, EVENT_SOURCE_SYSTEM, 0 );
}

esp_err_t audio_capture_open( audio_format_t *format )
{
    if( audio_capture_is_open() )
        return ESP_ERR_INVALID_STATE;
    esp_err_t err = audio_capture_probe();
    if( err != ESP_OK )
        return err;
    i2c_master_bus_handle_t bus = bsp_i2c_handle();
    if( !bus )
        return ESP_FAIL;
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG( I2S_NUM_0, I2S_ROLE_MASTER );
    if( ( err = i2s_new_channel( &chan_cfg, NULL, &rx_channel ) ) != ESP_OK )
    {
        rx_channel = NULL;
        return err;
    }
    i2s_tdm_config_t i2s_cfg = {
        .clk_cfg = I2S_TDM_CLK_DEFAULT_CONFIG( AUDIO_CAPTURE_SAMPLE_RATE ),
        .slot_cfg = I2S_TDM_PHILIPS_SLOT_DEFAULT_CONFIG( I2S_DATA_BIT_WIDTH_16BIT,
                                                         I2S_SLOT_MODE_STEREO,
                                                         I2S_TDM_SLOT0 | I2S_TDM_SLOT1 |
                                                             I2S_TDM_SLOT2 | I2S_TDM_SLOT3 ),
        .gpio_cfg = { .mclk = TDECK_ES7210_MCLK_PIN,
                      .bclk = TDECK_ES7210_SCLK_PIN,
                      .ws = TDECK_ES7210_LRCLK_PIN,
                      .dout = I2S_GPIO_UNUSED,
                      .din = TDECK_ES7210_DATA_PIN,
                      .invert_flags = { 0 } },
    };
    i2s_cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    i2s_cfg.slot_cfg.total_slot = ES7210_TDM_SLOTS;
    if( ( err = i2s_channel_init_tdm_mode( rx_channel, &i2s_cfg ) ) != ESP_OK )
    {
        audio_capture_close();
        return err;
    }
    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = I2C_NUM_0, .addr = ES7210_CODEC_DEFAULT_ADDR, .bus_handle = bus };
    ctrl_if = audio_codec_new_i2c_ctrl( &i2c_cfg );
    if( !ctrl_if )
    {
        audio_capture_close();
        return ESP_FAIL;
    }
    input_primary_select_suspend();
    es7210_codec_cfg_t codec_cfg = { .ctrl_if = ctrl_if,
                                     .master_mode = false,
                                     .mic_selected = ES7210_INPUT_MIC_SELECTION,
                                     .mclk_src = ES7210_MCLK_FROM_PAD,
                                     .mclk_div = I2S_MCLK_MULTIPLE_256 };
    codec_if = es7210_codec_new( &codec_cfg );
    if( !codec_if || !codec_if->set_fs || !codec_if->set_mic_gain || !codec_if->enable )
    {
        audio_capture_close();
        return ESP_ERR_NOT_SUPPORTED;
    }
    esp_codec_dev_sample_info_t sample = { .bits_per_sample = 16,
                                           .channel = ES7210_TDM_SLOTS,
                                           .channel_mask = 0,
                                           .sample_rate = AUDIO_CAPTURE_SAMPLE_RATE };
    if( codec_if->set_fs( codec_if, &sample ) != ESP_CODEC_DEV_OK ||
        codec_if->set_mic_gain( codec_if, ES7210_INPUT_GAIN_DB ) != ESP_CODEC_DEV_OK )
    {
        audio_capture_close();
        return ESP_FAIL;
    }
    if( ( err = i2s_channel_enable( rx_channel ) ) != ESP_OK ||
        codec_if->enable( codec_if, true ) != ESP_CODEC_DEV_OK )
    {
        audio_capture_close();
        return ESP_FAIL;
    }
    codec_enabled = true;
    if( format )
        *format = ( audio_format_t ){ AUDIO_CAPTURE_SAMPLE_RATE, 1, 16 };
    event_emit( EVENT_AUDIO_CAPTURE_STARTED, EVENT_SOURCE_SYSTEM, AUDIO_CAPTURE_SAMPLE_RATE );
    return ESP_OK;
}

esp_err_t
audio_capture_read( void *buffer, size_t capacity, size_t *bytes_read, uint32_t timeout_ms )
{
    if( !buffer || !bytes_read || capacity < sizeof( int16_t ) )
        return ESP_ERR_INVALID_ARG;
    *bytes_read = 0;
    if( !rx_channel || !codec_enabled )
        return ESP_ERR_INVALID_STATE;
    int16_t *out = (int16_t *)buffer;
    size_t wanted = capacity / sizeof( int16_t ), done = 0;
    while( done < wanted )
    {
        size_t frames = wanted - done;
        if( frames > ES7210_RAW_FRAMES )
            frames = ES7210_RAW_FRAMES;
        size_t raw_bytes = 0, raw_capacity = frames * ES7210_TDM_SLOTS * sizeof( int16_t );
        esp_err_t err =
            i2s_channel_read( rx_channel, raw_frames, raw_capacity, &raw_bytes, timeout_ms );
        if( err != ESP_OK )
            return err;
        size_t complete = ( raw_bytes / sizeof( int16_t ) ) / ES7210_TDM_SLOTS;
        if( !complete )
            break;
        for( size_t i = 0; i < complete; ++i )
            out[ done++ ] = raw_frames[ i * ES7210_TDM_SLOTS ];
        if( raw_bytes < raw_capacity )
            break;
    }
    *bytes_read = done * sizeof( int16_t );
    return ESP_OK;
}

bool audio_capture_is_open( void )
{
    return rx_channel || codec_if || ctrl_if;
}
