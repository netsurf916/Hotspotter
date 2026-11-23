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

/** @brief True when the mounted card is the AES-256-CBC-ESSIV encrypted volume. */
bool storage_is_encrypted( void );

/** @brief Short description of the card state for the System view. */
const char *storage_status_text( void );

/**
 * @brief Erase the card and format it with a new data key.
 * @details Every file on the card is lost; open files become invalid. Settings and saved
 *          credentials in internal flash are kept.
 */
esp_err_t storage_erase_card( void );
