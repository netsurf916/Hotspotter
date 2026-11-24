/**
    ota_acquisition.c : Hotspotter cancellable HTTPS OTA acquisition service
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "ota_acquisition.h"

#include "ota_installer.h"
#include "ota_signature.h"
#include "services/memory/memory.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <stdio.h>
#include <string.h>

#define OTA_CATALOG_URL "https://netsurf916.github.io/Hotspotter/ota/catalog.json"
#define OTA_PAGES_BASE_URL "https://netsurf916.github.io/Hotspotter/"
#define OTA_HTTP_URL_MAX_LENGTH 320U
#define OTA_HTTP_TIMEOUT_MS 15000
#define OTA_ACQUISITION_TASK_STACK 8192U
#define OTA_ACQUISITION_STOP_TIMEOUT_MS 6000U

/* What the worker's current request is receiving. A firmware acquisition is three requests:
   the signed metadata, its signature, then the image. */
typedef enum
{
    REQUEST_PHASE_CATALOG = 0,
    REQUEST_PHASE_METADATA,
    REQUEST_PHASE_SIGNATURE,
    REQUEST_PHASE_FIRMWARE
} request_phase_t;

/* The catalog's offer, copied so the worker never reads the caller's storage. */
typedef struct
{
    char version[ OTA_INSTALLER_VERSION_MAX_LENGTH + 1U ];
    char commit[ 41U ];
    char artifact_path[ OTA_HTTP_URL_MAX_LENGTH ];
    char sha256[ OTA_INSTALLER_SHA256_HEX_LENGTH + 1U ];
    uint32_t artifact_size;
    ota_signed_expectation_t view;
} firmware_offer_t;

static const char *TAG = "ota_acquisition";
static portMUX_TYPE state_lock = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t worker_task;
static esp_http_client_handle_t active_client;
static ota_acquisition_status_t status;
static request_phase_t request_phase;
static firmware_offer_t offer;
static char request_url[ OTA_HTTP_URL_MAX_LENGTH ];
static uint8_t signature[ OTA_SIGNATURE_DER_MAX_BYTES ];
static size_t signature_length;
/* Holds the catalog, or a firmware acquisition's signed metadata until it is verified. */
static char *catalog;
static size_t catalog_length;
static size_t catalog_capacity;
static bool cancel_requested;
static bool cancel_call_active;
static esp_err_t stream_error;
static esp_err_t ensure_catalog_capacity( size_t a_required )
{
    if( a_required <= catalog_capacity )
    {
        return ESP_OK;
    }

    size_t capacity = catalog_capacity > 0U ? catalog_capacity : 4096U;
    while( capacity < a_required )
    {
        if( capacity > SIZE_MAX / 2U )
        {
            capacity = a_required;
            break;
        }
        capacity *= 2U;
    }

    char *resized = memory_resize( MEMORY_OWNER_UPDATE, catalog, capacity, sizeof( *catalog ) );
    if( NULL == resized )
    {
        return ESP_ERR_NO_MEM;
    }

    catalog = resized;
    catalog_capacity = capacity;
    return ESP_OK;
}

static bool release_catalog( void )
{
    if( NULL == catalog )
    {
        catalog_length = 0U;
        catalog_capacity = 0U;
        return true;
    }

    if( !memory_free( MEMORY_OWNER_UPDATE, catalog ) )
    {
        return false;
    }
    catalog = NULL;
    catalog_length = 0U;
    catalog_capacity = 0U;
    return true;
}

static bool safe_relative_path( const char *a_path )
{
    if( NULL == a_path || '\0' == a_path[ 0 ] || '/' == a_path[ 0 ] ||
        NULL != strstr( a_path, "://" ) || NULL != strchr( a_path, '\\' ) ||
        NULL != strchr( a_path, '?' ) || NULL != strchr( a_path, '#' ) )
    {
        return false;
    }

    const char *segment = a_path;
    for( const char *cursor = a_path;; ++cursor )
    {
        if( '/' != *cursor && '\0' != *cursor )
        {
            continue;
        }
        const size_t length = (size_t)( cursor - segment );
        if( 0U == length || ( 1U == length && '.' == segment[ 0 ] ) ||
            ( 2U == length && '.' == segment[ 0 ] && '.' == segment[ 1 ] ) )
        {
            return false;
        }
        if( '\0' == *cursor )
        {
            break;
        }
        segment = cursor + 1;
    }
    return true;
}

static esp_err_t http_event( esp_http_client_event_t *a_event )
{
    if( NULL == a_event )
    {
        return ESP_ERR_INVALID_ARG;
    }
    if( HTTP_EVENT_ON_DATA != a_event->event_id || NULL == a_event->data || a_event->data_len <= 0 )
    {
        return ESP_OK;
    }

    request_phase_t phase;
    bool cancelled;
    portENTER_CRITICAL( &state_lock );
    phase = request_phase;
    cancelled = cancel_requested;
    portEXIT_CRITICAL( &state_lock );
    if( cancelled )
    {
        return ESP_FAIL;
    }

    const size_t incoming = (size_t)a_event->data_len;
    if( REQUEST_PHASE_SIGNATURE == phase )
    {
        if( incoming > sizeof( signature ) - signature_length )
        {
            stream_error = ESP_ERR_INVALID_SIZE;
            return stream_error;
        }
        memcpy( signature + signature_length, a_event->data, incoming );
        signature_length += incoming;
        return ESP_OK;
    }

    if( REQUEST_PHASE_CATALOG == phase || REQUEST_PHASE_METADATA == phase )
    {
        if( REQUEST_PHASE_METADATA == phase &&
            incoming > OTA_SIGNED_METADATA_MAX_BYTES - catalog_length )
        {
            stream_error = ESP_ERR_INVALID_SIZE;
            return stream_error;
        }
        if( incoming > SIZE_MAX - catalog_length - 1U )
        {
            stream_error = ESP_ERR_NO_MEM;
            return stream_error;
        }

        const size_t required = catalog_length + incoming + 1U;
        const esp_err_t resize_result = ensure_catalog_capacity( required );
        if( ESP_OK != resize_result )
        {
            stream_error = resize_result;
            return resize_result;
        }

        memcpy( catalog + catalog_length, a_event->data, incoming );
        catalog_length += incoming;
        catalog[ catalog_length ] = '\0';
        if( REQUEST_PHASE_CATALOG == phase )
        {
            portENTER_CRITICAL( &state_lock );
            status.length = catalog_length;
            portEXIT_CRITICAL( &state_lock );
        }
        return ESP_OK;
    }

    if( REQUEST_PHASE_FIRMWARE == phase )
    {
        const esp_err_t result = ota_installer_write( a_event->data, incoming );
        if( ESP_OK != result )
        {
            stream_error = result;
            return result;
        }
        portENTER_CRITICAL( &state_lock );
        status.length += incoming;
        portEXIT_CRITICAL( &state_lock );
        return ESP_OK;
    }

    return ESP_ERR_INVALID_STATE;
}

static void finish_worker( ota_acquisition_state_t a_state, esp_err_t a_error, int a_http_status )
{
    portENTER_CRITICAL( &state_lock );
    status.state = a_state;
    status.error = a_error;
    status.http_status = a_http_status;
    ++status.generation;
    portEXIT_CRITICAL( &state_lock );
}

static void release_client_for_cleanup( esp_http_client_handle_t a_client )
{
    while( true )
    {
        portENTER_CRITICAL( &state_lock );
        if( !cancel_call_active )
        {
            if( active_client == a_client )
            {
                active_client = NULL;
            }
            portEXIT_CRITICAL( &state_lock );
            return;
        }
        portEXIT_CRITICAL( &state_lock );
        vTaskDelay( 1U );
    }
}

static void mark_worker_stopped( void )
{
    portENTER_CRITICAL( &state_lock );
    worker_task = NULL;
    portEXIT_CRITICAL( &state_lock );
}

/** Run one HTTPS GET of request_url; the event handler stores what arrives for this phase. */
static esp_err_t run_request( int *a_http_status )
{
    *a_http_status = 0;
    const esp_http_client_config_t config = {
        .url = request_url,
        .event_handler = http_event,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = OTA_HTTP_TIMEOUT_MS,
        .disable_auto_redirect = true,
        .user_agent = "Hotspotter OTA",
    };
    esp_http_client_handle_t client = esp_http_client_init( &config );
    if( NULL == client )
    {
        return ESP_ERR_NO_MEM;
    }

    portENTER_CRITICAL( &state_lock );
    active_client = client;
    const bool cancelled_before_start = cancel_requested;
    portEXIT_CRITICAL( &state_lock );

    esp_err_t result = ESP_ERR_INVALID_STATE;
    if( !cancelled_before_start )
    {
        result = esp_http_client_perform( client );
        *a_http_status = esp_http_client_get_status_code( client );
        if( ESP_OK != result )
        {
            int tls_code = 0;
            int tls_flags = 0;
            const int socket_errno = esp_http_client_get_errno( client );
            const esp_err_t tls_error =
                esp_http_client_get_and_clear_last_tls_error( client, &tls_code, &tls_flags );
            ESP_LOGW( TAG,
                      "HTTP transport error: error=%s errno=%d tls=%s tls_code=%d "
                      "tls_flags=0x%x",
                      esp_err_to_name( result ),
                      socket_errno,
                      esp_err_to_name( tls_error ),
                      tls_code,
                      (unsigned)tls_flags );
        }
    }

    release_client_for_cleanup( client );
    esp_http_client_cleanup( client );

    if( ESP_OK == result && ESP_OK != stream_error )
    {
        result = stream_error;
    }
    if( ESP_OK == result && 200 != *a_http_status )
    {
        result = ESP_FAIL;
    }
    return result;
}

static bool cancel_pending( void )
{
    portENTER_CRITICAL( &state_lock );
    const bool requested = cancel_requested;
    portEXIT_CRITICAL( &state_lock );
    return requested;
}

/** Point the next request at the image, or at the named file packaged beside it. */
static void set_phase( request_phase_t a_phase, const char *a_name )
{
    char path[ OTA_HTTP_URL_MAX_LENGTH ];
    const char *relative = offer.artifact_path;
    if( NULL != a_name )
    {
        /* ota_acquisition_begin_firmware() checked that every sibling URL fits. */
        (void)ota_signed_metadata_sibling( offer.artifact_path, a_name, path, sizeof( path ) );
        relative = path;
    }
    char url[ OTA_HTTP_URL_MAX_LENGTH ];
    const int length = snprintf( url, sizeof( url ), "%s%s", OTA_PAGES_BASE_URL, relative );
    if( length <= 0 || (size_t)length >= sizeof( url ) )
    {
        url[ 0 ] = '\0'; /* unreachable after the checks in begin_firmware; fails the request */
    }
    portENTER_CRITICAL( &state_lock );
    request_phase = a_phase;
    memcpy( request_url, url, sizeof( request_url ) );
    portEXIT_CRITICAL( &state_lock );
}

static void set_signature_state( ota_acquisition_signature_t a_state )
{
    portENTER_CRITICAL( &state_lock );
    status.signature = a_state;
    portEXIT_CRITICAL( &state_lock );
}

/**
 * Fetch the build's signed metadata and its signature, verify, and match the catalog's offer.
 * @return ESP_OK only when the image may be requested.
 */
static esp_err_t verify_offer( int *a_http_status )
{
    set_signature_state( OTA_ACQUISITION_SIGNATURE_CHECKING );

    set_phase( REQUEST_PHASE_METADATA, OTA_SIGNED_METADATA_NAME );
    esp_err_t result = run_request( a_http_status );
    if( ESP_OK != result )
    {
        if( 404 == *a_http_status )
        {
            set_signature_state( OTA_ACQUISITION_SIGNATURE_INVALID );
        }
        return result;
    }

    set_phase( REQUEST_PHASE_SIGNATURE, OTA_SIGNED_METADATA_SIGNATURE_NAME );
    signature_length = 0U;
    result = run_request( a_http_status );
    if( ESP_OK != result )
    {
        if( 404 == *a_http_status )
        {
            set_signature_state( OTA_ACQUISITION_SIGNATURE_INVALID );
        }
        return result;
    }

    result = ota_signature_verify(
        (const uint8_t *)catalog, catalog_length, signature, signature_length );
    if( ESP_OK != result )
    {
        set_signature_state( OTA_ACQUISITION_SIGNATURE_INVALID );
        return result;
    }

    const ota_signed_metadata_result_t match =
        ota_signed_metadata_check( catalog, catalog_length, &offer.view );
    if( OTA_SIGNED_METADATA_OK != match )
    {
        ESP_LOGW( TAG,
                  "Signed metadata %s offered build %s",
                  OTA_SIGNED_METADATA_MISMATCH == match ? "does not describe" : "is unreadable for",
                  offer.version );
        set_signature_state( OTA_ACQUISITION_SIGNATURE_MISMATCH );
        return ESP_ERR_INVALID_VERSION;
    }

    ESP_LOGI( TAG,
              "Build %s is signed by release key %.16s",
              offer.version,
              ota_signature_key_fingerprint() );
    set_signature_state( OTA_ACQUISITION_SIGNATURE_VERIFIED );
    return ESP_OK;
}

static void acquisition_worker( void *a_context )
{
    (void)a_context;

    ota_acquisition_kind_t kind;
    portENTER_CRITICAL( &state_lock );
    kind = status.kind;
    portEXIT_CRITICAL( &state_lock );

    esp_err_t result;
    int http_status = 0;
    if( OTA_ACQUISITION_KIND_FIRMWARE == kind )
    {
        result = verify_offer( &http_status );
        /* The signed metadata is not needed once checked; free it before the image streams. */
        if( !release_catalog() && ESP_OK == result )
        {
            result = ESP_ERR_INVALID_STATE;
        }
        /* Only now open the update partition: esp_ota_begin() erases it, and that partition still
           holds the previous image, so a build whose metadata fails verification never touches
           it. The image itself is then checked against the signed size and SHA-256 in flash. */
        if( ESP_OK == result && !cancel_pending() )
        {
            ota_installer_image_t image = { 0 };
            memcpy( image.version, offer.version, sizeof( image.version ) );
            memcpy( image.sha256, offer.sha256, sizeof( image.sha256 ) );
            image.size = offer.artifact_size;
            result = ota_installer_begin( &image );
        }
        if( ESP_OK == result )
        {
            set_phase( REQUEST_PHASE_FIRMWARE, NULL );
            result = run_request( &http_status );
        }
    }
    else
    {
        result = run_request( &http_status );
    }

    size_t transferred;
    portENTER_CRITICAL( &state_lock );
    const bool cancelled = cancel_requested;
    const request_phase_t phase = request_phase;
    transferred = status.length;
    portEXIT_CRITICAL( &state_lock );

    if( cancelled )
    {
        finish_worker( OTA_ACQUISITION_IDLE, ESP_OK, 0 );
    }
    else if( ESP_OK == result && ( OTA_ACQUISITION_KIND_FIRMWARE == kind || catalog_length > 0U ) )
    {
        finish_worker( OTA_ACQUISITION_READY, ESP_OK, http_status );
    }
    else
    {
        if( ESP_OK == result )
        {
            result = ESP_FAIL;
        }
        ESP_LOGW( TAG,
                  "OTA acquisition failed: kind=%d phase=%d error=%s http=%d bytes=%u",
                  (int)kind,
                  (int)phase,
                  esp_err_to_name( result ),
                  http_status,
                  (unsigned)transferred );
        finish_worker( OTA_ACQUISITION_FAILED, result, http_status );
    }

    mark_worker_stopped();
    vTaskDelete( NULL );
}

static esp_err_t begin_request( ota_acquisition_kind_t a_kind, const char *a_url )
{
    if( NULL == a_url || '\0' == a_url[ 0 ] )
    {
        return ESP_ERR_INVALID_ARG;
    }

    portENTER_CRITICAL( &state_lock );
    if( NULL != worker_task )
    {
        portEXIT_CRITICAL( &state_lock );
        return ESP_ERR_INVALID_STATE;
    }

    portEXIT_CRITICAL( &state_lock );
    if( !release_catalog() )
    {
        return ESP_ERR_INVALID_STATE;
    }
    portENTER_CRITICAL( &state_lock );

    snprintf( request_url, sizeof( request_url ), "%s", a_url );
    request_phase =
        OTA_ACQUISITION_KIND_FIRMWARE == a_kind ? REQUEST_PHASE_METADATA : REQUEST_PHASE_CATALOG;
    signature_length = 0U;
    stream_error = ESP_OK;
    cancel_requested = false;
    cancel_call_active = false;
    status.kind = a_kind;
    status.signature = OTA_ACQUISITION_SIGNATURE_NONE;
    status.state = OTA_ACQUISITION_FETCHING;
    status.error = ESP_OK;
    status.http_status = 0;
    status.length = 0U;
    portEXIT_CRITICAL( &state_lock );

    if( pdPASS != xTaskCreate( acquisition_worker,
                               "ota_acquire",
                               OTA_ACQUISITION_TASK_STACK,
                               NULL,
                               5U,
                               &worker_task ) )
    {
        portENTER_CRITICAL( &state_lock );
        worker_task = NULL;
        status.state = OTA_ACQUISITION_FAILED;
        status.error = ESP_ERR_NO_MEM;
        ++status.generation;
        portEXIT_CRITICAL( &state_lock );
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t ota_acquisition_begin_catalog( void )
{
    return begin_request( OTA_ACQUISITION_KIND_CATALOG, OTA_CATALOG_URL );
}

static bool copy_text( char *a_destination, size_t a_capacity, const char *a_source )
{
    if( NULL == a_source || strlen( a_source ) >= a_capacity )
    {
        return false;
    }
    memcpy( a_destination, a_source, strlen( a_source ) + 1U );
    return true;
}

esp_err_t ota_acquisition_begin_firmware( const ota_signed_expectation_t *a_expected )
{
    if( NULL == a_expected || !safe_relative_path( a_expected->artifact_path ) ||
        NULL == a_expected->project || NULL == a_expected->hardware_target ||
        NULL == a_expected->idf_target || NULL == a_expected->partition_layout )
    {
        return ESP_ERR_INVALID_ARG;
    }
    if( ota_acquisition_is_active() )
    {
        return ESP_ERR_INVALID_STATE;
    }

    firmware_offer_t copy = { 0 };
    if( !copy_text( copy.version, sizeof( copy.version ), a_expected->version ) ||
        !copy_text( copy.commit, sizeof( copy.commit ), a_expected->commit ) ||
        !copy_text( copy.artifact_path, sizeof( copy.artifact_path ), a_expected->artifact_path ) ||
        !copy_text( copy.sha256, sizeof( copy.sha256 ), a_expected->sha256 ) )
    {
        return ESP_ERR_INVALID_ARG;
    }
    copy.artifact_size = a_expected->artifact_size;

    /* Every URL this acquisition will request must fit before the first one is made. */
    const char *const names[] = {
        NULL, OTA_SIGNED_METADATA_NAME, OTA_SIGNED_METADATA_SIGNATURE_NAME };
    for( size_t index = 0U; index < sizeof( names ) / sizeof( names[ 0 ] ); ++index )
    {
        char path[ OTA_HTTP_URL_MAX_LENGTH ];
        const char *relative = copy.artifact_path;
        if( NULL != names[ index ] )
        {
            if( !ota_signed_metadata_sibling(
                    copy.artifact_path, names[ index ], path, sizeof( path ) ) )
            {
                return ESP_ERR_INVALID_SIZE;
            }
            relative = path;
        }
        if( strlen( OTA_PAGES_BASE_URL ) + strlen( relative ) >= OTA_HTTP_URL_MAX_LENGTH )
        {
            return ESP_ERR_INVALID_SIZE;
        }
    }

    /* The worker is idle (checked above), so it cannot be reading the offer being replaced. */
    offer = copy;
    offer.view = ( ota_signed_expectation_t ){
        .version = offer.version,
        .commit = offer.commit,
        .artifact_path = offer.artifact_path,
        .sha256 = offer.sha256,
        .artifact_size = offer.artifact_size,
        .project = a_expected->project,
        .hardware_target = a_expected->hardware_target,
        .idf_target = a_expected->idf_target,
        .partition_layout = a_expected->partition_layout,
    };

    char path[ OTA_HTTP_URL_MAX_LENGTH ];
    char url[ OTA_HTTP_URL_MAX_LENGTH ];
    (void)ota_signed_metadata_sibling(
        offer.artifact_path, OTA_SIGNED_METADATA_NAME, path, sizeof( path ) );
    const int length = snprintf( url, sizeof( url ), "%s%s", OTA_PAGES_BASE_URL, path );
    if( length <= 0 || (size_t)length >= sizeof( url ) )
    {
        return ESP_ERR_INVALID_SIZE;
    }
    return begin_request( OTA_ACQUISITION_KIND_FIRMWARE, url );
}

void ota_acquisition_status( ota_acquisition_status_t *a_status )
{
    if( NULL == a_status )
    {
        return;
    }

    portENTER_CRITICAL( &state_lock );
    *a_status = status;
    portEXIT_CRITICAL( &state_lock );
}

esp_err_t ota_acquisition_copy_catalog( char *a_destination, size_t a_capacity, size_t *a_length )
{
    if( NULL == a_destination || NULL == a_length )
    {
        return ESP_ERR_INVALID_ARG;
    }

    portENTER_CRITICAL( &state_lock );
    if( OTA_ACQUISITION_KIND_CATALOG != status.kind || OTA_ACQUISITION_READY != status.state )
    {
        portEXIT_CRITICAL( &state_lock );
        return ESP_ERR_INVALID_STATE;
    }
    if( NULL == catalog || a_capacity <= catalog_length )
    {
        portEXIT_CRITICAL( &state_lock );
        return ESP_ERR_INVALID_SIZE;
    }

    memcpy( a_destination, catalog, catalog_length + 1U );
    *a_length = catalog_length;
    portEXIT_CRITICAL( &state_lock );
    return ESP_OK;
}

esp_err_t ota_acquisition_stop( void )
{
    esp_http_client_handle_t client = NULL;
    TaskHandle_t task = NULL;

    portENTER_CRITICAL( &state_lock );
    cancel_requested = true;
    client = active_client;
    task = worker_task;
    cancel_call_active = NULL != client;
    portEXIT_CRITICAL( &state_lock );

    if( NULL != client )
    {
        (void)esp_http_client_cancel_request( client );
        portENTER_CRITICAL( &state_lock );
        cancel_call_active = false;
        portEXIT_CRITICAL( &state_lock );
    }

    if( NULL != task )
    {
        const TickType_t started = xTaskGetTickCount();
        const TickType_t timeout = pdMS_TO_TICKS( OTA_ACQUISITION_STOP_TIMEOUT_MS );
        while( true )
        {
            portENTER_CRITICAL( &state_lock );
            const bool stopped = NULL == worker_task;
            portEXIT_CRITICAL( &state_lock );
            if( stopped )
            {
                break;
            }
            if( xTaskGetTickCount() - started >= timeout )
            {
                ESP_LOGE( TAG, "OTA acquisition did not stop within timeout" );
                return ESP_ERR_TIMEOUT;
            }
            vTaskDelay( pdMS_TO_TICKS( 10U ) );
        }
    }

    if( !release_catalog() )
    {
        return ESP_ERR_INVALID_STATE;
    }

    portENTER_CRITICAL( &state_lock );
    memset( request_url, 0, sizeof( request_url ) );
    stream_error = ESP_OK;
    cancel_requested = false;
    cancel_call_active = false;
    active_client = NULL;
    status.kind = OTA_ACQUISITION_KIND_NONE;
    status.signature = OTA_ACQUISITION_SIGNATURE_NONE;
    status.state = OTA_ACQUISITION_IDLE;
    status.error = ESP_OK;
    status.http_status = 0;
    status.length = 0U;
    portEXIT_CRITICAL( &state_lock );
    return ESP_OK;
}

bool ota_acquisition_is_active( void )
{
    bool active;
    portENTER_CRITICAL( &state_lock );
    active = NULL != worker_task;
    portEXIT_CRITICAL( &state_lock );
    return active;
}
