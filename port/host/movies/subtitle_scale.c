/* The cutscene subtitles' size and place (subtitle_scale.h): round 14. */
#include "subtitle_scale.h"

float khdays_subtitle_grow(float least_ink, float ink_height, float ink_width, float width)
{
    float grow;
    if (!(least_ink > 0.0f) || !(ink_height > 0.0f)) {
        return 1.0f;
    }
    grow = least_ink / ink_height;
    if (grow > 1.0f && ink_width > 0.0f && width > 0.0f) {
        const float fits = width / ink_width;
        if (fits < grow) {
            grow = fits;
        }
    }
    return grow > 1.0f ? grow : 1.0f;
}

void khdays_subtitle_place(float x, float y, float w, float h, float block_bottom, float picture_w, float picture_h,
                           float grow, float place[4])
{
    if (!(grow > 1.0f)) {
        place[0] = x;
        place[1] = y;
        place[2] = w;
        place[3] = h;
        return;
    }
    place[2] = w * grow;
    place[3] = h * grow;
    place[0] = x + w * 0.5f - place[2] * 0.5f;
    place[1] = block_bottom - (block_bottom - y) * grow;
    if (place[0] + place[2] > picture_w) {
        place[0] = picture_w - place[2];
    }
    if (place[1] + place[3] > picture_h) {
        place[1] = picture_h - place[3];
    }
    if (place[0] < 0.0f) {
        place[0] = 0.0f;
    }
    if (place[1] < 0.0f) {
        place[1] = 0.0f;
    }
}
