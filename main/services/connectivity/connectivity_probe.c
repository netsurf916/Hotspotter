/**
    connectivity_probe.c : Hotspotter outbound connectivity probe
    Description: Uses verified HTTPS to distinguish normal outbound access from restricted connectivity.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "connectivity_probe.h"

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <string.h>

#define CONNECTIVITY_PROBE_URL "https://cloudflare.com/cdn-cgi/trace"
#define CONNECTIVITY_PROBE_DEFAULT_TIMEOUT_MS 10000U
#define CONNECTIVITY_PROBE_TASK_STACK 6144U
#define CONNECTIVITY_PROBE_RESPONSE_MAX_LENGTH 1024U

static portMUX_TYPE state_lock = portMUX_INITIALIZER_UNLOCKED;
static connectivity_probe_status_t status;
static TaskHandle_t worker_task;
static uint32_t request_timeout_ms = CONNECTIVITY_PROBE_DEFAULT_TIMEOUT_MS;
static StaticSemaphore_t client_mutex_buffer;
static SemaphoreHandle_t client_mutex;
static esp_http_client_handle_t active_client;

typedef struct
{
    char data[ CONNECTIVITY_PROBE_RESPONSE_MAX_LENGTH + 1U ];
    size_t length;
} probe_response_t;

static void
copy_trace_value( const char *a_trace, const char *a_key, char *a_destination, size_t a_capacity )
{
    if( NULL == a_trace || NULL == a_key || NULL == a_destination || 0U == a_capacity )
        return;

    const size_t key_length = strlen( a_key );
    const char *line = a_trace;
    while( '\0' != *line )
    {
        const char *end = strchr( line, '\n' );
        const size_t line_length = NULL != end ? (size_t)( end - line ) : strlen( line );
        if( line_length > key_length && 0 == strncmp( line, a_key, key_length ) &&
            '=' == line[ key_length ] )
        {
            const char *value = line + key_length + 1U;
            size_t value_length = line_length - key_length - 1U;
            if( 0U < value_length && '\r' == value[ value_length - 1U ] )
                --value_length;
            if( value_length >= a_capacity )
                value_length = a_capacity - 1U;
            memcpy( a_destination, value, value_length );
            a_destination[ value_length ] = '\0';
            return;
        }
        if( NULL == end )
            return;
        line = end + 1U;
    }
}

static esp_err_t probe_http_event( esp_http_client_event_t *a_event )
{
    if( NULL == a_event || HTTP_EVENT_ON_DATA != a_event->event_id || NULL == a_event->data ||
        a_event->data_len <= 0 || NULL == a_event->user_data )
        return ESP_OK;

    probe_response_t *response = a_event->user_data;
    const size_t available = CONNECTIVITY_PROBE_RESPONSE_MAX_LENGTH - response->length;
    const size_t incoming = (size_t)a_event->data_len;
    const size_t copy = incoming < available ? incoming : available;
    if( 0U < copy )
    {
        memcpy( &response->data[ response->length ], a_event->data, copy );
        response->length += copy;
        response->data[ response->length ] = '\0';
    }
    return ESP_OK;
}

static void set_result( connectivity_probe_state_t a_state,
                        esp_err_t a_error,
                        int a_http_status,
                        const probe_response_t *a_response )
{
    portENTER_CRITICAL( &state_lock );
    status.state = a_state;
    status.error = a_error;
    status.http_status = a_http_status;
    if( NULL != a_response )
    {
        copy_trace_value( a_response->data, "ip", status.public_ip, sizeof( status.public_ip ) );
        copy_trace_value(
            a_response->data, "colo", status.cloudflare_colo, sizeof( status.cloudflare_colo ) );
    }
    worker_task = NULL;
    portEXIT_CRITICAL( &state_lock );
}

static void probe_worker( void *a_context )
{
    (void)a_context;

    probe_response_t response = { 0 };
    const esp_http_client_config_t config = {
        .url = CONNECTIVITY_PROBE_URL,
        .event_handler = probe_http_event,
        .user_data = &response,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = (int)request_timeout_ms,
        .disable_auto_redirect = true,
    };

    esp_http_client_handle_t client = esp_http_client_init( &config );
    if( NULL == client )
    {
        set_result( CONNECTIVITY_PROBE_FAILED, ESP_ERR_NO_MEM, 0, NULL );
        vTaskDelete( NULL );
        return;
    }

    xSemaphoreTake( client_mutex, portMAX_DELAY );
    active_client = client;
    xSemaphoreGive( client_mutex );

    const esp_err_t result = esp_http_client_perform( client );
    const int http_status = esp_http_client_get_status_code( client );

    /*
     * Clear the shared handle under the same mutex used by cancellation before
     * cleanup. This guarantees a caller of connectivity_probe_cancel() either
     * owns a valid client handle or observes that the request has already
     * completed.
     */
    xSemaphoreTake( client_mutex, portMAX_DELAY );
    active_client = NULL;
    xSemaphoreGive( client_mutex );
    esp_http_client_cleanup( client );

    if( ESP_OK == result && 200 == http_status )
        set_result( CONNECTIVITY_PROBE_SUCCEEDED, ESP_OK, http_status, &response );
    else
        set_result(
            CONNECTIVITY_PROBE_FAILED, ESP_OK == result ? ESP_FAIL : result, http_status, NULL );

    vTaskDelete( NULL );
}

esp_err_t connectivity_probe_start( uint32_t a_timeout_ms )
{
    if( 0U == a_timeout_ms )
        return ESP_ERR_INVALID_ARG;

    if( NULL == client_mutex )
    {
        client_mutex = xSemaphoreCreateMutexStatic( &client_mutex_buffer );
        if( NULL == client_mutex )
            return ESP_ERR_NO_MEM;
    }

    portENTER_CRITICAL( &state_lock );
    if( NULL != worker_task || CONNECTIVITY_PROBE_RUNNING == status.state )
    {
        portEXIT_CRITICAL( &state_lock );
        return ESP_ERR_INVALID_STATE;
    }

    memset( &status, 0, sizeof( status ) );
    status.state = CONNECTIVITY_PROBE_RUNNING;
    request_timeout_ms = a_timeout_ms;
    portEXIT_CRITICAL( &state_lock );

    if( pdPASS !=
        xTaskCreate(
            probe_worker, "net_probe", CONNECTIVITY_PROBE_TASK_STACK, NULL, 4U, &worker_task ) )
    {
        set_result( CONNECTIVITY_PROBE_FAILED, ESP_ERR_NO_MEM, 0, NULL );
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}

esp_err_t connectivity_probe_cancel( void )
{
    if( NULL == client_mutex )
        return ESP_ERR_INVALID_STATE;

    xSemaphoreTake( client_mutex, portMAX_DELAY );
    esp_http_client_handle_t client = active_client;
    const esp_err_t result =
        NULL != client ? esp_http_client_cancel_request( client ) : ESP_ERR_INVALID_STATE;
    xSemaphoreGive( client_mutex );
    return result;
}

esp_err_t connectivity_probe_reset( void )
{
    portENTER_CRITICAL( &state_lock );
    if( NULL != worker_task )
    {
        portEXIT_CRITICAL( &state_lock );
        return ESP_ERR_INVALID_STATE;
    }
    memset( &status, 0, sizeof( status ) );
    status.state = CONNECTIVITY_PROBE_IDLE;
    portEXIT_CRITICAL( &state_lock );
    return ESP_OK;
}

void connectivity_probe_status( connectivity_probe_status_t *a_status )
{
    if( NULL == a_status )
        return;

    portENTER_CRITICAL( &state_lock );
    *a_status = status;
    portEXIT_CRITICAL( &state_lock );
}

bool connectivity_probe_active( void )
{
    bool active;
    portENTER_CRITICAL( &state_lock );
    active = NULL != worker_task;
    portEXIT_CRITICAL( &state_lock );
    return active;
}
