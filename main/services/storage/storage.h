#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

#define STORAGE_MOUNT_POINT "/sdcard"
#define STORAGE_LOG_DIRECTORY "/sdcard/logs"

esp_err_t storage_init( void );
esp_err_t storage_ensure_available( void );
bool storage_is_available( void );
esp_err_t storage_probe_card( void );
void storage_poll( bool allow_recovery );
esp_err_t storage_get_capacity( uint64_t *total_bytes, uint64_t *free_bytes );
