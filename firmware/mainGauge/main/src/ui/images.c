#include "images.h"

const ext_img_desc_t images[11] = {
    { "center", &img_center },
    { "Right", &img_right },
    { "Left", &img_left },
    { "centerGlowRing", &img_center_glow_ring },
    { "mainGaugeBG", &img_main_gauge_bg },
    { "HighBeam", &img_high_beam },
    { "LowBeam", &img_low_beam },
    { "RunningLights", &img_running_lights },
    { "CruiseOn", &img_cruise_on },
    { "CruiseSet", &img_cruise_set },
    { "ParkBrake", &img_park_brake },
};