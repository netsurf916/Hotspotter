#pragma once

#include "esp_err.h"
#include <stdbool.h>

typedef enum
{
    NOTIFICATION_INFO = 0,
    NOTIFICATION_WARNING,
    NOTIFICATION_ERROR,
    NOTIFICATION_NETWORK_LOST,
    NOTIFICATION_STORAGE_LOST,
    NOTIFICATION_CAMERA,
    NOTIFICATION_MOTION,
    NOTIFICATION_DOORBELL,
    NOTIFICATION_STREAM_FAILURE,
    NOTIFICATION_TYPE_COUNT,
} notification_type_t;

typedef struct
{
    notification_type_t type;
    const char *name;
    char morse_character;
} notification_descriptor_t;

esp_err_t notification_init( void );
const notification_descriptor_t *notification_descriptor( notification_type_t type );
bool notification_emit( notification_type_t type );
