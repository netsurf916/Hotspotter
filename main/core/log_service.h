#pragma once

#include "event.h"
#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LOG_HISTORY_CAPACITY 64U
#define LOG_COMPONENT_MAX 24U
#define LOG_MESSAGE_MAX 96U

typedef enum
{
    LOG_DEBUG = 0,
    LOG_INFO,
    LOG_WARNING,
    LOG_ERROR
} log_level_t;

typedef struct
{
    int64_t monotonic_us;
    log_level_t level;
    char component[ LOG_COMPONENT_MAX ];
    char message[ LOG_MESSAGE_MAX ];
} log_entry_t;

esp_err_t log_service_init( void );
void log_service_write( log_level_t level, const char *component, const char *message );
/* Drain queued persistence work from a safe polling context; producers never perform SD I/O. */
void log_service_poll( void );
void log_service_flush( void );
size_t log_service_history_count( void );
bool log_service_history_get( size_t newest_index, log_entry_t *entry );
