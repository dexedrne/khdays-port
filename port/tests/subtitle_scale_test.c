/* Round 14: the size and place the phone held upright gives a cutscene's subtitles (the mission
 * panel's text size, 56-64 pixels of glyph ink), against a video 1920 x 1080's file drawn in the
 * 2007 x 2853 window's 16:9 box (2007 x 1129): the theater's cell is 46 pixels tall with about 30 of
 * ink, the lines 51 apart. */
#include "../host/movies/subtitle_scale.h"
#include <math.h>
#include <stdio.h>

static int failed;
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) {                                                                                                    \
            fprintf(stderr, "%d: %s\n", __LINE__, #x);                                                                 \
            ++failed;                                                                                                  \
        }                                                                                                              \
    } while (0)
#define NEAR(a, b) CHECK(fabsf((a) - (b)) < 0.01f)

int main(void)
{
    const float k = 2007.0f / 1920.0f; /* the 16:9 box the subtitles are drawn in, in the window's pixels */
    const float ink_before = 30.0f * k;
    float place[4];
    float grow;

    /* the desktop, the landscape (least_ink 0), and no ink: the file's own size */
    NEAR(khdays_subtitle_grow(0.0f, ink_before, 400.0f * k, 2007.0f), 1.0f);
    NEAR(khdays_subtitle_grow(60.0f, 0.0f, 400.0f * k, 2007.0f), 1.0f);
    /* upright: 30 pixels of ink at 1920 become 60: twice */
    grow = khdays_subtitle_grow(60.0f, ink_before, 800.0f * k, 2007.0f);
    NEAR(grow, 60.0f / ink_before);
    NEAR(30.0f * k * grow, 60.0f); /* the ink drawn */
    /* a text already large enough is not changed */
    NEAR(khdays_subtitle_grow(60.0f, 70.0f, 800.0f, 2007.0f), 1.0f);
    /* the widest line the file has: 1200 of the picture's pixels would not fit twice, so the width says
     * how far it grows: 2007 / (1200 x k) */
    grow = khdays_subtitle_grow(60.0f, ink_before, 1200.0f * k, 2007.0f);
    NEAR(grow, 2007.0f / (1200.0f * k));
    CHECK(1200.0f * k * grow <= 2007.0f + 0.01f);
    /* narrower text than the room does not grow less than the height asks */
    NEAR(khdays_subtitle_grow(60.0f, ink_before, 200.0f * k, 2007.0f), 60.0f / ink_before);

    /* one row of a cue, the theater's places: x 764, y 956, 400 x 46, its own bottom 1002 of 1080 */
    khdays_subtitle_place(764.0f, 956.0f, 400.0f, 46.0f, 1002.0f, 1920.0f, 1080.0f, 2.0f, place);
    NEAR(place[2], 800.0f);
    NEAR(place[3], 92.0f);
    NEAR(place[0] + place[2] * 0.5f, 964.0f); /* its middle kept */
    NEAR(place[1] + place[3], 1002.0f);       /* its bottom kept: it grows up */
    /* a second row of the same cue, 905 above the one at 956: both grow up from the cue's bottom, the
     * rows 51 x 2 apart afterwards */
    {
        float top[4];
        khdays_subtitle_place(764.0f, 905.0f, 400.0f, 46.0f, 1002.0f, 1920.0f, 1080.0f, 2.0f, top);
        NEAR(top[3], 92.0f);
        NEAR((place[1] + place[3]) - (top[1] + top[3]), 102.0f);
    }
    /* kept inside the picture: a line at the top or the left edge, grown */
    khdays_subtitle_place(0.0f, 4.0f, 400.0f, 46.0f, 50.0f, 1920.0f, 1080.0f, 3.0f, place);
    CHECK(place[0] >= 0.0f && place[1] >= 0.0f);
    CHECK(place[0] + place[2] <= 1920.0f + 0.01f && place[1] + place[3] <= 1080.0f + 0.01f);
    /* not grown: exactly where it was */
    khdays_subtitle_place(764.0f, 956.0f, 400.0f, 46.0f, 1002.0f, 1920.0f, 1080.0f, 1.0f, place);
    NEAR(place[0], 764.0f);
    NEAR(place[1], 956.0f);
    NEAR(place[2], 400.0f);
    NEAR(place[3], 46.0f);

    if (failed != 0) {
        fprintf(stderr, "%d checks failed\n", failed);
        return 1;
    }
    printf("subtitle scale: all checks passed\n");
    return 0;
}
