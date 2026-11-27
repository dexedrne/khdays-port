#include "../host/app/mobile_touch.h"
#include "../host/app/profile.h"
#include <stdlib.h>

static SDL_Renderer *renderer;
static KhdaysProfile profile = {.video = {.touch_size = 100, .touch_opacity = 50},
                                .enh = {.analog_camera = 1, .analog_movement = 1}};
const KhdaysProfile *khdays_devices_profile(void) { return &profile; }
/* the Screen key's request for the lower-screen view (host/app/devices.c in the game) */
static int view_requests;
void khdays_devices_request_lower_view(void) { ++view_requests; }
static unsigned finger(SDL_EventType type, SDL_FingerID id, float x, float y, bool pad)
{
    SDL_Event e = {0};
    e.type = type;
    e.tfinger.fingerID = id;
    e.tfinger.x = x / 512;
    e.tfinger.y = y / 384;
    khdays_mobile_finger(&e, renderer, !pad);
    KhdaysInputSnapshot snapshot = {0};
    khdays_mobile_snapshot(&snapshot);
    return snapshot.ds_buttons;
}
int main(void)
{
    SDL_Window *window;
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    if (!SDL_Init(SDL_INIT_VIDEO) || !SDL_CreateWindowAndRenderer("test", 512, 384, 0, &window, &renderer))
        return 1;
    SDL_SetRenderLogicalPresentation(renderer, 256, 384, SDL_LOGICAL_PRESENTATION_STRETCH);
    khdays_mobile_stylus_rect(renderer, (SDL_FRect){0, 192, 256, 192});
    /* The four touch directions feed the DS outside the field, and the command deck in field control. */
    profile.video.touch_dpad = 1;
    profile.enh.dpad_command_menu = 1;
    const struct { int x, y, action; unsigned menu; } directions[] = {
        {91, 88, KHDAYS_ACT_UP, KHDAYS_ACTION_MENU_UP}, {91, 197, KHDAYS_ACT_DOWN, KHDAYS_ACTION_MENU_DOWN},
        {36, 143, KHDAYS_ACT_LEFT, KHDAYS_ACTION_MENU_LEFT}, {145, 143, KHDAYS_ACT_RIGHT, KHDAYS_ACTION_MENU_RIGHT}};
    for (int i = 0; i < (int)SDL_arraysize(directions); ++i) {
        const unsigned bit = 1u << directions[i].action;
        if (finger(SDL_EVENT_FINGER_DOWN, 1, directions[i].x, directions[i].y, false) != bit) return 1;
        KhdaysInputSnapshot held = {0};
        khdays_mobile_snapshot(&held);
        if (held.actions != directions[i].menu || held.ds_buttons_field || held.move_x || held.move_y) return 1;
        if (finger(SDL_EVENT_FINGER_UP, 1, directions[i].x, directions[i].y, false)) return 1;
    }
    /* The down key overlaps the lower screen. A separate pen can drag across that key. */
    const unsigned down = 1u << KHDAYS_ACT_DOWN;
    if (finger(SDL_EVENT_FINGER_DOWN, 1, 91, 197, false) != down) return 1;
    KhdaysInputSnapshot pen = {0};
    khdays_mobile_snapshot(&pen);
    if (pen.touching) return 1;
    if (finger(SDL_EVENT_FINGER_DOWN, 2, 256, 240, false) != down ||
        finger(SDL_EVENT_FINGER_MOTION, 2, 90, 198, false) != down) return 1;
    khdays_mobile_snapshot(&pen);
    if (!pen.touching || pen.touch_x != 45 || pen.touch_y != 6 || pen.actions != KHDAYS_ACTION_MENU_DOWN) return 1;
    if (finger(SDL_EVENT_FINGER_UP, 1, 91, 197, false)) return 1;
    SDL_zero(pen);
    khdays_mobile_snapshot(&pen);
    if (!pen.touching || pen.actions || pen.touch_x != 45 || pen.touch_y != 6) return 1;
    finger(SDL_EVENT_FINGER_UP, 2, 90, 198, false);
    /* Holding the deck direction must not consume the same direction from a separate movement finger. */
    finger(SDL_EVENT_FINGER_DOWN, 1, 145, 143, false);
    finger(SDL_EVENT_FINGER_DOWN, 2, 35, 310, false);
    finger(SDL_EVENT_FINGER_MOTION, 2, 75, 310, false);
    KhdaysInputSnapshot both = {0};
    khdays_mobile_snapshot(&both);
    if (both.actions != KHDAYS_ACTION_MENU_RIGHT || both.ds_buttons_field != (1u << KHDAYS_ACT_RIGHT) ||
        both.move_x <= 0) return 1;
    khdays_mobile_reset();
    profile.enh.dpad_command_menu = 0;
    finger(SDL_EVENT_FINGER_DOWN, 1, 36, 143, false);
    if (finger(SDL_EVENT_FINGER_MOTION, 1, 145, 143, false) != (1u << KHDAYS_ACT_RIGHT)) return 1;
    KhdaysInputSnapshot ds = {0};
    khdays_mobile_snapshot(&ds);
    if (ds.ds_buttons_field != ds.ds_buttons || ds.actions) return 1;
    if (finger(SDL_EVENT_FINGER_CANCELED, 1, 145, 143, false)) return 1;
    profile.video.touch_dpad = 0;
    if (finger(SDL_EVENT_FINGER_DOWN, 1, 145, 143, false)) return 1;
    khdays_mobile_reset();
    khdays_mobile_draw(renderer);
    if (!khdays_mobile_settings_at(window, 115, 107) || khdays_mobile_settings_at(window, 449, 225)) return 1;
    unsigned a = 1u << KHDAYS_ACT_A, right = 1u << KHDAYS_ACT_RIGHT;
    if (finger(SDL_EVENT_FINGER_DOWN, 1, 449, 225, false) != a ||
        finger(SDL_EVENT_FINGER_DOWN, 2, 35, 310, false) != a ||
        finger(SDL_EVENT_FINGER_MOTION, 2, 75, 310, false) != (a | right) ||
        finger(SDL_EVENT_FINGER_CANCELED, 1, 449, 225, false) != right)
        return 1;
    khdays_mobile_reset();
    /* A right-hand drag, left-hand drift and a face-button slide can coexist. */
    finger(SDL_EVENT_FINGER_DOWN, 1, 345, 80, false);
    finger(SDL_EVENT_FINGER_MOTION, 1, 369, 70, false);
    finger(SDL_EVENT_FINGER_DOWN, 2, 140, 70, false);
    finger(SDL_EVENT_FINGER_MOTION, 2, 144, 72, false);
    finger(SDL_EVENT_FINGER_DOWN, 3, 449, 225, false);
    if (finger(SDL_EVENT_FINGER_MOTION, 3, 391, 282, false) != (1u << KHDAYS_ACT_B)) return 1;
    KhdaysInputSnapshot axes = {0};
    khdays_mobile_snapshot(&axes);
    if (axes.camera_x <= 0 || axes.camera_y <= 0 || axes.move_x || axes.move_y) return 1;
    finger(SDL_EVENT_FINGER_CANCELED, 1, 369, 70, false);
    finger(SDL_EVENT_FINGER_MOTION, 2, 170, 70, false);
    SDL_zero(axes);
    khdays_mobile_snapshot(&axes);
    if (axes.camera_x || axes.camera_y || axes.move_x <= 0 || axes.move_x >= 32767) return 1;
    khdays_mobile_reset();
    /* the Screen key (sixth from the right in the bottom row): no DS button, one request for the view
     * at the press, none while held or at the lift */
    if (view_requests != 0 || finger(SDL_EVENT_FINGER_DOWN, 4, 201, 351, false) != 0 || view_requests != 1 ||
        finger(SDL_EVENT_FINGER_MOTION, 4, 203, 351, false) != 0 || finger(SDL_EVENT_FINGER_UP, 4, 203, 351, false) != 0 ||
        view_requests != 1)
        return 1;
    khdays_mobile_reset();
    if (finger(SDL_EVENT_FINGER_DOWN, 3, 120, 210, true))
        return 1;
    KhdaysInputSnapshot snapshot = {0};
    khdays_mobile_snapshot(&snapshot);
    if (!snapshot.touching || snapshot.touch_x != 60 || snapshot.touch_y != 18)
        return 1;
    khdays_mobile_reset();
    /* The inset and full-size view can coexist. A second finger cannot move or inherit a drag. */
    khdays_mobile_stylus_page(renderer, (SDL_FRect){96, 32, 64, 48}, 6);
    finger(SDL_EVENT_FINGER_DOWN, 1, 224, 44, false);
    finger(SDL_EVENT_FINGER_DOWN, 2, 120, 210, true);
    SDL_zero(snapshot);
    khdays_mobile_snapshot(&snapshot);
    if (!snapshot.touching || snapshot.touch_x != 64 || snapshot.touch_y != 48)
        return 1;
    finger(SDL_EVENT_FINGER_MOTION, 1, 256, 56, false);
    SDL_zero(snapshot);
    khdays_mobile_snapshot(&snapshot);
    if (!snapshot.touching || snapshot.touch_x != 128 || snapshot.touch_y != 96)
        return 1;
    finger(SDL_EVENT_FINGER_UP, 1, 256, 56, false);
    finger(SDL_EVENT_FINGER_MOTION, 2, 130, 215, true);
    SDL_zero(snapshot);
    khdays_mobile_snapshot(&snapshot);
    if (snapshot.touching)
        return 1;
    finger(SDL_EVENT_FINGER_DOWN, 3, 192, 32, true);
    SDL_zero(snapshot);
    khdays_mobile_snapshot(&snapshot);
    if (snapshot.touching)
        return 1;
    khdays_mobile_stylus_page(renderer, (SDL_FRect){0}, 0);
    khdays_mobile_reset();
    /* Fill crops 96 logical rows from each end of this presentation. */
    SDL_SetRenderLogicalPresentation(renderer, 256, 384, SDL_LOGICAL_PRESENTATION_OVERSCAN);
    khdays_mobile_stylus_rect(renderer, (SDL_FRect){16, 160, 128, 96});
    finger(SDL_EVENT_FINGER_DOWN, 4, 96, 176, true);
    SDL_zero(snapshot);
    khdays_mobile_snapshot(&snapshot);
    if (!snapshot.touching || snapshot.touch_x != 64 || snapshot.touch_y != 48)
        return 1;
    khdays_mobile_reset();
    SDL_SetRenderLogicalPresentation(renderer, 256, 384, SDL_LOGICAL_PRESENTATION_STRETCH);
    khdays_mobile_stylus_rect(renderer, (SDL_FRect){0, 192, 256, 192});
    /* a turned phone (khdays_mobile_relaid): a held key stays held and the stick keeps its direction,
     * also when its finger next reports from a different place (the turned window's coordinates); a
     * finger that was the stylus is let go */
    if (finger(SDL_EVENT_FINGER_DOWN, 1, 449, 225, false) != a ||
        finger(SDL_EVENT_FINGER_DOWN, 2, 35, 310, false) != a ||
        finger(SDL_EVENT_FINGER_MOTION, 2, 75, 310, false) != (a | right) ||
        finger(SDL_EVENT_FINGER_DOWN, 3, 120, 210, false) != (a | right))
        return 1;
    SDL_zero(snapshot);
    khdays_mobile_snapshot(&snapshot);
    if (!snapshot.touching)
        return 1;
    khdays_mobile_relaid();
    khdays_mobile_relaid(); /* (a turn comes as several events) */
    SDL_zero(snapshot);
    khdays_mobile_snapshot(&snapshot);
    if (snapshot.ds_buttons != (a | right) || snapshot.touching)
        return 1;
    if (finger(SDL_EVENT_FINGER_MOTION, 2, 300, 40, false) != (a | right) ||
        finger(SDL_EVENT_FINGER_MOTION, 2, 300 - 40, 40, false) != a ||
        finger(SDL_EVENT_FINGER_UP, 2, 260, 40, false) != a || finger(SDL_EVENT_FINGER_UP, 1, 449, 225, false) != 0)
        return 1;
    khdays_mobile_reset();
    /* the top of what a finger plays with (khdays_mobile_keys_top): above it, across the whole width, a
     * finger is no key and not the stick (it is the stylus where the lower screen is); below it there
     * are keys */
    {
        const float keys_top = khdays_mobile_keys_top(window);
        SDL_Rect safe;
        int pressed_below = 0;
        if (!khdays_mobile_safe(window, &safe) || keys_top <= safe.y || keys_top >= safe.y + safe.h)
            return 1;
        khdays_mobile_stylus_rect(renderer, (SDL_FRect){0, 0, 256, 384}); /* the whole window is the stylus's */
        for (float x = 1; x < 512; x += 3) {
            KhdaysInputSnapshot above = {0};
            if (finger(SDL_EVENT_FINGER_DOWN, 7, x, keys_top - 1, false) != 0)
                return 1;
            khdays_mobile_snapshot(&above);
            if (!above.touching)
                return 1;
            finger(SDL_EVENT_FINGER_UP, 7, x, keys_top - 1, false);
            for (float y = keys_top + 3; y < safe.y + safe.h; y += 9) {
                KhdaysInputSnapshot below = {0};
                pressed_below |= finger(SDL_EVENT_FINGER_DOWN, 8, x, y, false) != 0;
                khdays_mobile_snapshot(&below);
                finger(SDL_EVENT_FINGER_UP, 8, x, y, false);
            }
        }
        if (!pressed_below)
            return 1;
        khdays_mobile_stylus_rect(renderer, (SDL_FRect){0, 192, 256, 192});
    }
    khdays_mobile_reset();
    const int screens[][2] = {{2853, 2007}, {2007, 2853}, {393, 852}, {1320, 2868}, {2868, 1320}};
    for (size_t i = 0; i < SDL_arraysize(screens); ++i) {
        int w = screens[i][0], h = screens[i][1];
        if (!SDL_SetWindowSize(window, w, h))
            return 1;
        SDL_PumpEvents();
        SDL_Rect safe = {43, 25, w - 55, h - 50};
        for (int side = 0; side < 2; ++side) {
            int lw = side ? 512 : 256, lh = side ? 192 : 384;
            SDL_SetRenderLogicalPresentation(renderer, lw, lh, SDL_LOGICAL_PRESENTATION_LETTERBOX);
            khdays_mobile_view(renderer, safe, lw, lh);
            float left, top, right_edge, bottom;
            SDL_RenderCoordinatesToWindow(renderer, 0, 0, &left, &top);
            SDL_RenderCoordinatesToWindow(renderer, lw, lh, &right_edge, &bottom);
            float pixel = SDL_max((right_edge - left) / lw, (bottom - top) / lh);
            if (left < safe.x - pixel || top < safe.y - pixel || right_edge > safe.x + safe.w + pixel ||
                bottom > safe.y + safe.h + pixel || right_edge <= left || bottom <= top)
                return 1;
            /* upright (khdays_mobile_view_at, `top`): at the safe area's top, never above it, and either
             * as wide as the safe area or as tall */
            khdays_mobile_view_at(renderer, safe, lw, lh, true);
            SDL_RenderCoordinatesToWindow(renderer, 0, 0, &left, &top);
            SDL_RenderCoordinatesToWindow(renderer, lw, lh, &right_edge, &bottom);
            pixel = SDL_max((right_edge - left) / lw, (bottom - top) / lh);
            if (top < safe.y - 0.01f || top > safe.y + pixel || left < safe.x - pixel ||
                right_edge > safe.x + safe.w + pixel || bottom > safe.y + safe.h + 0.01f ||
                (right_edge - left < safe.w - 2 * pixel && bottom - top < safe.h - 2 * pixel))
                return 1;
        }
    }
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
