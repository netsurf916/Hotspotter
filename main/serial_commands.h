/**
    serial_commands.h : Core serial control commands
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

/** @brief Register the core commands; call once after serial_control_init(). */
void serial_commands_register( void );
