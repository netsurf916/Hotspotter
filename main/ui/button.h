#pragma once
#include <stdbool.h>
#include <stdint.h>
typedef struct
{
    int x;
    int y;
    int width;
    int height;
    const char *label;
    bool enabled;
} ui_button_t;
void ui_button_draw( const ui_button_t *a_button );
bool ui_button_hit( const ui_button_t *a_button, uint16_t a_x, uint16_t a_y );
