/**
    lvgl_port.c : LVGL integration for the T-Deck display, touch panel, trackball and keyboard
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "lvgl_port.h"

#include "services/display/display.h"
#include "services/display/display_idle.h"
#include "services/input/input.h"
#include "services/input/touch.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

#include <string.h>

/* Rows rendered per partial flush. The buffer lives in internal RAM for fast rendering. */
#define LVGL_PORT_BUFFER_ROWS 30U
#define LVGL_PORT_KEY_QUEUE 128U

static const char *TAG = "lvgl_port";
static lv_display_t *display;
static lv_indev_t *pointer;
static lv_indev_t *keypad;
static uint8_t *draw_buffer;

static uint32_t key_queue[ LVGL_PORT_KEY_QUEUE ];
static unsigned key_read;
static unsigned key_write;
static bool key_release_pending;
static uint32_t key_last;

/* Injected touch gesture. */
static bool inject_active;
static int inject_x0;
static int inject_y0;
static int inject_x1;
static int inject_y1;
static int64_t inject_start_us;
static uint32_t inject_duration_ms;
static bool inject_release_sent;

/* A press that began while the screen was waking is ignored until it ends. */
static uint32_t seen_wake_count;
static bool press_suppressed;

/* ---------- PSRAM-backed LVGL allocator (CONFIG_LV_USE_CUSTOM_MALLOC) ---------- */

void lv_mem_init( void )
{
}

void lv_mem_deinit( void )
{
}

lv_mem_pool_t lv_mem_add_pool( void *a_memory, size_t a_bytes )
{
    (void)a_memory;
    (void)a_bytes;
    return NULL;
}

void lv_mem_remove_pool( lv_mem_pool_t a_pool )
{
    (void)a_pool;
}

void *lv_malloc_core( size_t a_size )
{
    return heap_caps_malloc( a_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
}

void *lv_realloc_core( void *a_pointer, size_t a_size )
{
    return heap_caps_realloc( a_pointer, a_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
}

void lv_free_core( void *a_pointer )
{
    heap_caps_free( a_pointer );
}

void lv_mem_monitor_core( lv_mem_monitor_t *a_monitor )
{
    if( NULL == a_monitor )
        return;
    memset( a_monitor, 0, sizeof( *a_monitor ) );
    a_monitor->total_size = heap_caps_get_total_size( MALLOC_CAP_SPIRAM );
    a_monitor->free_size = heap_caps_get_free_size( MALLOC_CAP_SPIRAM );
    a_monitor->free_biggest_size = heap_caps_get_largest_free_block( MALLOC_CAP_SPIRAM );
}

lv_result_t lv_mem_test_core( void )
{
    return LV_RESULT_OK;
}

/* ---------- Display ---------- */

static uint32_t tick_ms( void )
{
    return (uint32_t)( esp_timer_get_time() / 1000LL );
}

static void flush( lv_display_t *a_display, const lv_area_t *a_area, uint8_t *a_pixels )
{
    const int width = lv_area_get_width( a_area );
    const int height = lv_area_get_height( a_area );
    (void)display_write_rect( a_area->x1,
                              a_area->y1,
                              width,
                              height,
                              (const uint16_t *)a_pixels,
                              (size_t)width * (size_t)height );
    /* Off or in low power: the framebuffer keeps the image for the wake's full present. */
    if( display_output_enabled() )
        (void)display_present_area( a_area->x1, a_area->y1, width, height );
    lv_display_flush_ready( a_display );
}

/* ---------- Input ---------- */

static void pointer_read( lv_indev_t *a_indev, lv_indev_data_t *a_data )
{
    (void)a_indev;
    if( inject_active )
    {
        const int64_t elapsed_ms = ( esp_timer_get_time() - inject_start_us ) / 1000LL;
        if( elapsed_ms >= (int64_t)inject_duration_ms && inject_release_sent )
        {
            inject_active = false;
        }
        else if( elapsed_ms >= (int64_t)inject_duration_ms )
        {
            a_data->point.x = (int32_t)inject_x1;
            a_data->point.y = (int32_t)inject_y1;
            a_data->state = LV_INDEV_STATE_RELEASED;
            inject_release_sent = true;
            return;
        }
        else
        {
            const int64_t span = 0U < inject_duration_ms ? (int64_t)inject_duration_ms : 1;
            a_data->point.x =
                (int32_t)( inject_x0 + ( inject_x1 - inject_x0 ) * elapsed_ms / span );
            a_data->point.y =
                (int32_t)( inject_y0 + ( inject_y1 - inject_y0 ) * elapsed_ms / span );
            a_data->state = LV_INDEV_STATE_PRESSED;
            return;
        }
    }

    touch_sample_t sample;
    const bool have_sample = touch_sample_get( &sample );
    const bool pressed = have_sample && sample.pressed && !input_locked();
    const uint32_t wakes = display_idle_wake_count();
    if( wakes != seen_wake_count )
    {
        seen_wake_count = wakes;
        if( pressed )
            press_suppressed = true;
    }
    if( !pressed )
        press_suppressed = false;

    if( have_sample )
    {
        a_data->point.x = sample.x;
        a_data->point.y = sample.y;
    }
    a_data->state = pressed && !press_suppressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static void keypad_read( lv_indev_t *a_indev, lv_indev_data_t *a_data )
{
    (void)a_indev;
    if( key_release_pending )
    {
        key_release_pending = false;
        a_data->key = key_last;
        a_data->state = LV_INDEV_STATE_RELEASED;
        a_data->continue_reading = key_read != key_write;
        return;
    }
    if( key_read == key_write )
    {
        a_data->key = key_last;
        a_data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    key_last = key_queue[ key_read ];
    key_read = ( key_read + 1U ) % LVGL_PORT_KEY_QUEUE;
    a_data->key = key_last;
    a_data->state = LV_INDEV_STATE_PRESSED;
    key_release_pending = true;
    a_data->continue_reading = true;
}

bool lvgl_port_send_key( uint32_t a_key )
{
    const unsigned next = ( key_write + 1U ) % LVGL_PORT_KEY_QUEUE;
    if( next == key_read )
        return false;
    key_queue[ key_write ] = a_key;
    key_write = next;
    return true;
}

bool lvgl_port_inject_touch( int a_x0, int a_y0, int a_x1, int a_y1, uint32_t a_duration_ms )
{
    if( inject_active || input_locked() )
        return false;
    inject_x0 = a_x0;
    inject_y0 = a_y0;
    inject_x1 = a_x1;
    inject_y1 = a_y1;
    inject_duration_ms = a_duration_ms < 40U ? 40U : a_duration_ms;
    inject_start_us = esp_timer_get_time();
    inject_release_sent = false;
    inject_active = true;
    display_idle_note_activity();
    return true;
}

lv_indev_t *lvgl_port_keypad( void )
{
    return keypad;
}

lv_indev_t *lvgl_port_pointer( void )
{
    return pointer;
}

void lvgl_port_invalidate( void )
{
    if( NULL != display )
        lv_obj_invalidate( lv_display_get_screen_active( display ) );
}

esp_err_t lvgl_port_init( void )
{
    if( NULL != display )
        return ESP_OK;

    lv_init();
    lv_tick_set_cb( tick_ms );

    const size_t buffer_bytes = DISPLAY_WIDTH * LVGL_PORT_BUFFER_ROWS * sizeof( uint16_t );
    draw_buffer = heap_caps_malloc( buffer_bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT );
    if( NULL == draw_buffer )
    {
        ESP_LOGW( TAG, "internal draw buffer unavailable; using PSRAM" );
        draw_buffer = heap_caps_malloc( buffer_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
    }
    if( NULL == draw_buffer )
        return ESP_ERR_NO_MEM;

    display = lv_display_create( DISPLAY_WIDTH, DISPLAY_HEIGHT );
    if( NULL == display )
        return ESP_ERR_NO_MEM;
    lv_display_set_color_format( display, LV_COLOR_FORMAT_RGB565 );
    lv_display_set_buffers(
        display, draw_buffer, NULL, buffer_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL );
    lv_display_set_flush_cb( display, flush );

    pointer = lv_indev_create();
    lv_indev_set_type( pointer, LV_INDEV_TYPE_POINTER );
    lv_indev_set_read_cb( pointer, pointer_read );
    lv_indev_set_display( pointer, display );

    keypad = lv_indev_create();
    lv_indev_set_type( keypad, LV_INDEV_TYPE_KEYPAD );
    lv_indev_set_read_cb( keypad, keypad_read );
    lv_indev_set_display( keypad, display );

    seen_wake_count = display_idle_wake_count();
    return ESP_OK;
}

void lvgl_port_poll( void )
{
    if( NULL != display )
        (void)lv_timer_handler();
}
