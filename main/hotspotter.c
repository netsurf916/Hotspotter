/**
    hotspotter.c : Hotspotter firmware entry point
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "app/hotspotter_ui.h"
#include "ota_boot.h"
#include "platform.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "hotspotter";

void app_main( void )
{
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

        hotspotter_ui_action_t action;
        if( hotspotter_ui_take_action( &action ) )
        {
            if( HOTSPOTTER_UI_ACTION_RECHARACTERIZE == action.type )
            {
                ESP_LOGI( TAG,
                          "recharacterization requested for %s (%02X:%02X:%02X:%02X:%02X:%02X)",
                          action.ap.ssid,
                          action.ap.bssid[ 0 ],
                          action.ap.bssid[ 1 ],
                          action.ap.bssid[ 2 ],
                          action.ap.bssid[ 3 ],
                          action.ap.bssid[ 4 ],
                          action.ap.bssid[ 5 ] );
                /*
                 * The characterization engine will consume this action once
                 * its command interface lands. UI code intentionally does not
                 * associate with the network directly.
                 */
            }
        }

        vTaskDelay( pdMS_TO_TICKS( 10U ) );
    }
}
