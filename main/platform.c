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
#include "services/capture/capture_service.h"
#include "services/characterization/characterization_service.h"
#include "services/characterization/sightings.h"
#include "services/connectivity/connectivity_service.h"
#include "services/display/display.h"
#include "services/display/display_idle.h"
#include "services/gps/gps.h"
#include "services/home/home_service.h"
#include "services/input/gesture.h"
#include "services/input/input.h"
#include "services/input/touch.h"
#include "services/location/breadcrumbs.h"
#include "services/lora/lora_service.h"
#include "services/memory/memory.h"
#include "services/power/battery.h"
#include "services/profile/profile_service.h"
#include "services/storage/log_writer.h"
#include "services/storage/persistent_store.h"
#include "services/storage/storage.h"
#include "services/time/time_service.h"
#include "services/update/update_service.h"
#include "services/upload/upload_service.h"
#include "services/wireless/wifi_service.h"
#include "core/event.h"
#include "esp_log.h"

static const char *TAG = "platform";

static bool event_is_logworthy( event_type_t a_type )
{
    switch( a_type )
    {
        case EVENT_STORAGE_MOUNTED:
        case EVENT_STORAGE_LOST:
        case EVENT_INTERNAL_STORAGE_MOUNTED:
        case EVENT_INTERNAL_STORAGE_FORMATTED:
        case EVENT_INTERNAL_STORAGE_MOUNT_FAILED:
        case EVENT_GPS_AVAILABLE:
        case EVENT_GPS_FIX_ACQUIRED:
        case EVENT_GPS_FIX_LOST:
        case EVENT_BATTERY_CHANGED:
        case EVENT_NETWORK_CONNECTED:
        case EVENT_NETWORK_DISCONNECTED:
        case EVENT_NOTIFICATION:
        case EVENT_WARNING:
        case EVENT_ERROR:
            return true;
        default:
            return false;
    }
}

static void log_platform_event( const event_t *a_event, void *a_context )
{
    (void)a_context;
    if( NULL == a_event || !event_is_logworthy( a_event->type ) || !log_writer_is_active() )
        return;

    log_record_t record;
    if( !log_begin( &record, "event" ) )
        return;

    (void)log_str( &record, "event", event_type_name( a_event->type ) );
    (void)log_str( &record, "source", event_source_name( a_event->source ) );
    (void)log_int( &record, "value", a_event->value );
    if( 0 != a_event->value2 )
        (void)log_int( &record, "value2", a_event->value2 );
    if( 0 != a_event->value3 )
        (void)log_int( &record, "value3", a_event->value3 );
    (void)log_end( &record );
}

static void optional_service( const char *a_name, esp_err_t a_result )
{
    if( ESP_OK != a_result )
        ESP_LOGW( TAG, "%s unavailable: %s", a_name, esp_err_to_name( a_result ) );
}

esp_err_t platform_init( void )
{
    ESP_ERROR_CHECK( bsp_init() );
    ESP_ERROR_CHECK( memory_init() );
    ESP_ERROR_CHECK( persistent_store_init() );
    ESP_ERROR_CHECK( profile_service_init() );
    optional_service( "time", time_service_init() );
    ESP_ERROR_CHECK( bsp_i2c_init() );
    ESP_ERROR_CHECK( bsp_spi_init() );
    ESP_ERROR_CHECK( display_init() );
    optional_service( "display idle", display_idle_init() );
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
    if( storage_is_available() )
        optional_service( "logging", log_writer_init() );
    (void)event_subscribe( log_platform_event, NULL );
    ESP_ERROR_CHECK( wifi_service_init() );
    ESP_ERROR_CHECK( characterization_service_init() );
    ESP_ERROR_CHECK( connectivity_service_init() );
    ESP_ERROR_CHECK( update_service_init() );
    optional_service( "sightings", sightings_init() );
    optional_service( "breadcrumbs", breadcrumbs_init() );
    optional_service( "capture", capture_service_init() );
    optional_service( "LoRa", lora_service_init() );
    wifi_service_set_frame_sink( capture_service_frame );
    optional_service( "upload", upload_service_init() );
    optional_service( "home", home_service_init() );
    return ESP_OK;
}

void platform_poll( void )
{
    input_poll();
    gesture_poll();
    display_idle_poll();
    display_poll();
    gps_poll();
    battery_poll();
    storage_poll( true );
    if( storage_is_available() && !log_writer_is_active() && !log_writer_has_error() )
        optional_service( "logging", log_writer_init() );
    characterization_service_poll();
    connectivity_service_poll();
    update_service_poll();
    sightings_poll();
    breadcrumbs_poll();
    capture_service_poll();
    lora_service_poll();
    home_service_poll();
    upload_service_poll();
}
