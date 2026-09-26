/**
    platform.c : Hotspotter T-Deck platform bring-up
    Description: CaMo-derived board/service bring-up tailored to Hotspotter.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/
#include "platform.h"
#include "bsp/bsp.h"
#include "bsp/i2c.h"
#include "bsp/spi.h"
#include "services/characterization/characterization_service.h"
#include "services/connectivity/connectivity_service.h"
#include "services/display/display.h"
#include "services/gps/gps.h"
#include "services/input/gesture.h"
#include "services/input/input.h"
#include "services/input/touch.h"
#include "services/power/battery.h"
#include "services/profile/profile_service.h"
#include "services/storage/persistent_store.h"
#include "services/storage/storage.h"
#include "services/time/time_service.h"
#include "services/update/update_service.h"
#include "services/wireless/ble_scan.h"
#include "services/wireless/wifi_service.h"
#include "esp_log.h"

static const char *TAG = "platform";

static void optional_service( const char *a_name, esp_err_t a_result )
{
    if( ESP_OK != a_result )
        ESP_LOGW( TAG, "%s unavailable: %s", a_name, esp_err_to_name( a_result ) );
}

esp_err_t platform_init( void )
{
    ESP_ERROR_CHECK( bsp_init() );
    ESP_ERROR_CHECK( persistent_store_init() );
    ESP_ERROR_CHECK( profile_service_init() );
    optional_service( "time", time_service_init() );
    ESP_ERROR_CHECK( bsp_i2c_init() );
    ESP_ERROR_CHECK( bsp_spi_init() );
    ESP_ERROR_CHECK( display_init() );
    optional_service( "input", input_init() );

    esp_err_t touch_result = touch_init();
    optional_service( "touch", touch_result );
    if( ESP_OK == touch_result )
    {
        if( !touch_calibration_valid() )
            optional_service( "touch calibration", touch_calibrate_if_needed() );
        optional_service( "gesture", gesture_init() );
    }

    optional_service( "battery", battery_init() );
    optional_service( "GPS", gps_init() );
    optional_service( "storage", storage_init() );
    ESP_ERROR_CHECK( wifi_service_init() );
    ESP_ERROR_CHECK( characterization_service_init() );
    ESP_ERROR_CHECK( connectivity_service_init() );
    ESP_ERROR_CHECK( update_service_init() );
    optional_service( "BLE", ble_scan_init( NULL ) );
    return ESP_OK;
}

void platform_poll( void )
{
    input_poll();
    gesture_poll();
    gps_poll();
    battery_poll();
    storage_poll( true );
    characterization_service_poll();
    connectivity_service_poll();
    update_service_poll();
}
