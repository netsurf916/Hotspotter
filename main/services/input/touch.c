#include "touch.h"

#include "bsp/i2c.h"
#include "bsp/tdeck.h"
#include "services/storage/persistent_store.h"
#include "services/display/display.h"
#include "ui/text.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>

#define GT911_ADDRESS_PRIMARY 0x5DU
#define GT911_ADDRESS_SECONDARY 0x14U
#define GT911_REG_STATUS 0x814EU
#define GT911_REG_POINT1 0x814FU
#define GT911_STATUS_READY 0x80U
#define GT911_STATUS_COUNT_MASK 0x0FU

#define TOUCH_CALIBRATION_KEY "touch/calibration"
#define TOUCH_CALIBRATION_BACKUP_KEY "touch/calibration_backup"
#define TOUCH_CALIBRATION_MAGIC 0x5443414CU
#define TOUCH_CALIBRATION_VERSION 2U
#define TOUCH_CALIBRATION_POINTS 5U
#define TOUCH_CALIBRATION_INSET 20U
#define TOUCH_CALIBRATION_X_MIN TOUCH_CALIBRATION_INSET
#define TOUCH_CALIBRATION_X_MAX ( DISPLAY_WIDTH - TOUCH_CALIBRATION_INSET - 1U )
#define TOUCH_CALIBRATION_Y_MIN ( TOUCH_CALIBRATION_INSET + 28U )
#define TOUCH_CALIBRATION_Y_MAX ( DISPLAY_HEIGHT - TOUCH_CALIBRATION_INSET - 1U )

#define COLOR_BACKGROUND 0x0000U
#define COLOR_TEXT 0xFFFFU
#define COLOR_TARGET 0x07E0U
#define COLOR_ERROR 0xF800U

static const char *TAG = "touch";
static i2c_master_dev_handle_t gt911;
static bool available;
static touch_sample_t latest;

typedef struct
{
    uint32_t magic;
    uint16_t version;
    uint16_t display_width;
    uint16_t display_height;
    uint16_t x_min;
    uint16_t x_max;
    uint16_t y_min;
    uint16_t y_max;
} touch_calibration_t;

typedef struct
{
    uint16_t x;
    uint16_t y;
} calibration_point_t;

static touch_calibration_t calibration;
static bool calibration_valid;

static esp_err_t read_register( uint16_t reg, uint8_t *data, size_t length )
{
    uint8_t address[ 2 ] = { (uint8_t)( reg >> 8U ), (uint8_t)reg };
    return bsp_i2c_transmit_receive( gt911, address, sizeof( address ), data, length );
}

static esp_err_t clear_status( void )
{
    uint8_t data[ 3 ] = { (uint8_t)( GT911_REG_STATUS >> 8U ), (uint8_t)GT911_REG_STATUS, 0U };
    return bsp_i2c_transmit( gt911, data, sizeof( data ) );
}

static void reference_coordinates( uint16_t raw_x,
                                   uint16_t raw_y,
                                   uint16_t *reference_x,
                                   uint16_t *reference_y )
{
    uint16_t x = raw_y;
    uint16_t y = raw_x < TDECK_DISPLAY_NATIVE_WIDTH
                     ? (uint16_t)( TDECK_DISPLAY_NATIVE_WIDTH - 1U - raw_x )
                     : 0U;
    if( x >= DISPLAY_WIDTH )
        x = DISPLAY_WIDTH - 1U;
    if( y >= DISPLAY_HEIGHT )
        y = DISPLAY_HEIGHT - 1U;
    *reference_x = x;
    *reference_y = y;
}

static uint16_t normalize_axis( uint16_t value,
                                uint16_t measured_min,
                                uint16_t measured_max,
                                uint16_t target_min,
                                uint16_t target_max,
                                uint16_t extent )
{
    if( measured_max <= measured_min || target_max <= target_min )
        return 0U;

    int32_t measured_span = (int32_t)measured_max - measured_min;
    int32_t target_span = (int32_t)target_max - target_min;
    int32_t mapped =
        (int32_t)target_min + ( ( (int32_t)value - measured_min ) * target_span ) / measured_span;
    if( mapped <= 0 )
        return 0U;
    if( mapped >= extent - 1U )
        return extent - 1U;
    return (uint16_t)mapped;
}

static bool calibration_compatible( const touch_calibration_t *record )
{
    return record && record->magic == TOUCH_CALIBRATION_MAGIC &&
           record->version == TOUCH_CALIBRATION_VERSION && record->display_width == DISPLAY_WIDTH &&
           record->display_height == DISPLAY_HEIGHT && record->x_max > record->x_min &&
           record->y_max > record->y_min &&
           (uint32_t)( record->x_max - record->x_min ) >= DISPLAY_WIDTH / 2U &&
           (uint32_t)( record->y_max - record->y_min ) >= DISPLAY_HEIGHT / 2U;
}

static esp_err_t read_calibration_key( const char *a_key, touch_calibration_t *a_record )
{
    if( NULL == a_key || NULL == a_record )
        return ESP_ERR_INVALID_ARG;

    size_t length = 0U;
    esp_err_t err = system_store_read( a_key, a_record, sizeof( *a_record ), &length );
    if( err != ESP_OK )
        return err;
    if( length != sizeof( *a_record ) || !calibration_compatible( a_record ) )
        return ESP_ERR_INVALID_RESPONSE;
    return ESP_OK;
}

static esp_err_t read_calibration( touch_calibration_t *a_record )
{
    return read_calibration_key( TOUCH_CALIBRATION_KEY, a_record );
}

static bool calibration_records_equal( const touch_calibration_t *a_left,
                                       const touch_calibration_t *a_right )
{
    return NULL != a_left && NULL != a_right && 0 == memcmp( a_left, a_right, sizeof( *a_left ) );
}

static esp_err_t write_and_verify_calibration( const char *a_key,
                                               const touch_calibration_t *a_record )
{
    esp_err_t err = system_store_write( a_key, a_record, sizeof( *a_record ) );
    if( ESP_OK != err )
        return err;

    touch_calibration_t stored;
    err = read_calibration_key( a_key, &stored );
    if( ESP_OK != err )
        return err;
    return calibration_records_equal( a_record, &stored ) ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

static void load_calibration( void )
{
    calibration_valid = false;
    memset( &calibration, 0, sizeof( calibration ) );

    touch_calibration_t record;
    esp_err_t err = read_calibration( &record );
    if( ESP_OK == err )
    {
        calibration = record;
        calibration_valid = true;
        (void)system_store_remove( TOUCH_CALIBRATION_BACKUP_KEY );
        ESP_LOGI( TAG,
                  "loaded calibration x=%u..%u y=%u..%u",
                  (unsigned)record.x_min,
                  (unsigned)record.x_max,
                  (unsigned)record.y_min,
                  (unsigned)record.y_max );
        return;
    }

    if( ESP_ERR_NOT_FOUND != err )
        ESP_LOGW( TAG, "stored calibration unavailable: %s", esp_err_to_name( err ) );

    touch_calibration_t backup;
    const esp_err_t backup_err = read_calibration_key( TOUCH_CALIBRATION_BACKUP_KEY, &backup );
    if( ESP_OK != backup_err )
        return;

    calibration = backup;
    calibration_valid = true;
    ESP_LOGW( TAG, "recovering calibration from backup" );

    const esp_err_t restore_err = write_and_verify_calibration( TOUCH_CALIBRATION_KEY, &backup );
    if( ESP_OK == restore_err )
        (void)system_store_remove( TOUCH_CALIBRATION_BACKUP_KEY );
    else
        ESP_LOGW( TAG, "failed to restore calibration backup: %s", esp_err_to_name( restore_err ) );
}

static esp_err_t persist_calibration( const touch_calibration_t *a_candidate )
{
    touch_calibration_t previous;
    const esp_err_t previous_err = read_calibration( &previous );
    bool have_previous = ESP_OK == previous_err;
    if( !have_previous && calibration_valid )
    {
        previous = calibration;
        have_previous = true;
    }

    if( have_previous )
    {
        esp_err_t err = write_and_verify_calibration( TOUCH_CALIBRATION_BACKUP_KEY, &previous );
        if( ESP_OK != err )
        {
            ESP_LOGW( TAG, "failed to preserve calibration backup: %s", esp_err_to_name( err ) );
            return err;
        }
    }
    else
        (void)system_store_remove( TOUCH_CALIBRATION_BACKUP_KEY );

    esp_err_t err = write_and_verify_calibration( TOUCH_CALIBRATION_KEY, a_candidate );
    if( ESP_OK == err )
    {
        (void)system_store_remove( TOUCH_CALIBRATION_BACKUP_KEY );
        return ESP_OK;
    }

    ESP_LOGW( TAG, "failed to persist verified calibration: %s", esp_err_to_name( err ) );
    if( have_previous )
    {
        const esp_err_t restore_err =
            write_and_verify_calibration( TOUCH_CALIBRATION_KEY, &previous );
        if( ESP_OK == restore_err )
            (void)system_store_remove( TOUCH_CALIBRATION_BACKUP_KEY );
        else
            ESP_LOGW(
                TAG, "failed to restore previous calibration: %s", esp_err_to_name( restore_err ) );
    }
    else
        (void)system_store_remove( TOUCH_CALIBRATION_KEY );

    return err;
}

static void map_sample( touch_sample_t *sample )
{
    uint16_t reference_x;
    uint16_t reference_y;
    reference_coordinates( sample->raw_x, sample->raw_y, &reference_x, &reference_y );
    if( calibration_valid )
    {
        sample->x = normalize_axis( reference_x,
                                    calibration.x_min,
                                    calibration.x_max,
                                    TOUCH_CALIBRATION_X_MIN,
                                    TOUCH_CALIBRATION_X_MAX,
                                    DISPLAY_WIDTH );
        sample->y = normalize_axis( reference_y,
                                    calibration.y_min,
                                    calibration.y_max,
                                    TOUCH_CALIBRATION_Y_MIN,
                                    TOUCH_CALIBRATION_Y_MAX,
                                    DISPLAY_HEIGHT );
    }
    else
    {
        sample->x = reference_x;
        sample->y = reference_y;
    }
}

esp_err_t touch_init( void )
{
    if( available )
        return ESP_OK;
    uint16_t address = GT911_ADDRESS_PRIMARY;
    esp_err_t err = bsp_i2c_probe( address );
    if( err != ESP_OK )
    {
        address = GT911_ADDRESS_SECONDARY;
        err = bsp_i2c_probe( address );
    }
    if( err != ESP_OK )
        return ESP_ERR_NOT_FOUND;
    if( ( err = bsp_i2c_add_device( address, &gt911 ) ) != ESP_OK )
        return err;
    memset( &latest, 0, sizeof( latest ) );
    available = true;
    load_calibration();
    return ESP_OK;
}

bool touch_poll( void )
{
    if( !available )
        return false;
    uint8_t status = 0;
    if( read_register( GT911_REG_STATUS, &status, 1 ) != ESP_OK )
        return false;
    if( !( status & GT911_STATUS_READY ) )
        return false;
    uint8_t count = status & GT911_STATUS_COUNT_MASK;
    touch_sample_t next = latest;
    next.point_count = count;
    next.pressed = count > 0;
    if( count )
    {
        uint8_t point[ 8 ] = { 0 };
        if( read_register( GT911_REG_POINT1, point, sizeof( point ) ) == ESP_OK )
        {
            next.raw_x = (uint16_t)point[ 1 ] | ( (uint16_t)point[ 2 ] << 8U );
            next.raw_y = (uint16_t)point[ 3 ] | ( (uint16_t)point[ 4 ] << 8U );
            map_sample( &next );
        }
    }
    (void)clear_status();
    bool changed = memcmp( &next, &latest, sizeof( next ) - sizeof( next.sequence ) ) != 0;
    if( changed )
    {
        next.sequence = latest.sequence + 1U;
        latest = next;
    }
    return changed;
}

static void draw_target( unsigned step )
{
    static const uint16_t x[ TOUCH_CALIBRATION_POINTS ] = {
        TOUCH_CALIBRATION_X_MIN,
        TOUCH_CALIBRATION_X_MAX,
        TOUCH_CALIBRATION_X_MIN,
        TOUCH_CALIBRATION_X_MAX,
        DISPLAY_WIDTH / 2U,
    };
    static const uint16_t y[ TOUCH_CALIBRATION_POINTS ] = {
        TOUCH_CALIBRATION_Y_MIN,
        TOUCH_CALIBRATION_Y_MIN,
        TOUCH_CALIBRATION_Y_MAX,
        TOUCH_CALIBRATION_Y_MAX,
        DISPLAY_HEIGHT / 2U,
    };
    char progress[ 24 ];
    snprintf(
        progress, sizeof( progress ), "Touch target %u/%u", step + 1U, TOUCH_CALIBRATION_POINTS );
    display_clear( COLOR_BACKGROUND );
    ui_draw_text( 64, 8, "TOUCH CALIBRATION", COLOR_TEXT, 1U );
    ui_draw_text( 72, 22, progress, COLOR_TEXT, 1U );
    display_fill_rect( x[ step ] - 8, y[ step ] - 1, 17, 3, COLOR_TARGET );
    display_fill_rect( x[ step ] - 1, y[ step ] - 8, 3, 17, COLOR_TARGET );
    (void)display_present();
}

static void draw_retry( void )
{
    display_clear( COLOR_BACKGROUND );
    ui_draw_text( 68, 92, "CALIBRATION INVALID", COLOR_ERROR, 1U );
    ui_draw_text( 62, 112, "RETRYING TOUCH POINTS", COLOR_TEXT, 1U );
    (void)display_present();
    vTaskDelay( pdMS_TO_TICKS( 750U ) );
}

static bool capture_point( calibration_point_t *point )
{
    bool pressed = false;
    for( ;; )
    {
        (void)touch_poll();
        touch_sample_t sample;
        if( touch_sample_get( &sample ) )
        {
            if( sample.pressed && !pressed )
            {
                pressed = true;
                reference_coordinates( sample.raw_x, sample.raw_y, &point->x, &point->y );
                ESP_LOGI( TAG,
                          "calibration capture raw=(%u,%u) reference=(%u,%u)",
                          (unsigned)sample.raw_x,
                          (unsigned)sample.raw_y,
                          (unsigned)point->x,
                          (unsigned)point->y );
            }
            else if( !sample.pressed && pressed )
                return true;
        }
        vTaskDelay( pdMS_TO_TICKS( 10U ) );
    }
}

static void wait_for_release( void )
{
    for( ;; )
    {
        (void)touch_poll();
        touch_sample_t sample;
        if( !touch_sample_get( &sample ) || !sample.pressed )
            return;
        vTaskDelay( pdMS_TO_TICKS( 10U ) );
    }
}

static uint16_t expected_reference( uint16_t measured_min,
                                    uint16_t measured_max,
                                    uint16_t target_min,
                                    uint16_t target_max,
                                    uint16_t target )
{
    return (uint16_t)( measured_min +
                       ( (uint32_t)( target - target_min ) * ( measured_max - measured_min ) ) /
                           ( target_max - target_min ) );
}

static bool calibration_candidate( const calibration_point_t *points,
                                   touch_calibration_t *candidate )
{
    uint16_t x_min = (uint16_t)( ( (uint32_t)points[ 0 ].x + points[ 2 ].x ) / 2U );
    uint16_t x_max = (uint16_t)( ( (uint32_t)points[ 1 ].x + points[ 3 ].x ) / 2U );
    uint16_t y_min = (uint16_t)( ( (uint32_t)points[ 0 ].y + points[ 1 ].y ) / 2U );
    uint16_t y_max = (uint16_t)( ( (uint32_t)points[ 2 ].y + points[ 3 ].y ) / 2U );

    if( x_max <= x_min || y_max <= y_min )
        return false;

    uint16_t center_x = expected_reference(
        x_min, x_max, TOUCH_CALIBRATION_X_MIN, TOUCH_CALIBRATION_X_MAX, DISPLAY_WIDTH / 2U );
    uint16_t center_y = expected_reference(
        y_min, y_max, TOUCH_CALIBRATION_Y_MIN, TOUCH_CALIBRATION_Y_MAX, DISPLAY_HEIGHT / 2U );
    uint16_t tolerance_x = (uint16_t)( ( x_max - x_min ) / 4U );
    uint16_t tolerance_y = (uint16_t)( ( y_max - y_min ) / 4U );
    uint16_t center_dx =
        points[ 4 ].x > center_x ? points[ 4 ].x - center_x : center_x - points[ 4 ].x;
    uint16_t center_dy =
        points[ 4 ].y > center_y ? points[ 4 ].y - center_y : center_y - points[ 4 ].y;

    if( (uint32_t)( x_max - x_min ) < DISPLAY_WIDTH / 2U ||
        (uint32_t)( y_max - y_min ) < DISPLAY_HEIGHT / 2U || center_dx > tolerance_x ||
        center_dy > tolerance_y )
        return false;

    *candidate = ( touch_calibration_t ){
        .magic = TOUCH_CALIBRATION_MAGIC,
        .version = TOUCH_CALIBRATION_VERSION,
        .display_width = DISPLAY_WIDTH,
        .display_height = DISPLAY_HEIGHT,
        .x_min = x_min,
        .x_max = x_max,
        .y_min = y_min,
        .y_max = y_max,
    };
    return true;
}

static esp_err_t run_calibration( void )
{
    for( ;; )
    {
        calibration_point_t points[ TOUCH_CALIBRATION_POINTS ];
        for( unsigned step = 0U; step < TOUCH_CALIBRATION_POINTS; ++step )
        {
            draw_target( step );
            capture_point( &points[ step ] );
        }

        touch_calibration_t candidate;
        if( !calibration_candidate( points, &candidate ) )
        {
            ESP_LOGW( TAG,
                      "calibration geometry rejected: p0=(%u,%u) p1=(%u,%u) p2=(%u,%u) "
                      "p3=(%u,%u) p4=(%u,%u)",
                      (unsigned)points[ 0 ].x,
                      (unsigned)points[ 0 ].y,
                      (unsigned)points[ 1 ].x,
                      (unsigned)points[ 1 ].y,
                      (unsigned)points[ 2 ].x,
                      (unsigned)points[ 2 ].y,
                      (unsigned)points[ 3 ].x,
                      (unsigned)points[ 3 ].y,
                      (unsigned)points[ 4 ].x,
                      (unsigned)points[ 4 ].y );
            draw_retry();
            continue;
        }

        esp_err_t err = persist_calibration( &candidate );
        if( err != ESP_OK )
            return err;

        calibration = candidate;
        calibration_valid = true;
        ESP_LOGI( TAG,
                  "calibration saved x=%u..%u y=%u..%u",
                  (unsigned)candidate.x_min,
                  (unsigned)candidate.x_max,
                  (unsigned)candidate.y_min,
                  (unsigned)candidate.y_max );
        return ESP_OK;
    }
}

esp_err_t touch_calibrate_if_needed( void )
{
    if( !available )
        return ESP_ERR_INVALID_STATE;
    if( calibration_valid )
        return ESP_OK;
    return run_calibration();
}

esp_err_t touch_recalibrate( void )
{
    if( !available )
        return ESP_ERR_INVALID_STATE;

    /*
     * Keep the current in-memory and persisted calibration authoritative until
     * a replacement candidate validates and is committed successfully.
     */
    wait_for_release();
    return run_calibration();
}

bool touch_calibration_valid( void )
{
    return calibration_valid;
}

bool touch_available( void )
{
    return available;
}

bool touch_sample_get( touch_sample_t *sample )
{
    if( !sample || !available )
        return false;
    *sample = latest;
    return true;
}
