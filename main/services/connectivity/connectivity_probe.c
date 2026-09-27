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
#include "freertos/task.h"

#include <string.h>

#define CONNECTIVITY_PROBE_URL "https://netsurf916.github.io/Hotspotter/ota/catalog.json"
#define CONNECTIVITY_PROBE_DEFAULT_TIMEOUT_MS 10000U
#define CONNECTIVITY_PROBE_TASK_STACK 6144U

static portMUX_TYPE state_lock = portMUX_INITIALIZER_UNLOCKED;
static connectivity_probe_status_t status;
static TaskHandle_t worker_task;
static uint32_t request_timeout_ms = CONNECTIVITY_PROBE_DEFAULT_TIMEOUT_MS;

static void set_result( connectivity_probe_state_t a_state, esp_err_t a_error, int a_http_status )
{
    portENTER_CRITICAL( &state_lock );
    status.state = a_state;
    status.error = a_error;
    status.http_status = a_http_status;
    worker_task = NULL;
    portEXIT_CRITICAL( &state_lock );
}

static void probe_worker( void *a_context )
{
    (void)a_context;

    const esp_http_client_config_t config = {
        .url = CONNECTIVITY_PROBE_URL,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = (int)request_timeout_ms,
        .disable_auto_redirect = true,
        .user_agent = "Hotspotter Connectivity Probe",
    };

    esp_http_client_handle_t client = esp_http_client_init( &config );
    if( NULL == client )
    {
        set_result( CONNECTIVITY_PROBE_FAILED, ESP_ERR_NO_MEM, 0 );
        vTaskDelete( NULL );
        return;
    }

    const esp_err_t result = esp_http_client_perform( client );
    const int http_status = esp_http_client_get_status_code( client );
    esp_http_client_cleanup( client );

    if( ESP_OK == result && 200 == http_status )
        set_result( CONNECTIVITY_PROBE_SUCCEEDED, ESP_OK, http_status );
    else
        set_result( CONNECTIVITY_PROBE_FAILED, ESP_OK == result ? ESP_FAIL : result, http_status );

    vTaskDelete( NULL );
}

esp_err_t connectivity_probe_start( uint32_t a_timeout_ms )
{
    if( 0U == a_timeout_ms )
        return ESP_ERR_INVALID_ARG;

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
        set_result( CONNECTIVITY_PROBE_FAILED, ESP_ERR_NO_MEM, 0 );
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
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
