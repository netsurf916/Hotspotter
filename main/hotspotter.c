/**
    hotspotter.c : Hotspotter firmware entry point
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "firmware_identity.h"
#include "serial_commands.h"
#include "services/control/serial_control.h"
#include "ui/lvgl_port.h"
#include "ui/ui_shell.h"
#include "ota_boot.h"
#include "platform.h"

#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

static const char *TAG = "hotspotter";

static void log_running_firmware( void )
{
    const hotspotter_firmware_identity_t *identity = firmware_identity();
    const esp_partition_t *running = esp_ota_get_running_partition();

    uint8_t digest[ HOTSPOTTER_FIRMWARE_SHA256_LENGTH ];
    size_t image_length = 0U;
    const esp_err_t result = firmware_running_image_sha256( digest, &image_length );
    if( ESP_OK != result )
    {
        ESP_LOGW( TAG,
                  "running firmware: version=%s partition=%s sha256 unavailable: %s",
                  identity->version,
                  NULL != running ? running->label : "unknown",
                  esp_err_to_name( result ) );
        return;
    }

    char sha256[ HOTSPOTTER_FIRMWARE_SHA256_HEX_LENGTH + 1U ];
    firmware_sha256_hex( digest, sha256 );
    ESP_LOGI( TAG,
              "running firmware: version=%s partition=%s bytes=%u sha256=%s",
              identity->version,
              NULL != running ? running->label : "unknown",
              (unsigned)image_length,
              sha256 );
}

void app_main( void )
{
    esp_err_t result = nvs_flash_init();
    if( ESP_ERR_NVS_NO_FREE_PAGES == result || ESP_ERR_NVS_NEW_VERSION_FOUND == result )
    {
        ESP_ERROR_CHECK( nvs_flash_erase() );
        result = nvs_flash_init();
    }
    ESP_ERROR_CHECK( result );

    log_running_firmware();

#if CONFIG_HOTSPOTTER_SERIAL_CONTROL
    /* First, so services can register their commands as they start. */
    if( ESP_OK == serial_control_init() )
        serial_commands_register();
#endif
    ESP_ERROR_CHECK( platform_init() );
    ESP_ERROR_CHECK( lvgl_port_init() );
    ESP_ERROR_CHECK( ui_shell_init() );

    /*
     * The initial platform baseline treats display/input/Wi-Fi bring-up as the
     * mandatory boot checks. As more required services are introduced, keep
     * OTA confirmation after those checks so rollback remains meaningful.
     */
    ESP_ERROR_CHECK( ota_boot_confirm_if_pending() );

    /*
     * The main loop runs the UI, the services and serial control. If it ever stalls (a lock
     * that is never released, a blocking driver call), the task watchdog prints a backtrace
     * and restarts the device rather than leaving it frozen. Long deliberate work on this task
     * (touch calibration, erasing the card) unsubscribes first.
     */
    (void)esp_task_wdt_add( NULL );
    for( ;; )
    {
        (void)esp_task_wdt_reset();
        platform_poll();
#if CONFIG_HOTSPOTTER_SERIAL_CONTROL
        serial_control_poll();
#endif
        ui_shell_poll();
        lvgl_port_poll();

        vTaskDelay( pdMS_TO_TICKS( 5U ) );
    }
}
