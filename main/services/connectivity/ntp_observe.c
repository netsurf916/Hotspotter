/**
    ntp_observe.c : Observational NTP query during a check
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "ntp_observe.h"

#include "services/time/time_service.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"

#include <string.h>
#include <sys/time.h>

#define NTP_SERVER "pool.ntp.org"
#define NTP_PORT "123"
#define NTP_TIMEOUT_MS 2500
#define NTP_PACKET_BYTES 48U
#define NTP_UNIX_OFFSET 2208988800ULL
#define NTP_TASK_STACK 4096U

static const char *TAG = "ntp_observe";
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static ntp_observe_result_t result;
static volatile bool running;

static void finish( ntp_observe_state_t a_state, esp_err_t a_error, int64_t a_epoch )
{
    portENTER_CRITICAL( &lock );
    result.state = a_state;
    result.error = a_error;
    result.epoch = a_epoch;
    result.delta_valid = false;
    result.delta_s = 0;
    portEXIT_CRITICAL( &lock );
    if( NTP_OBSERVE_SUCCEEDED == a_state && time_service_valid() )
    {
        const int64_t local = (int64_t)time_service_now();
        portENTER_CRITICAL( &lock );
        result.delta_valid = true;
        result.delta_s = (int32_t)( a_epoch - local );
        portEXIT_CRITICAL( &lock );
    }
}

static esp_err_t query( int64_t *a_epoch )
{
    const struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_DGRAM };
    struct addrinfo *address = NULL;
    if( 0 != getaddrinfo( NTP_SERVER, NTP_PORT, &hints, &address ) || NULL == address )
        return ESP_ERR_NOT_FOUND;
    const int fd = socket( address->ai_family, address->ai_socktype, address->ai_protocol );
    if( fd < 0 )
    {
        freeaddrinfo( address );
        return ESP_FAIL;
    }
    const struct timeval timeout = { .tv_sec = NTP_TIMEOUT_MS / 1000,
                                     .tv_usec = ( NTP_TIMEOUT_MS % 1000 ) * 1000 };
    (void)setsockopt( fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof( timeout ) );
    uint8_t packet[ NTP_PACKET_BYTES ] = { 0 };
    packet[ 0 ] = 0x23U; /* LI 0, version 4, mode 3 (client) */
    esp_err_t outcome = ESP_FAIL;
    if( sendto( fd, packet, sizeof( packet ), 0, address->ai_addr, address->ai_addrlen ) ==
        (int)sizeof( packet ) )
    {
        const int received = recv( fd, packet, sizeof( packet ), 0 );
        const uint8_t mode = packet[ 0 ] & 0x07U;
        const uint8_t stratum = packet[ 1 ];
        if( received < (int)sizeof( packet ) )
            outcome = ESP_ERR_TIMEOUT;
        else if( 4U != mode || 0U == stratum || stratum > 15U )
            outcome = ESP_ERR_INVALID_RESPONSE;
        else
        {
            const uint32_t seconds = ( (uint32_t)packet[ 40 ] << 24 ) |
                                     ( (uint32_t)packet[ 41 ] << 16 ) |
                                     ( (uint32_t)packet[ 42 ] << 8 ) | packet[ 43 ];
            /* NTP era 0 ends in 2036; this firmware postdates 2026, so later values wrap. */
            uint64_t unix_seconds = (uint64_t)seconds;
            unix_seconds = unix_seconds >= NTP_UNIX_OFFSET
                               ? unix_seconds - NTP_UNIX_OFFSET
                               : unix_seconds + 4294967296ULL - NTP_UNIX_OFFSET;
            *a_epoch = (int64_t)unix_seconds;
            outcome = ESP_OK;
        }
    }
    close( fd );
    freeaddrinfo( address );
    return outcome;
}

static void worker( void *a_context )
{
    (void)a_context;
    int64_t epoch = 0;
    const esp_err_t outcome = query( &epoch );
    finish( ESP_OK == outcome ? NTP_OBSERVE_SUCCEEDED : NTP_OBSERVE_FAILED, outcome, epoch );
    if( ESP_OK != outcome )
        ESP_LOGI( TAG, "no NTP answer: %s", esp_err_to_name( outcome ) );
    running = false;
    vTaskDelete( NULL );
}

esp_err_t ntp_observe_start( void )
{
    if( running )
        return ESP_ERR_INVALID_STATE;
    portENTER_CRITICAL( &lock );
    memset( &result, 0, sizeof( result ) );
    result.state = NTP_OBSERVE_RUNNING;
    portEXIT_CRITICAL( &lock );
    running = true;
    if( pdPASS != xTaskCreate( worker, "ntp_observe", NTP_TASK_STACK, NULL, 4U, NULL ) )
    {
        running = false;
        finish( NTP_OBSERVE_FAILED, ESP_ERR_NO_MEM, 0 );
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void ntp_observe_result( ntp_observe_result_t *a_result )
{
    if( NULL == a_result )
        return;
    portENTER_CRITICAL( &lock );
    *a_result = result;
    portEXIT_CRITICAL( &lock );
}

bool ntp_observe_active( void )
{
    return running;
}

void ntp_observe_reset( void )
{
    if( running )
        return;
    portENTER_CRITICAL( &lock );
    memset( &result, 0, sizeof( result ) );
    portEXIT_CRITICAL( &lock );
}
