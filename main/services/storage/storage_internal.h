/**
    storage_internal.h : Hotspotter SD storage arbitration
    Description: Private filesystem/raw-media arbitration shared by storage implementation units.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define STORAGE_WAIT_FOREVER UINT32_MAX

bool storage_io_acquire( uint32_t a_timeout_ms );
void storage_io_release( void );
