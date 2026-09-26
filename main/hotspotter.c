/**
    hotspotter.c : Hotspotter firmware entry point
    Description: Establishes the initial ESP-IDF/OTA baseline before product services are added.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "ota_boot.h"

#include "esp_log.h"

static const char *TAG = "hotspotter";

void app_main( void )
{
    ESP_LOGI( TAG, "Hotspotter startup" );

    /*
     * This minimal baseline has no mandatory product services yet. As hardware
     * bring-up is implemented, move OTA confirmation after the mandatory
     * startup checks so ESP-IDF rollback remains meaningful.
     */
    const esp_err_t ota_result = ota_boot_confirm_if_pending();
    if( ESP_OK != ota_result )
    {
        ESP_LOGE( TAG, "OTA boot confirmation failed: %s", esp_err_to_name( ota_result ) );
    }
}
