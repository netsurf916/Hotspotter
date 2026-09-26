/**
    hotspotter.c : Hotspotter firmware entry point
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "app/hotspotter_ui.h"
#include "ota_boot.h"
#include "platform.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

void app_main( void )
{
    esp_err_t result = nvs_flash_init();
    if( ESP_ERR_NVS_NO_FREE_PAGES == result || ESP_ERR_NVS_NEW_VERSION_FOUND == result )
    {
        ESP_ERROR_CHECK( nvs_flash_erase() );
        result = nvs_flash_init();
    }
    ESP_ERROR_CHECK( result );

    ESP_ERROR_CHECK( platform_init() );
    ESP_ERROR_CHECK( hotspotter_ui_init() );

    /*
     * The initial platform baseline treats display/input/Wi-Fi bring-up as the
     * mandatory boot checks. As more required services are introduced, keep
     * OTA confirmation after those checks so rollback remains meaningful.
     */
    ESP_ERROR_CHECK( ota_boot_confirm_if_pending() );

    for( ;; )
    {
        platform_poll();
        hotspotter_ui_poll();

        vTaskDelay( pdMS_TO_TICKS( 10U ) );
    }
}
