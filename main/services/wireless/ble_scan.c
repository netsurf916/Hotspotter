/**
    ble_scan.c : Hotspotter passive BLE observation service
    Description: Keeps RFScout's passive scanning semantics without surveillance-specific logic.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/
#include "ble_scan.h"
#include "host/ble_gap.h"
#include "host/ble_hs.h"
#include "host/ble_hs_id.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include <string.h>
#define AD_NAME_SHORT 0x08U
#define AD_NAME_COMPLETE 0x09U
#define AD_MANUFACTURER 0xFFU
static hotspotter_ble_observation_fn sink;
static uint8_t own_address_type;
static bool host_synced;
static bool scan_requested;
static bool scanning;
static void start_scan( void );
static void parse( const struct ble_gap_disc_desc *a_desc, hotspotter_ble_observation_t *a_out )
{
    memset( a_out, 0, sizeof( *a_out ) );
    for( size_t i = 0U; i < 6U; ++i )
        a_out->address[ i ] = a_desc->addr.val[ 5U - i ];
    a_out->address_type = a_desc->addr.type;
    a_out->rssi_dbm = a_desc->rssi;
    size_t offset = 0U;
    while( offset < a_desc->length_data )
    {
        uint8_t length = a_desc->data[ offset ];
        if( 0U == length || offset + 1U + length > a_desc->length_data )
            break;
        uint8_t type = a_desc->data[ offset + 1U ];
        const uint8_t *data = &a_desc->data[ offset + 2U ];
        size_t data_length = length - 1U;
        if( ( AD_NAME_SHORT == type || AD_NAME_COMPLETE == type ) && data_length > 0U )
        {
            if( data_length >= sizeof( a_out->name ) )
                data_length = sizeof( a_out->name ) - 1U;
            memcpy( a_out->name, data, data_length );
            a_out->name[ data_length ] = '\0';
            a_out->has_name = true;
        }
        else if( AD_MANUFACTURER == type && data_length >= 2U )
            a_out->company_id = (uint16_t)data[ 0 ] | ( (uint16_t)data[ 1 ] << 8U );
        offset += (size_t)length + 1U;
    }
}
static int gap_event( struct ble_gap_event *a_event, void *a_arg )
{
    (void)a_arg;
    if( BLE_GAP_EVENT_DISC == a_event->type && scan_requested )
    {
        hotspotter_ble_observation_t observation;
        parse( &a_event->disc, &observation );
        if( NULL != sink )
            sink( &observation );
    }
    else if( BLE_GAP_EVENT_DISC_COMPLETE == a_event->type )
    {
        scanning = false;
        start_scan();
    }
    return 0;
}
static void start_scan( void )
{
    if( !host_synced || !scan_requested || scanning )
        return;
    struct ble_gap_disc_params params = { .itvl = 0x0040,
                                          .window = 0x0040,
                                          .filter_policy = BLE_HCI_SCAN_FILT_NO_WL,
                                          .limited = 0,
                                          .passive = 1,
                                          .filter_duplicates = 0 };
    if( 0 == ble_gap_disc( own_address_type, BLE_HS_FOREVER, &params, gap_event, NULL ) )
        scanning = true;
}
static void on_sync( void )
{
    int result = ble_hs_util_ensure_addr( 0 );
    if( 0 == result )
        result = ble_hs_id_infer_auto( 0, &own_address_type );
    if( 0 == result )
    {
        host_synced = true;
        start_scan();
    }
}
static void host_task( void *a_arg )
{
    (void)a_arg;
    nimble_port_run();
    nimble_port_freertos_deinit();
}
esp_err_t ble_scan_init( hotspotter_ble_observation_fn a_callback )
{
    sink = a_callback;
    if( 0 != nimble_port_init() )
        return ESP_FAIL;
    ble_hs_cfg.sync_cb = on_sync;
    nimble_port_freertos_init( host_task );
    return ESP_OK;
}
esp_err_t ble_scan_start( void )
{
    scan_requested = true;
    start_scan();
    return ESP_OK;
}
esp_err_t ble_scan_stop( void )
{
    scan_requested = false;
    if( host_synced && scanning )
        (void)ble_gap_disc_cancel();
    scanning = false;
    return ESP_OK;
}
bool ble_scan_is_running( void )
{
    return scan_requested;
}
