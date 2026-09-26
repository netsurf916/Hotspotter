#include "app_session.h"

#include "memory_manager.h"
#include "platform.h"
#include "services/display/display_idle.h"
#include "services/network/network.h"
#include "services/storage/storage.h"
#include "esp_log.h"
#include "esp_timer.h"

#define RESOURCE_PROBE_INTERVAL_US 1000000LL

static const char *TAG = "app_session";
static const app_descriptor_t *current_app;
static uint32_t generation;
static int64_t last_resource_probe_us;
static bool close_in_progress;
static bool ready_to_reclaim;
static bool activated;
static bool exit_requested;

static bool service_providers_ready( app_service_mask_t services )
{
    const uint32_t supported = APP_SERVICE_NETWORK | APP_SERVICE_STORAGE | APP_SERVICE_GPS |
                               APP_SERVICE_AUDIO_CAPTURE | APP_SERVICE_AUDIO_OUTPUT;
    const uint32_t requested = (uint32_t)services;
    if( requested & ~supported )
        return false;

    return ( !( requested & APP_SERVICE_NETWORK ) ||
             platform_service_ready( PLATFORM_SERVICE_NETWORK ) ) &&
           ( !( requested & APP_SERVICE_STORAGE ) ||
             platform_service_ready( PLATFORM_SERVICE_STORAGE ) ) &&
           ( !( requested & APP_SERVICE_GPS ) || platform_service_ready( PLATFORM_SERVICE_GPS ) ) &&
           ( !( requested & APP_SERVICE_AUDIO_CAPTURE ) ||
             platform_service_ready( PLATFORM_SERVICE_AUDIO_CAPTURE ) ) &&
           ( !( requested & APP_SERVICE_AUDIO_OUTPUT ) ||
             platform_service_ready( PLATFORM_SERVICE_AUDIO_OUTPUT ) );
}

static bool service_requirements_available( app_service_mask_t services )
{
    if( !service_providers_ready( services ) )
        return false;
    if( ( services & APP_SERVICE_STORAGE ) && storage_ensure_available() != ESP_OK )
        return false;
    return true;
}

static void request_network_if_needed( void )
{
    if( !current_app || !( current_app->services & APP_SERVICE_NETWORK ) )
        return;

    network_status_t status;
    if( !network_status_get( &status ) )
        return;
    if( status.state == NETWORK_CONNECTED || status.state == NETWORK_CONNECTING )
        return;

    esp_err_t result = network_connect();
    if( result != ESP_OK && result != ESP_ERR_NOT_FOUND )
        ESP_LOGW( TAG, "could not request network connectivity: %s", esp_err_to_name( result ) );
}

esp_err_t app_session_init( void )
{
    return memory_manager_init();
}

bool app_session_available( const app_descriptor_t *app )
{
    if( !app || app->id < APP_HOME || app->id >= APP_COUNT || !app->runtime )
        return false;
    if( app->probe_policy != APP_PROBE_NONE && app->probe && app->probe() != ESP_OK )
        return false;
    return service_requirements_available( app->services );
}

app_result_t app_session_dispatch( app_event_type_t type, const input_event_t *input )
{
    if( !current_app || !current_app->runtime )
        return APP_RESULT_IGNORED;

    app_event_t event = {
        .type = type,
        .now_us = esp_timer_get_time(),
        .activated = activated,
        .input = { .type = INPUT_NONE, .value = 0 },
    };
    if( input )
        event.input = *input;
    return current_app->runtime( &event );
}

app_result_t app_session_activate( void )
{
    if( !current_app )
        return APP_RESULT_IGNORED;
    if( activated )
        return APP_RESULT_HANDLED;
    activated = true;
    return app_session_dispatch( APP_EVENT_ACTIVATE, NULL );
}

bool app_session_activated( void )
{
    return current_app && activated;
}

esp_err_t app_session_begin( const app_descriptor_t *app )
{
    if( !app || app->id < APP_HOME || app->id >= APP_COUNT || !app->runtime )
        return ESP_ERR_INVALID_ARG;
    if( current_app )
        return current_app == app ? ESP_OK : ESP_ERR_INVALID_STATE;
    if( !app_session_available( app ) )
        return ESP_ERR_NOT_FOUND;

    current_app = app;
    close_in_progress = false;
    ready_to_reclaim = false;
    activated = !app->requires_activation;
    exit_requested = false;
    last_resource_probe_us = esp_timer_get_time();
    if( ++generation == 0U )
        ++generation;

    esp_err_t idle_result = display_idle_set_inhibited( app->inhibit_display_idle );
    if( idle_result != ESP_OK )
        ESP_LOGW( TAG, "could not apply display idle policy: %s", esp_err_to_name( idle_result ) );

    request_network_if_needed();

    app_result_t result = app_session_dispatch( APP_EVENT_ENTER, NULL );
    if( result == APP_RESULT_REQUEST_EXIT )
    {
        exit_requested = true;
        app_session_end();
        if( !current_app )
            return ESP_ERR_INVALID_STATE;

        ESP_LOGW( TAG,
                  "%s requested exit during entry but could not quiesce yet; close will be retried",
                  current_app->name );
    }
    return ESP_OK;
}

void app_session_poll( void )
{
    if( !current_app || close_in_progress )
        return;

    if( exit_requested )
    {
        app_session_end();
        return;
    }

    if( !service_providers_ready( current_app->services ) )
    {
        ESP_LOGW( TAG, "required service provider lost; ending %s", current_app->name );
        app_session_end();
        return;
    }

    int64_t now_us = esp_timer_get_time();
    if( now_us - last_resource_probe_us >= RESOURCE_PROBE_INTERVAL_US )
    {
        last_resource_probe_us = now_us;
        if( current_app->services & APP_SERVICE_NETWORK )
            request_network_if_needed();
        if( ( current_app->services & APP_SERVICE_STORAGE ) && storage_probe_card() != ESP_OK )
        {
            ESP_LOGW( TAG, "required storage media lost; ending %s", current_app->name );
            app_session_end();
            if( !current_app )
                (void)storage_ensure_available();
        }
    }
}

const app_descriptor_t *app_session_current( void )
{
    return current_app;
}

uint32_t app_session_generation( void )
{
    return generation;
}

static memory_owner_t current_owner( void )
{
    return memory_manager_app_owner( current_app ? current_app->id : APP_COUNT );
}

void *app_session_calloc( size_t count, size_t size )
{
    return current_app ? memory_manager_calloc( current_owner(), count, size ) : NULL;
}

void *app_session_resize( void *pointer, size_t count, size_t size )
{
    return current_app ? memory_manager_resize( current_owner(), pointer, count, size ) : NULL;
}

bool app_session_free( void *pointer )
{
    return current_app && memory_manager_free( current_owner(), pointer );
}

size_t app_session_bytes( void )
{
    return current_app ? memory_manager_app_stats( current_app->id ).current_bytes : 0U;
}

void *app_session_operation_calloc( uint16_t operation, size_t count, size_t size )
{
    if( !current_app )
        return NULL;
    return memory_manager_calloc(
        memory_manager_operation_owner( current_app->id, operation ), count, size );
}

void *app_session_operation_resize( uint16_t operation, void *pointer, size_t count, size_t size )
{
    if( !current_app )
        return NULL;
    return memory_manager_resize(
        memory_manager_operation_owner( current_app->id, operation ), pointer, count, size );
}

bool app_session_operation_free( uint16_t operation, void *pointer )
{
    return current_app &&
           memory_manager_free( memory_manager_operation_owner( current_app->id, operation ),
                                pointer );
}

size_t app_session_operation_release( uint16_t operation )
{
    return current_app ? memory_manager_release_operation( current_app->id, operation ) : 0U;
}

esp_err_t app_session_prepare_close( void )
{
    if( !current_app )
        return ESP_ERR_INVALID_STATE;
    if( ready_to_reclaim )
        return ESP_OK;
    if( close_in_progress )
        return ESP_ERR_INVALID_STATE;

    close_in_progress = true;
    if( current_app->prepare_leave )
    {
        esp_err_t result = current_app->prepare_leave();
        if( result != ESP_OK )
        {
            close_in_progress = false;
            if( result != ESP_ERR_INVALID_STATE )
                ESP_LOGW(
                    TAG, "%s vetoed close: %s", current_app->name, esp_err_to_name( result ) );
            return result;
        }
    }

    (void)app_session_dispatch( APP_EVENT_LEAVE, NULL );
    ready_to_reclaim = true;
    return ESP_OK;
}

void app_session_abort_close( void )
{
    if( ready_to_reclaim )
    {
        ESP_LOGW( TAG, "close already prepared; refusing unsafe abort" );
        return;
    }
    close_in_progress = false;
}

bool app_session_ready_to_reclaim( void )
{
    return current_app && ready_to_reclaim;
}

void app_session_commit_close( void )
{
    if( !current_app || !ready_to_reclaim )
    {
        ESP_LOGE( TAG, "refusing to reclaim an application that has not quiesced" );
        return;
    }

    app_id_t app = current_app->id;
    size_t reclaimed = memory_manager_release_app( app );
    if( reclaimed )
        ESP_LOGI( TAG, "reclaimed %u bytes from %s", (unsigned)reclaimed, current_app->name );

    (void)display_idle_set_inhibited( false );
    current_app = NULL;
    close_in_progress = false;
    ready_to_reclaim = false;
    activated = false;
    exit_requested = false;
    last_resource_probe_us = 0;
}

void app_session_end( void )
{
    if( !current_app )
        return;
    if( app_session_prepare_close() == ESP_OK )
        app_session_commit_close();
}
