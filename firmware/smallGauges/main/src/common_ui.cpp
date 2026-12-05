#include "common_ui.h"
#include "ST77916.h"

static bool s_headlights_prev = false;

void process_indicators(bool headlights_on)
{
    if (headlights_on == s_headlights_prev)
        return;

    Set_Backlight(headlights_on ? 60 : 100);
    s_headlights_prev = headlights_on;
}
