#include "tabs.h"
#include "services/display/display.h"
#include "ui/text.h"
#include "ui/theme.h"
#define TAB_Y 30
#define TAB_HEIGHT 28
#define TAB_BG HOTSPOTTER_COLOR_SURFACE
#define TAB_ACTIVE HOTSPOTTER_COLOR_SURFACE_ALT
#define TAB_ACCENT HOTSPOTTER_COLOR_BORDER
#define TAB_TEXT HOTSPOTTER_COLOR_MUTED
#define TAB_TEXT_ACTIVE HOTSPOTTER_COLOR_BRAND_GREEN
void ui_tabs_draw( const char *const *a_labels, size_t a_count, size_t a_active )
{
    if( NULL == a_labels || 0U == a_count )
        return;
    int width = DISPLAY_WIDTH / (int)a_count;
    for( size_t index = 0U; index < a_count; ++index )
    {
        int x = (int)index * width;
        int actual_width = index + 1U == a_count ? DISPLAY_WIDTH - x : width;
        display_fill_rect(
            x, TAB_Y, actual_width, TAB_HEIGHT, index == a_active ? TAB_ACTIVE : TAB_BG );
        if( index == a_active )
            display_fill_rect( x, TAB_Y + TAB_HEIGHT - 3, actual_width, 3, TAB_ACCENT );
        ui_draw_text( x + 10,
                      TAB_Y + 9,
                      a_labels[ index ],
                      index == a_active ? TAB_TEXT_ACTIVE : TAB_TEXT,
                      1U );
    }
}
size_t ui_tabs_hit( size_t a_count, uint16_t a_x, uint16_t a_y )
{
    if( 0U == a_count || a_y < TAB_Y || a_y >= TAB_Y + TAB_HEIGHT )
        return a_count;
    size_t index = (size_t)a_x * a_count / DISPLAY_WIDTH;
    return index < a_count ? index : a_count;
}
