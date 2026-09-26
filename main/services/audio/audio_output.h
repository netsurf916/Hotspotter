#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct
{
    uint32_t sample_rate_hz;
    uint8_t channels;
    uint8_t bits_per_sample;
} audio_format_t;

esp_err_t audio_output_init( void );
bool audio_output_available( void );
/* Acquire the speaker exclusively. Returns ESP_ERR_INVALID_STATE while another owner is active. */
esp_err_t audio_output_open( const audio_format_t *format );
esp_err_t audio_output_write( const int16_t *samples, size_t sample_count, uint32_t timeout_ms );
void audio_output_close( void );
bool audio_output_is_open( void );
