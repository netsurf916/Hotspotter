#pragma once

#include "services/input/input.h"
#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

typedef enum
{
    APP_HOME = 0,
    APP_CAMERA,
    APP_COUNT,
} app_id_t;

typedef enum
{
    APP_PROBE_NONE = 0,
    APP_PROBE_STARTUP,
    APP_PROBE_HOTPLUG,
} app_probe_policy_t;

typedef enum
{
    APP_SERVICE_NONE = 0U,
    APP_SERVICE_NETWORK = 1U << 0,
    APP_SERVICE_STORAGE = 1U << 1,
    APP_SERVICE_GPS = 1U << 2,
    APP_SERVICE_AUDIO_CAPTURE = 1U << 3,
    APP_SERVICE_AUDIO_OUTPUT = 1U << 4,
} app_service_mask_t;

typedef enum
{
    APP_EVENT_ENTER = 0,
    APP_EVENT_ACTIVATE,
    APP_EVENT_INPUT,
    APP_EVENT_POLL,
    APP_EVENT_LEAVE,
} app_event_type_t;

typedef enum
{
    APP_RESULT_IGNORED = 0,
    APP_RESULT_HANDLED,
    APP_RESULT_REQUEST_EXIT,
} app_result_t;

typedef struct
{
    app_event_type_t type;
    int64_t now_us;
    bool activated;
    input_event_t input;
} app_event_t;

typedef app_result_t ( *app_handler_t )( const app_event_t *event );

typedef struct
{
    app_id_t id;
    const char *name;
    const char *persistence_key;
    app_probe_policy_t probe_policy;
    esp_err_t ( *probe )( void );
    bool requires_activation;
    bool inhibit_display_idle;
    app_service_mask_t services;
    app_handler_t runtime;
    esp_err_t ( *prepare_leave )( void );
} app_descriptor_t;
