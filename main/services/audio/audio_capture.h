#pragma once

#include "audio_output.h"
#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AUDIO_CAPTURE_SAMPLE_RATE 16000U
#define AUDIO_CAPTURE_CHANNELS 1U
#define AUDIO_CAPTURE_BITS_PER_SAMPLE 16U

esp_err_t audio_capture_init( void );
esp_err_t audio_capture_probe( void );
esp_err_t audio_capture_open( audio_format_t *format );
esp_err_t
audio_capture_read( void *buffer, size_t capacity, size_t *bytes_read, uint32_t timeout_ms );
void audio_capture_close( void );
bool audio_capture_is_open( void );
