/**
    serial_control.h : Line-based command control over the USB Serial/JTAG port
    Description: Lets a host drive and inspect a connected Hotspotter for testing: switch views,
                 inject touch, trackball and keyboard input, capture the screen, and run
                 commands that services register. Lines are read on a small task and executed
                 on the main task by serial_control_poll(), so commands follow the same rules
                 as real input.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "esp_err.h"

#include <stdbool.h>
#include <stddef.h>

/** Longest accepted command line, excluding the terminator. */
#define SERIAL_CONTROL_LINE_MAX 160U
/** Most words passed to one handler; later words are dropped. */
#define SERIAL_CONTROL_ARG_MAX 8U
/** Prefix of every reply line. */
#define SERIAL_CONTROL_PREFIX "hs> "

/** Command handler; runs on the main task and must not block. */
typedef void ( *serial_control_handler_t )( int a_argc, char *const a_argv[] );

/** @brief Install the USB Serial/JTAG receive path and start the line reader. */
esp_err_t serial_control_init( void );

/**
 * @brief Register a command.
 * @param a_name First word of the command line; the pointer is retained.
 * @param a_usage One-line usage shown by help; the pointer is retained.
 * @return ESP_ERR_INVALID_STATE for a duplicate name, ESP_ERR_NO_MEM when the table is full.
 */
esp_err_t serial_control_register( const char *a_name,
                                   const char *a_usage,
                                   serial_control_handler_t a_handler );

/** @brief Run queued command lines; call from the main task loop. */
void serial_control_poll( void );

/** @brief Print one reply line prefixed with SERIAL_CONTROL_PREFIX. */
void serial_control_reply( const char *a_format, ... ) __attribute__( ( format( printf, 1, 2 ) ) );

/**
 * @brief Write raw bytes straight to the USB Serial/JTAG port, bypassing the console.
 * @details Used for bulk replies such as screen captures; blocks up to a_timeout_ms per call.
 * @return Bytes written.
 */
size_t serial_control_write_raw( const void *a_data, size_t a_length, unsigned a_timeout_ms );
