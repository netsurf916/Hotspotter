/**
    sd_crypt.h : Hotspotter encrypted SD volume
    Description: Mounts the SD card as an AES-256-CBC-ESSIV encrypted FAT volume beneath FatFs.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#ifndef _HOTSPOTTER_SD_CRYPT_H_
#define _HOTSPOTTER_SD_CRYPT_H_

#include "esp_err.h"
#include "sdmmc_cmd.h"

#include <stdbool.h>
#include <stddef.h>

/**
 * @brief Called once before a card without any volume header is formatted, while the card is
 *        still untouched. Used to carry a plaintext card's history across the conversion.
 */
typedef void ( *sd_crypt_format_hook_t )( sdmmc_card_t *a_card, void *a_context );

/**
 * @brief Verify the card header, format the card when the mount rule says so, and mount FAT.
 * @details The caller holds storage arbitration and owns @p a_card, already initialized with
 *          sdmmc_card_init(). The card is formatted only when both header copies were read and
 *          neither verifies with this device's key; read errors, timeouts and key-store failures
 *          return an error and leave the card untouched.
 * @param a_force_format Format even a card this device can verify (erase and re-key).
 * @param a_before_format Optional hook run before formatting a card that holds no header.
 * @param a_hook_context Passed to a_before_format.
 * @param a_formatted Set when this call erased and formatted the card; may be NULL.
 * @return ESP_OK when mounted; ESP_ERR_NOT_SUPPORTED for a header written by newer firmware or
 *         an unsupported card; another error for a failure that a later attempt may not repeat.
 */
esp_err_t sd_crypt_mount( sdmmc_card_t *a_card,
                          const char *a_base_path,
                          size_t a_max_files,
                          bool a_force_format,
                          sd_crypt_format_hook_t a_before_format,
                          void *a_hook_context,
                          bool *a_formatted );

/**
 * @brief Unmount FAT, unregister the volume and wipe its key and buffer.
 * @details The caller still owns the card and deinitializes its host afterwards.
 */
esp_err_t sd_crypt_unmount( const char *a_base_path );

#endif // _HOTSPOTTER_SD_CRYPT_H_
