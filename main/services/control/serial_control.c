/**
    serial_control.c : Line-based command control over the USB Serial/JTAG port
    Description: See serial_control.h. The USB Serial/JTAG port is Hotspotter's secondary
                 console, which is output-only, so the receive side uses the USB Serial/JTAG
                 driver's RX buffer. Console output keeps using the existing path.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "serial_control.h"

#include "driver/usb_serial_jtag.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define SERIAL_CONTROL_COMMAND_MAX 48U
#define SERIAL_CONTROL_QUEUE_DEPTH 6U
#define SERIAL_CONTROL_TASK_STACK 2560U
#define SERIAL_CONTROL_RX_BUFFER 256U
#define SERIAL_CONTROL_TX_BUFFER 1024U

typedef struct
{
    const char *name;
    const char *usage;
    serial_control_handler_t handler;
} serial_command_t;

typedef struct
{
    char text[ SERIAL_CONTROL_LINE_MAX ];
} serial_line_t;

static const char *TAG = "serial_control";
static serial_command_t commands[ SERIAL_CONTROL_COMMAND_MAX ];
static size_t command_count;
static QueueHandle_t line_queue;
static TaskHandle_t reader_task;

static void reader( void *a_context )
{
    (void)a_context;
    serial_line_t line = { 0 };
    size_t length = 0U;
    bool overflow = false;
    for( ;; )
    {
        char byte = '\0';
        if( usb_serial_jtag_read_bytes( &byte, 1U, portMAX_DELAY ) <= 0 )
            continue;
        if( '\r' == byte || '\n' == byte )
        {
            if( length > 0U && !overflow )
            {
                line.text[ length ] = '\0';
                if( pdTRUE != xQueueSend( line_queue, &line, 0 ) )
                    ESP_LOGW( TAG, "command dropped: earlier commands still queued" );
            }
            length = 0U;
            overflow = false;
            continue;
        }
        if( length + 1U >= sizeof( line.text ) )
        {
            overflow = true; /* Discard the rest of an overlong line rather than run a prefix. */
            continue;
        }
        line.text[ length++ ] = byte;
    }
}

static void help_command( int a_argc, char *const a_argv[] )
{
    (void)a_argc;
    (void)a_argv;
    for( size_t index = 0U; index < command_count; ++index )
        serial_control_reply( "%-10s %s", commands[ index ].name, commands[ index ].usage );
}

esp_err_t serial_control_init( void )
{
    if( NULL != reader_task )
        return ESP_OK;
    if( !usb_serial_jtag_is_driver_installed() )
    {
        usb_serial_jtag_driver_config_t config = {
            .tx_buffer_size = SERIAL_CONTROL_TX_BUFFER,
            .rx_buffer_size = SERIAL_CONTROL_RX_BUFFER,
        };
        const esp_err_t result = usb_serial_jtag_driver_install( &config );
        if( ESP_OK != result )
            return result;
    }
    if( NULL == line_queue )
    {
        line_queue = xQueueCreateWithCaps( SERIAL_CONTROL_QUEUE_DEPTH,
                                           sizeof( serial_line_t ),
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT );
        if( NULL == line_queue )
            return ESP_ERR_NO_MEM;
    }
    (void)serial_control_register( "help", "list commands", help_command );
    if( pdPASS != xTaskCreate( reader,
                               "serial_control",
                               SERIAL_CONTROL_TASK_STACK,
                               NULL,
                               tskIDLE_PRIORITY + 1U,
                               &reader_task ) )
    {
        reader_task = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t serial_control_register( const char *a_name,
                                   const char *a_usage,
                                   serial_control_handler_t a_handler )
{
    if( NULL == a_name || NULL == a_usage || NULL == a_handler )
        return ESP_ERR_INVALID_ARG;
    for( size_t index = 0U; index < command_count; ++index )
    {
        if( 0 == strcmp( commands[ index ].name, a_name ) )
            return ESP_ERR_INVALID_STATE;
    }
    if( command_count >= SERIAL_CONTROL_COMMAND_MAX )
        return ESP_ERR_NO_MEM;
    commands[ command_count++ ] =
        ( serial_command_t ){ .name = a_name, .usage = a_usage, .handler = a_handler };
    return ESP_OK;
}

void serial_control_poll( void )
{
    serial_line_t line;
    while( NULL != line_queue && pdTRUE == xQueueReceive( line_queue, &line, 0 ) )
    {
        char *argv[ SERIAL_CONTROL_ARG_MAX ] = { 0 };
        int argc = 0;
        char *save = NULL;
        for( char *word = strtok_r( line.text, " \t", &save );
             NULL != word && argc < (int)SERIAL_CONTROL_ARG_MAX;
             word = strtok_r( NULL, " \t", &save ) )
            argv[ argc++ ] = word;
        if( 0 == argc )
            continue;
        bool found = false;
        for( size_t index = 0U; !found && index < command_count; ++index )
        {
            if( 0 == strcmp( commands[ index ].name, argv[ 0 ] ) )
            {
                found = true;
                commands[ index ].handler( argc, argv );
            }
        }
        if( !found )
            serial_control_reply( "unknown command '%s'; try help", argv[ 0 ] );
        serial_control_reply( "ok" );
    }
}

void serial_control_reply( const char *a_format, ... )
{
    char text[ 192 ];
    va_list arguments;
    va_start( arguments, a_format );
    (void)vsnprintf( text, sizeof( text ), a_format, arguments );
    va_end( arguments );
    printf( SERIAL_CONTROL_PREFIX "%s\n", text );
    fflush( stdout );
}

size_t serial_control_write_raw( const void *a_data, size_t a_length, unsigned a_timeout_ms )
{
    if( NULL == a_data || 0U == a_length || !usb_serial_jtag_is_driver_installed() )
        return 0U;
    const uint8_t *bytes = a_data;
    size_t written = 0U;
    while( written < a_length )
    {
        const int sent = usb_serial_jtag_write_bytes(
            &bytes[ written ], a_length - written, pdMS_TO_TICKS( a_timeout_ms ) );
        if( sent <= 0 )
            break;
        written += (size_t)sent;
    }
    return written;
}
