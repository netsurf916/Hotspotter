#pragma once

#include "app/app_descriptor.h"
#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define INTERNAL_STORAGE_ROOT "/internal"
#define PERSISTENT_KEY_MAX_BYTES 256U
#define PERSISTENT_RECORD_MAX_BYTES 16384U

typedef struct
{
    app_id_t app;
    uint32_t generation;
    const char *persistence_key;
} app_store_context_t;

esp_err_t persistent_store_init( void );
bool persistent_store_is_available( void );

esp_err_t system_store_write( const char *key, const void *data, size_t length );
esp_err_t system_store_read( const char *key, void *data, size_t capacity, size_t *length );
esp_err_t system_store_remove( const char *key );
bool system_store_exists( const char *key );

esp_err_t persistent_store_app_write( const char *persistence_key,
                                      const char *key,
                                      const void *data,
                                      size_t length );
esp_err_t persistent_store_app_read(
    const char *persistence_key, const char *key, void *data, size_t capacity, size_t *length );
esp_err_t persistent_store_app_remove( const char *persistence_key, const char *key );
bool persistent_store_app_exists( const char *persistence_key, const char *key );

esp_err_t app_store_context_current( app_store_context_t *context );
esp_err_t app_store_write_context( const app_store_context_t *context,
                                   const char *key,
                                   const void *data,
                                   size_t length );
esp_err_t app_store_read_context( const app_store_context_t *context,
                                  const char *key,
                                  void *data,
                                  size_t capacity,
                                  size_t *length );
esp_err_t app_store_remove_context( const app_store_context_t *context, const char *key );
bool app_store_exists_context( const app_store_context_t *context, const char *key );

esp_err_t app_store_write( const char *key, const void *data, size_t length );
esp_err_t app_store_read( const char *key, void *data, size_t capacity, size_t *length );
esp_err_t app_store_remove( const char *key );
bool app_store_exists( const char *key );
