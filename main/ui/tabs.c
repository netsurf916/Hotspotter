#include "tabs.h"

#include "services/display/display.h"
#include "ui/text.h"
#include "ui/theme.h"

#define TAB_BG HOTSPOTTER_COLOR_SURFACE
#define TAB_ACTIVE HOTSPOTTER_COLOR_SURFACE_ALT
#define TAB_ACCENT HOTSPOTTER_COLOR_BRAND_GREEN_DARK
#define TAB_TEXT HOTSPOTTER_COLOR_MUTED
#define TAB_TEXT_ACTIVE HOTSPOTTER_COLOR_BRAND_GREEN

void ui_tabs_draw( const char *const *a_labels, size_t a_count, size_t a_active )
{
    if( NULL == a_labels || 0U == a_count )
        return;

    display_fill_rect( 0, UI_TABS_Y - 2, DISPLAY_WIDTH, 2, HOTSPOTTER_COLOR_BORDER );

    const int width = DISPLAY_WIDTH / (int)a_count;
    for( size_t index = 0U; index < a_count; ++index )
    {
        const int x = (int)index * width;
        const int actual_width = index + 1U == a_count ? DISPLAY_WIDTH - x : width;

        display_fill_rect(
            x, UI_TABS_Y, actual_width, UI_TABS_HEIGHT, index == a_active ? TAB_ACTIVE : TAB_BG );
        if( index == a_active )
            display_fill_rect( x, UI_TABS_Y, actual_width, 3, TAB_ACCENT );

        ui_draw_text( x + 10,
                      UI_TABS_Y + 10,
                      a_labels[ index ],
                      index == a_active ? TAB_TEXT_ACTIVE : TAB_TEXT,
                      1U );
    }
}

size_t ui_tabs_hit( size_t a_count, uint16_t a_x, uint16_t a_y )
{
    if( 0U == a_count || a_y < UI_TABS_Y || a_y >= UI_TABS_Y + UI_TABS_HEIGHT )
        return a_count;

    const size_t index = (size_t)a_x * a_count / DISPLAY_WIDTH;
    return index < a_count ? index : a_count;
}
