#pragma once

#include <stddef.h>
#include <stdint.h>

#define UI_TABS_Y 212
#define UI_TABS_HEIGHT 28

void ui_tabs_draw( const char *const *a_labels, size_t a_count, size_t a_active );
size_t ui_tabs_hit( size_t a_count, uint16_t a_x, uint16_t a_y );
