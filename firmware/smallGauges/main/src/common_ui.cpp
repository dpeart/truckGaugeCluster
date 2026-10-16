#include "common_ui.h"
#include "vcan_protocol.h"
#include "ST77916.h"

static uint16_t last_processed_digital_pins = 0x0000;

void process_indicators(uint16_t current_pins)
{
    // Determine current headlight state using your real bit masks
    bool headlights_now =
        (current_pins & VCAN_BIT(DIG_HEAD_HIGH)) ||
        (current_pins & VCAN_BIT(DIG_HEAD_LOW));

    // Determine previous headlight state
    bool headlights_prev =
        (last_processed_digital_pins & VCAN_BIT(DIG_HEAD_HIGH)) ||
        (last_processed_digital_pins & VCAN_BIT(DIG_HEAD_LOW));

    // Only update backlight if something changed
    if (headlights_now != headlights_prev)
    {
        if (headlights_now)
            Set_Backlight(60);
        else
            Set_Backlight(100);
    }

    last_processed_digital_pins = current_pins;
}
