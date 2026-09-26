#include "button.h"
#include "services/display/display.h"
#include "ui/text.h"
#include "ui/theme.h"
#define BUTTON_BG HOTSPOTTER_COLOR_SURFACE_ALT
#define BUTTON_BG_DISABLED HOTSPOTTER_COLOR_SURFACE
#define BUTTON_TEXT HOTSPOTTER_COLOR_BRAND_GREEN
#define BUTTON_TEXT_DISABLED HOTSPOTTER_COLOR_MUTED
#define BUTTON_BORDER HOTSPOTTER_COLOR_BORDER
void ui_button_draw( const ui_button_t *a_button )
{
    if( NULL == a_button )
        return;
    display_fill_rect( a_button->x,
                       a_button->y,
                       a_button->width,
                       a_button->height,
                       a_button->enabled ? BUTTON_BG : BUTTON_BG_DISABLED );
    if( a_button->enabled )
    {
        display_fill_rect( a_button->x, a_button->y, a_button->width, 2, BUTTON_BORDER );
        display_fill_rect(
            a_button->x, a_button->y + a_button->height - 2, a_button->width, 2, BUTTON_BORDER );
    }
    if( NULL != a_button->label )
        ui_draw_text( a_button->x + 8,
                      a_button->y + 9,
                      a_button->label,
                      a_button->enabled ? BUTTON_TEXT : BUTTON_TEXT_DISABLED,
                      1U );
}
bool ui_button_hit( const ui_button_t *a_button, uint16_t a_x, uint16_t a_y )
{
    return NULL != a_button && a_button->enabled && a_x >= a_button->x &&
           a_x < a_button->x + a_button->width && a_y >= a_button->y &&
           a_y < a_button->y + a_button->height;
}
