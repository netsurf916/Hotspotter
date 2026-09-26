#pragma once

#include "app_descriptor.h"
#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

esp_err_t app_session_init( void );
bool app_session_available( const app_descriptor_t *app );
esp_err_t app_session_begin( const app_descriptor_t *app );
app_result_t app_session_dispatch( app_event_type_t type, const input_event_t *input );
app_result_t app_session_activate( void );
bool app_session_activated( void );
void app_session_poll( void );
const app_descriptor_t *app_session_current( void );
uint32_t app_session_generation( void );

void *app_session_calloc( size_t count, size_t size );
void *app_session_resize( void *pointer, size_t count, size_t size );
bool app_session_free( void *pointer );
size_t app_session_bytes( void );

void *app_session_operation_calloc( uint16_t operation, size_t count, size_t size );
void *app_session_operation_resize( uint16_t operation, void *pointer, size_t count, size_t size );
bool app_session_operation_free( uint16_t operation, void *pointer );
size_t app_session_operation_release( uint16_t operation );

esp_err_t app_session_prepare_close( void );
void app_session_abort_close( void );
bool app_session_ready_to_reclaim( void );
void app_session_commit_close( void );
void app_session_end( void );
