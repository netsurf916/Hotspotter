#include "battery.h"

#include "bsp/tdeck.h"
#include "core/event.h"
#include "driver/gpio.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_timer.h"
#include <stddef.h>
#include <string.h>

#define BATTERY_POLL_INTERVAL_US 1000000LL
#define BATTERY_ADC_ATTEN ADC_ATTEN_DB_12
#define BATTERY_FILTER_NUMERATOR 3U
#define BATTERY_FILTER_DENOMINATOR 4U

typedef struct
{
    uint16_t mv;
    uint8_t percent;
} soc_point_t;
static const soc_point_t curve[] = { { 3300, 0 },
                                     { 3500, 5 },
                                     { 3600, 12 },
                                     { 3700, 30 },
                                     { 3800, 50 },
                                     { 3900, 65 },
                                     { 4000, 80 },
                                     { 4100, 90 },
                                     { 4200, 100 } };

static adc_oneshot_unit_handle_t adc_unit;
static adc_cali_handle_t calibration;
static adc_channel_t channel;
static battery_status_t cached;
static uint32_t filtered_mv;
static bool have_filter;
static int64_t last_poll_us;

static uint8_t estimate_soc( uint16_t mv )
{
    const size_t count = sizeof( curve ) / sizeof( curve[ 0 ] );
    if( mv <= curve[ 0 ].mv )
        return curve[ 0 ].percent;
    if( mv >= curve[ count - 1 ].mv )
        return curve[ count - 1 ].percent;
    for( size_t i = 1; i < count; ++i )
        if( mv <= curve[ i ].mv )
        {
            uint32_t span = curve[ i ].mv - curve[ i - 1 ].mv;
            uint32_t offset = mv - curve[ i - 1 ].mv;
            return (uint8_t)( curve[ i - 1 ].percent +
                              offset * ( curve[ i ].percent - curve[ i - 1 ].percent ) / span );
        }
    return 0;
}

esp_err_t battery_init( void )
{
    adc_unit_t unit_id;
    esp_err_t err = adc_oneshot_io_to_channel( TDECK_BATTERY_ADC_PIN, &unit_id, &channel );
    if( err != ESP_OK )
        return err;
    adc_oneshot_unit_init_cfg_t unit_cfg = { .unit_id = unit_id };
    if( ( err = adc_oneshot_new_unit( &unit_cfg, &adc_unit ) ) != ESP_OK )
        return err;
    adc_oneshot_chan_cfg_t chan_cfg = { .atten = BATTERY_ADC_ATTEN,
                                        .bitwidth = ADC_BITWIDTH_DEFAULT };
    if( ( err = adc_oneshot_config_channel( adc_unit, channel, &chan_cfg ) ) != ESP_OK )
        return err;
    adc_cali_curve_fitting_config_t cal_cfg = { .unit_id = unit_id,
                                                .chan = channel,
                                                .atten = BATTERY_ADC_ATTEN,
                                                .bitwidth = ADC_BITWIDTH_DEFAULT };
    if( ( err = adc_cali_create_scheme_curve_fitting( &cal_cfg, &calibration ) ) != ESP_OK )
        return err;
    memset( &cached, 0, sizeof( cached ) );
    battery_refresh();
    return ESP_OK;
}

void battery_refresh( void )
{
    if( !adc_unit || !calibration )
        return;
    int raw = 0, measured_mv = 0;
    battery_status_t next = cached;
    next.fresh = false;
    if( adc_oneshot_read( adc_unit, channel, &raw ) != ESP_OK ||
        adc_cali_raw_to_voltage( calibration, raw, &measured_mv ) != ESP_OK || measured_mv < 0 )
    {
        cached = next;
        return;
    }
    uint32_t mv =
        (uint32_t)measured_mv * TDECK_BATTERY_DIVIDER_NUMERATOR / TDECK_BATTERY_DIVIDER_DENOMINATOR;
    filtered_mv = have_filter
                      ? ( filtered_mv * BATTERY_FILTER_NUMERATOR + mv ) / BATTERY_FILTER_DENOMINATOR
                      : mv;
    have_filter = true;
    next.voltage_mv = (uint16_t)( filtered_mv > UINT16_MAX ? UINT16_MAX : filtered_mv );
    next.percentage = estimate_soc( next.voltage_mv );
    next.available = true;
    next.fresh = true;

    const bool changed = !cached.available || next.percentage != cached.percentage ||
                         ( next.voltage_mv > cached.voltage_mv
                               ? next.voltage_mv - cached.voltage_mv
                               : cached.voltage_mv - next.voltage_mv ) >= 50U;
    cached = next;
    if( changed )
        event_emit_values( EVENT_BATTERY_CHANGED,
                           EVENT_SOURCE_BATTERY,
                           (int32_t)next.percentage,
                           (int32_t)next.voltage_mv,
                           0 );

    last_poll_us = esp_timer_get_time();
}

void battery_poll( void )
{
    int64_t now = esp_timer_get_time();
    if( !last_poll_us || now - last_poll_us >= BATTERY_POLL_INTERVAL_US )
        battery_refresh();
}

bool battery_get_status( battery_status_t *status )
{
    if( !status )
        return false;
    *status = cached;
    return cached.available;
}
