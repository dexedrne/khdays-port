#include "mobile_touch.h"
#include "profile.h"
#include "devices.h"
#include <stdio.h>

static SDL_FRect window_stylus, window_page;
static float page_round;
static bool stylus_point(float x, float y, float *sx, float *sy)
{
    const SDL_FPoint p = {x, y};
    const bool page = window_stylus.w <= 0 || window_stylus.h <= 0 || !SDL_PointInRectFloat(&p, &window_stylus);
    const SDL_FRect *at = page ? &window_page : &window_stylus;
    if (at->w <= 0 || at->h <= 0 || !SDL_PointInRectFloat(&p, at))
        return false;
    *sx = SDL_min(255.f, (x - at->x) * 256 / at->w);
    *sy = SDL_min(191.f, (y - at->y) * 192 / at->h);
    if (page && page_round > 0) {
        float dx = SDL_max(0.f, page_round - SDL_min(*sx, 256 - *sx));
        float dy = SDL_max(0.f, page_round - SDL_min(*sy, 192 - *sy));
        return dx*dx + dy*dy <= page_round*page_round;
    }
    return true;
}

#ifdef KHDAYS_MOBILE_TEST
static int test_insets[4], test_insets_set;
#endif

bool khdays_mobile_safe(SDL_Window *w, SDL_Rect *safe)
{
    if (!SDL_GetWindowSafeArea(w, safe))
        return false;
#ifdef KHDAYS_MOBILE_TEST
    const char *insets = SDL_getenv("KHDAYS_MOBILE_INSETS");
    int l, t, r, b;
    if (test_insets_set) {
        /* the margins a test's script set while the game runs (a turned phone's: pad_script.h "safe=") */
        safe->x += test_insets[0];
        safe->y += test_insets[1];
        safe->w -= test_insets[0] + test_insets[2];
        safe->h -= test_insets[1] + test_insets[3];
    } else if (insets != NULL && SDL_sscanf(insets, "%d,%d,%d,%d", &l, &t, &r, &b) == 4) {
        safe->x += l;
        safe->y += t;
        safe->w -= l + r;
        safe->h -= t + b;
    }
#endif
    return true;
}

bool khdays_mobile_visible(SDL_Window *w, SDL_FRect *px, float *corner)
{
    static float corner_pt = -1;
    SDL_Rect safe;
    int ww = 0, wh = 0, pw = 0, ph = 0;
    if (corner_pt < 0) {
        const char *v = SDL_getenv("KHDAYS_HUD_CORNER");
        corner_pt = v != NULL && *v ? (float)SDL_atof(v) : 12.0f;
        corner_pt = corner_pt < 0 ? 0 : corner_pt > 80 ? 80 : corner_pt;
    }
    if (w == NULL || !khdays_mobile_safe(w, &safe) || safe.w <= 0 || safe.h <= 0 || !SDL_GetWindowSize(w, &ww, &wh) ||
        !SDL_GetWindowSizeInPixels(w, &pw, &ph) || ww <= 0 || wh <= 0 || pw <= 0 || ph <= 0)
        return false;
    {
        const float dx = (float)pw / (float)ww, dy = (float)ph / (float)wh, c = corner_pt * dx;
        const float x0 = SDL_max((float)safe.x * dx, c), y0 = SDL_max((float)safe.y * dy, c);
        const float x1 = SDL_min((float)(safe.x + safe.w) * dx, (float)pw - c);
        const float y1 = SDL_min((float)(safe.y + safe.h) * dy, (float)ph - c);
        if (x1 <= x0 || y1 <= y0)
            return false;
        *px = (SDL_FRect){x0, y0, x1 - x0, y1 - y0};
        if (corner != NULL)
            *corner = c;
    }
    return true;
}

SDL_FRect khdays_mobile_visible_output(SDL_Renderer *renderer)
{
    SDL_FRect vis = {0, 0, 0, 0};
    int w = 0, h = 0;
    SDL_GetCurrentRenderOutputSize(renderer, &w, &h);
    if (!khdays_mobile_visible(SDL_GetRenderWindow(renderer), &vis, NULL) || vis.x + vis.w > (float)w + 0.5f ||
        vis.y + vis.h > (float)h + 0.5f)
        vis = (SDL_FRect){0, 0, (float)w, (float)h};
    return vis;
}

#define OVERLAYS 24
static struct {
    char what[48];
    SDL_FRect px;
} overlays[OVERLAYS];
static int overlay_count;

void khdays_mobile_overlay_clear(void)
{
    overlay_count = 0;
}

void khdays_mobile_overlay_box(const char *what, SDL_FRect px)
{
    if (overlay_count < OVERLAYS && px.w > 0 && px.h > 0) {
        SDL_strlcpy(overlays[overlay_count].what, what, sizeof(overlays[0].what));
        overlays[overlay_count++].px = px;
    }
}

int khdays_mobile_overlay_count(void)
{
    return overlay_count;
}

const char *khdays_mobile_overlay(int i, SDL_FRect *px)
{
    if (i < 0 || i >= overlay_count)
        return NULL;
    *px = overlays[i].px;
    return overlays[i].what;
}

#ifdef KHDAYS_MOBILE_TEST
void khdays_mobile_test_insets(int left, int top, int right, int bottom)
{
    test_insets[0] = left;
    test_insets[1] = top;
    test_insets[2] = right;
    test_insets[3] = bottom;
    test_insets_set = 1;
}
#endif

bool khdays_mobile_portrait(SDL_Window *w)
{
    SDL_Rect safe;
    return khdays_mobile_safe(w, &safe) && safe.w > 0 && safe.h > safe.w;
}

#ifdef KHDAYS_MOBILE_TEST
int khdays_ios_layout(void)
{
    const char *v = SDL_getenv("KHDAYS_MOBILE_LAYOUT");
    return v != NULL ? SDL_atoi(v) : 2; /* as the phone: single screen unless chosen otherwise */
}

/* The picture rate's phone (mobile_touch.h): a screen of KHDAYS_TEST_SCREEN_HZ, else the one KHDAYS_SCREEN_LOCK=HZ
 * pretends (runtime/core/clock_sdl.c), else not known; the thermal state of KHDAYS_TEST_THERMAL until the pad
 * script says another; the display's rate only said. */
static int test_thermal = -1, test_slow_ms;

int khdays_ios_screen_most_hz(void)
{
    const char *v = SDL_getenv("KHDAYS_TEST_SCREEN_HZ");
    if (v == NULL) {
        v = SDL_getenv("KHDAYS_SCREEN_LOCK");
    }
    return v != NULL ? SDL_atoi(v) : 0;
}

int khdays_ios_thermal_state(void)
{
    if (test_thermal < 0) {
        const char *v = SDL_getenv("KHDAYS_TEST_THERMAL");
        test_thermal = v != NULL ? SDL_clamp(SDL_atoi(v), 0, 3) : 0;
    }
    return test_thermal;
}

void khdays_ios_picture_rate(int hz)
{
    fprintf(stderr, "test: the display asked for %d pictures a second\n", hz);
}

void khdays_mobile_test_thermal(int state)
{
    test_thermal = SDL_clamp(state, 0, 3);
}

void khdays_mobile_test_slow(int ms)
{
    test_slow_ms = ms < 0 ? 0 : ms;
}

int khdays_mobile_test_slow_ms(void)
{
    return test_slow_ms;
}
#endif

/* Fit the logical picture inside both its letterbox and the unobscured window. */
static char view_note[160] = "safe-area fit not run";
const char *khdays_mobile_view_note(void) { return view_note; }

/* Portrait: the picture at the top of the safe area, at the largest size that fits it (as wide as the
 * safe area when it is no taller than it), in the middle of its width. The free space is below it. */
static void view_top(SDL_Renderer *renderer, SDL_Rect safe, int w, int h, float x0, float y0, float x1, float y1)
{
    /* A viewport is in whole units (the picture's own dots at this size), so its place is right to
     * within one of them: its top is put at the first whole unit inside the safe area -- never under the
     * notch -- and its height fitted with that unit to spare, so its foot is inside too. */
    const float fit = SDL_min((x1 - x0) / w, (y1 - y0 - 1) / h);
    float left, top;
    if (fit <= 0)
        return;
    SDL_Rect viewport = {(int)SDL_roundf(((x0 + x1) / fit - w) / 2), (int)SDL_ceilf(y0 / fit - 0.01f), w, h};
    SDL_SetRenderScale(renderer, fit, fit);
    SDL_SetRenderViewport(renderer, &viewport);
    /* never left of or above the window itself (the rounding, with no margin there) */
    if (SDL_RenderCoordinatesToWindow(renderer, 0, 0, &left, &top) && (left < 0 || top < 0)) {
        viewport.x += left < 0;
        viewport.y += top < 0;
        SDL_SetRenderViewport(renderer, &viewport);
    }
    SDL_snprintf(view_note, sizeof(view_note), "safe area %d,%d %dx%d: at its top, fit %.3f, viewport %d,%d %dx%d",
                 safe.x, safe.y, safe.w, safe.h, (double)fit, viewport.x, viewport.y, viewport.w, viewport.h);
}

void khdays_mobile_view(SDL_Renderer *renderer, SDL_Rect safe, int w, int h)
{
    khdays_mobile_view_at(renderer, safe, w, h, false);
}

void khdays_mobile_view_at(SDL_Renderer *renderer, SDL_Rect safe, int w, int h, bool top)
{
    float x0, x1, y0, y1;
    SDL_snprintf(view_note, sizeof(view_note), "safe area %d,%d %dx%d: no fit needed", safe.x, safe.y, safe.w, safe.h);
    SDL_SetRenderViewport(renderer, NULL);
    SDL_SetRenderScale(renderer, 1, 1);
    if (!SDL_RenderCoordinatesFromWindow(renderer, safe.x, safe.y, &x0, &y0) ||
        !SDL_RenderCoordinatesFromWindow(renderer, safe.x + safe.w, safe.y + safe.h, &x1, &y1))
        return;
    if (top) {
        view_top(renderer, safe, w, h, x0, y0, x1, y1);
        return;
    }
    x0 = SDL_max(0, x0);
    y0 = SDL_max(0, y0);
    x1 = SDL_min(w, x1);
    y1 = SDL_min(h, y1);
    float fit = SDL_min((x1 - x0) / w, (y1 - y0) / h);
    if (fit <= 0 || fit >= 1)
        return;
    SDL_Rect viewport = {(int)SDL_roundf(((x0 + x1) / fit - w) / 2), (int)SDL_roundf(((y0 + y1) / fit - h) / 2), w, h};
    SDL_SetRenderScale(renderer, fit, fit);
    SDL_SetRenderViewport(renderer, &viewport);
    SDL_snprintf(view_note, sizeof(view_note), "safe area %d,%d %dx%d: fit %.3f, viewport %d,%d %dx%d", safe.x, safe.y,
                 safe.w, safe.h, (double)fit, viewport.x, viewport.y, viewport.w, viewport.h);
}

void khdays_mobile_stylus_window(SDL_FRect *at)
{
    *at = window_stylus;
}

static SDL_FRect window_rect(SDL_Renderer *renderer, SDL_FRect stylus_rect)
{
    SDL_FRect at = {0};
    if (stylus_rect.w > 0 && stylus_rect.h > 0) {
        float right, bottom;
        SDL_RenderCoordinatesToWindow(renderer, stylus_rect.x, stylus_rect.y, &at.x, &at.y);
        SDL_RenderCoordinatesToWindow(renderer, stylus_rect.x + stylus_rect.w, stylus_rect.y + stylus_rect.h, &right,
                                      &bottom);
        at.w = right - at.x;
        at.h = bottom - at.y;
    }
    return at;
}

void khdays_mobile_stylus_rect(SDL_Renderer *renderer, SDL_FRect rect)
{
    window_stylus = window_rect(renderer, rect);
}

void khdays_mobile_stylus_page(SDL_Renderer *renderer, SDL_FRect rect, float radius)
{
    window_page = window_rect(renderer, rect);
    page_round = radius;
}

enum { VIEW_KEY = -1, SETTINGS_KEY = -2 };
static struct Button {
    const char *label;
    int action;
    float x, y; /* cells from the near edge (negative = left), and from the bottom */
    unsigned menu_action; /* the command deck in field control */
} const buttons[] = {{"A", KHDAYS_ACT_A, 1.15f, 2.90f}, {"B", KHDAYS_ACT_B, 2.2f, 1.85f},
                     {"X", KHDAYS_ACT_X, 2.2f, 3.95f}, {"Y", KHDAYS_ACT_Y, 3.25f, 2.90f},
                     {"R", KHDAYS_ACT_R, .95f, 5.05f}, {"L", KHDAYS_ACT_L, -.95f, 5.05f},
                     {"Start", KHDAYS_ACT_START, 1, .6f}, {"Select", KHDAYS_ACT_SELECT, 0, .6f},
                     {"Screen", VIEW_KEY, -1, .6f}, {"Settings", SETTINGS_KEY, -2.1f, 5.05f},
                     {"^", KHDAYS_ACT_UP, -1.65f, 5.4f, KHDAYS_ACTION_MENU_UP},
                     {"v", KHDAYS_ACT_DOWN, -1.65f, 3.4f, KHDAYS_ACTION_MENU_DOWN},
                     {"<", KHDAYS_ACT_LEFT, -.65f, 4.4f, KHDAYS_ACTION_MENU_LEFT},
                     {">", KHDAYS_ACT_RIGHT, -2.65f, 4.4f, KHDAYS_ACTION_MENU_RIGHT}};
static int button_count(void)
{
    return (int)SDL_arraysize(buttons) - (khdays_devices_profile()->video.touch_dpad ? 0 : 4);
}
enum { STICK = -2, STYLUS = -1, CAMERA = -3, BETWEEN_KEYS = -4 };
static struct Finger {
    bool held;
    SDL_FingerID id;
    int control;
    float x, y, home_x, home_y;
    bool rehome; /* the stick's: the window was laid out anew, its home follows the finger's next place */
} fingers[10];
static float size;
static bool stylus_lift;

static SDL_FRect button_rect(const SDL_Rect *safe, int i)
{
    float x = buttons[i].x < 0 ? -buttons[i].x * size : safe->w - buttons[i].x * size;
    if (i >= 6 && i <= 8) x = safe->w / 2.f + buttons[i].x * size;
    float y = buttons[i].y;
    if (khdays_devices_profile()->video.touch_dpad && (buttons[i].action == KHDAYS_ACT_L || buttons[i].action == SETTINGS_KEY))
        y = 6.44f;
    float edge = size * .42f;
    return (SDL_FRect){safe->x + x - edge, safe->y + safe->h - y * size - edge, 2*edge, 2*edge};
}

static int button_at(const SDL_Rect *safe, SDL_FPoint p)
{
    float best = size * size;
    int key = BETWEEN_KEYS;
    if (p.x < safe->x || p.x >= safe->x + safe->w || p.y < safe->y || p.y >= safe->y + safe->h) return key;
    for (int i = 0; i < button_count(); ++i) {
        SDL_FRect r = button_rect(safe, i);
        float dx = p.x - r.x - r.w/2, dy = p.y - r.y - r.h/2;
        float dist = dx*dx + dy*dy;
        if (SDL_fabsf(dx) <= .56f*size && SDL_fabsf(dy) <= .56f*size && dist < best) {
            key = i;
            best = dist;
        }
    }
    return key;
}

static bool geometry(SDL_Window *w, SDL_Rect *safe)
{
    if (!khdays_mobile_safe(w, safe) || safe->w <= 0 || safe->h <= 0)
        return false;
    size = SDL_min(55.f * khdays_devices_profile()->video.touch_size / 100, SDL_min(safe->w / 8.f, safe->h / 7.f));
    return true;
}

bool khdays_mobile_settings_at(SDL_Window *window, float x, float y)
{
    SDL_Rect safe;
    if (!geometry(window, &safe)) return false;
    const SDL_FPoint point = {x, y};
    const int key = button_at(&safe, point);
    return key >= 0 && buttons[key].action == SETTINGS_KEY;
}

/* The stick's zone: where a finger that comes down on no key is the stick. */
static SDL_FRect stick_zone(const SDL_Rect *safe)
{
    return (SDL_FRect){(float)safe->x, safe->y + safe->h - 2.8f * size, 2.8f * size, 2.8f * size};
}

float khdays_mobile_keys_top(SDL_Window *w)
{
    SDL_Rect safe;
    float top;
    if (!geometry(w, &safe))
        return -1;
    top = stick_zone(&safe).y;
    for (int i = 0; i < button_count(); ++i)
        top = SDL_min(top, button_rect(&safe, i).y - .14f * size); /* the whole hit cell */
    return top;
}

static void draw_key(SDL_Renderer *r, SDL_FRect rect, const char *label, bool pressed)
{
    /* in the window's pixels (the logical presentation is off): a third of a point each on the phone,
     * so the outline and the label are scaled to the key, not left a pixel wide and 8 pixels high */
    SDL_FRect at;
    float end_x, end_y;
    SDL_RenderCoordinatesFromWindow(r, rect.x, rect.y, &at.x, &at.y);
    SDL_RenderCoordinatesFromWindow(r, rect.x + rect.w, rect.y + rect.h, &end_x, &end_y);
    at.w = end_x - at.x;
    at.h = end_y - at.y;
    const float length = (float)SDL_strlen(label);
    const float text = SDL_max(1.0f, SDL_floorf(SDL_min(at.h / 16.0f, at.w / (8.0f * length + 4.0f))));
    const int line = (int)SDL_max(1.0f, SDL_roundf(at.h / 27.0f));
    int alpha = pressed ? 255 : khdays_devices_profile()->video.touch_opacity * 255 / 100;
    SDL_SetRenderDrawColor(r, pressed ? 150 : 12, pressed ? 99 : 20, 36, alpha * 3 / 4);
    SDL_RenderFillRect(r, &at);
    SDL_SetRenderDrawColor(r, 246, 248, 255, alpha);
    for (int i = 0; i < line; ++i) {
        const SDL_FRect edge = {at.x + (float)i, at.y + (float)i, at.w - 2.0f * (float)i, at.h - 2.0f * (float)i};
        SDL_RenderRect(r, &edge);
    }
    SDL_SetRenderDrawColor(r, 255, 255, 255, alpha);
    SDL_SetRenderScale(r, text, text);
    SDL_RenderDebugText(r, (at.x + (at.w - 8.0f * length * text) / 2.0f) / text,
                        (at.y + (at.h - 8.0f * text) / 2.0f) / text, label);
    SDL_SetRenderScale(r, 1.0f, 1.0f);
}

void khdays_mobile_draw(SDL_Renderer *r)
{
    SDL_Rect safe;
    if (!geometry(SDL_GetRenderWindow(r), &safe))
        return;
    int lw, lh;
    SDL_RendererLogicalPresentation presentation;
    SDL_GetRenderLogicalPresentation(r, &lw, &lh, &presentation);
    SDL_SetRenderLogicalPresentation(r, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
    SDL_BlendMode blend;
    Uint8 red, green, blue, alpha;
    SDL_GetRenderDrawColor(r, &red, &green, &blue, &alpha);
    SDL_GetRenderDrawBlendMode(r, &blend);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    bool moving = false;
    bool dpad = khdays_devices_profile()->video.touch_dpad;
    SDL_FRect home = {safe.x + (dpad ? .9f : 1.25f) * size, safe.y + safe.h - 2 * size, size * 1.5f, size * 1.5f};
    for (int i = 0; i < 10; ++i) {
        const struct Finger *f = &fingers[i];
        if (!f->held || f->rehome || (f->control != STICK && f->control != CAMERA)) continue;
        moving |= f->control == STICK;
        SDL_FRect base = {f->home_x - size, f->home_y - size, 2*size, 2*size};
        SDL_FRect knob = {f->x - .32f*size, f->y - .32f*size, .64f*size, .64f*size};
        if (dpad && f->control == STICK) {
            base = home;
            knob.x = base.x + (base.w - knob.w) / 2 + .4f * (f->x - f->home_x);
            knob.y = base.y + (base.h - knob.h) / 2 + .4f * (f->y - f->home_y);
        }
        base.x = SDL_clamp(base.x, safe.x, safe.x + safe.w - base.w);
        base.y = SDL_clamp(base.y, safe.y, safe.y + safe.h - base.h);
        knob.x = SDL_clamp(knob.x, safe.x, safe.x + safe.w - knob.w);
        knob.y = SDL_clamp(knob.y, safe.y, safe.y + safe.h - knob.h);
        draw_key(r, base, f->control == STICK ? "Move" : "Look", false);
        draw_key(r, knob, "", true);
    }
    if (!moving) draw_key(r, home, "Move", false);
    unsigned held = 0;
    for (int i = 0; i < 10; ++i)
        if (fingers[i].held && fingers[i].control >= 0) held |= 1u << fingers[i].control;
    for (int i = 0; i < button_count(); ++i)
        draw_key(r, button_rect(&safe, i), buttons[i].label, (held & (1u << i)) != 0);
    SDL_SetRenderDrawBlendMode(r, blend);
    SDL_SetRenderDrawColor(r, red, green, blue, alpha);
    SDL_SetRenderLogicalPresentation(r, lw, lh, presentation);
}

void khdays_mobile_reset(void)
{
    SDL_zero(fingers);
    stylus_lift = false;
}

void khdays_mobile_relaid(void)
{
    for (int i = 0; i < 10; ++i) {
        struct Finger *f = &fingers[i];
        if (!f->held)
            continue;
        if (f->control == STYLUS) {
            f->held = false; /* what was under it has moved */
        } else if ((f->control == STICK || f->control == CAMERA) && !f->rehome) {
            /* the direction it holds stays held: kept as the finger's offset from a home that is found
             * again at the finger's next place, which comes in the new window's coordinates */
            f->x -= f->home_x;
            f->y -= f->home_y;
            f->home_x = f->home_y = 0;
            f->rehome = true;
        }
    }
}

void khdays_mobile_finger(const SDL_Event *e, SDL_Renderer *r, bool keys_visible)
{
    int w, h;
    SDL_Rect safe;
    SDL_Window *window = SDL_GetRenderWindow(r);
    if (!SDL_GetWindowSize(window, &w, &h) || !geometry(window, &safe))
        return;
    SDL_FPoint p = {e->tfinger.x * w, e->tfinger.y * h};
    struct Finger *f = NULL;
    for (int i = 0; i < 10; ++i) {
        if (fingers[i].held && fingers[i].id == e->tfinger.fingerID) {
            f = &fingers[i];
            break;
        }
        if (!f && !fingers[i].held)
            f = &fingers[i];
    }
    if (!f)
        return;
    if (e->type == SDL_EVENT_FINGER_DOWN) {
        int control = STYLUS;
        if (keys_visible) {
            control = button_at(&safe, p);
            if (control == BETWEEN_KEYS) {
                const SDL_FRect zone = stick_zone(&safe);
                SDL_FRect inside = {(float)safe.x, (float)safe.y, (float)safe.w, (float)safe.h};
                float sx, sy;
                control = STYLUS;
                if (SDL_PointInRectFloat(&p, &zone)) control = STICK;
                else if (SDL_PointInRectFloat(&p, &inside) && !stylus_point(p.x, p.y, &sx, &sy))
                    control = p.x < safe.x + safe.w/2.f ? STICK : CAMERA;
                if (control == STICK || control == CAMERA)
                    for (int i = 0; i < 10; ++i)
                        if (fingers[i].held && fingers[i].control == control) return;
            }
        }
        if (control == STYLUS)
            for (int i = 0; i < 10; ++i)
                if (fingers[i].held && fingers[i].control == STYLUS) return;
        *f = (struct Finger){true, e->tfinger.fingerID, control, p.x, p.y, p.x, p.y};
        if (control >= 0 && buttons[control].action == VIEW_KEY) {
            khdays_devices_request_lower_view();
        }
    } else if (!f->held || f->id != e->tfinger.fingerID)
        return;
    if (e->type == SDL_EVENT_FINGER_UP || e->type == SDL_EVENT_FINGER_CANCELED) {
        stylus_lift = f->control == STYLUS && e->type == SDL_EVENT_FINGER_UP;
        f->held = false;
        return;
    }
    if (e->type == SDL_EVENT_FINGER_MOTION && (f->control >= 0 || f->control == BETWEEN_KEYS)) {
        int key = button_at(&safe, p);
        /* Screen and Settings are commands that only fire on touchdown. */
        f->control = key >= 0 && buttons[key].action < 0 ? BETWEEN_KEYS : key;
    }
    if (f->rehome) {
        f->home_x = p.x - f->x;
        f->home_y = p.y - f->y;
        f->rehome = false;
    }
    f->x = p.x;
    f->y = p.y;
    if (f->control == STICK || f->control == CAMERA) {
        float dx = p.x - f->home_x, dy = p.y - f->home_y, len = SDL_sqrtf(dx*dx + dy*dy);
        if (len > size) {
            f->home_x = p.x - dx * size / len;
            f->home_y = p.y - dy * size / len;
        }
    }
    if (f->control == STYLUS && !stylus_point(p.x, p.y, &f->x, &f->y))
        f->held = false;
    if (f->control == STYLUS && e->type == SDL_EVENT_FINGER_DOWN) {
        /* where a finger lands on the DS's lower screen (the first 40): the phone's console and the Linux test
         * check the stylus mapping through every layout, the filled picture's crop included */
        static int said;
        if (said < 40) {
            ++said;
            if (f->held) {
                const SDL_FRect at = SDL_PointInRectFloat(&p, &window_stylus) ? window_stylus : window_page;
                SDL_Log("touch: a finger at %.0f,%.0f (window points) is the stylus at DS %.1f,%.1f (lower screen at "
                        "%.0f,%.0f %.0fx%.0f)",
                        (double)p.x, (double)p.y, (double)f->x, (double)f->y, (double)at.x,
                        (double)at.y, (double)at.w, (double)at.h);
            } else {
                SDL_Log("touch: a finger at %.0f,%.0f (window points) is off the lower screen", (double)p.x, (double)p.y);
            }
        }
    }
}

void khdays_mobile_snapshot(KhdaysInputSnapshot *out)
{
    out->touch_lift = stylus_lift;
    stylus_lift = false;
    unsigned bits = 0, menu_bits = 0;
    for (int i = 0; i < 10; ++i) {
        const struct Finger *f = &fingers[i];
        if (!f->held)
            continue;
        if (f->control >= 0) {
            const struct Button *key = &buttons[f->control];
            if (key->action < 0 || f->control >= button_count()) continue;
            if (key->menu_action && khdays_devices_profile()->enh.dpad_command_menu) {
                menu_bits |= 1u << key->action;
                out->actions |= key->menu_action;
            } else {
                bits |= 1u << key->action;
            }
        }
        else if (f->control == STYLUS) {
            out->touching = 1;
            out->touch_x = (uint16_t)f->x;
            out->touch_y = (uint16_t)f->y;
        } else if (f->control == STICK || f->control == CAMERA) {
            float dx = f->x - f->home_x, dy = f->y - f->home_y;
            float len = SDL_sqrtf(dx*dx + dy*dy);
            if (len <= size * .18f) continue;
            float gain = 32767.f * SDL_min(1.f, (len / size - .18f) / .82f) / len;
            const KhdaysProfile *profile = khdays_devices_profile();
            if (f->control == CAMERA) {
                if (profile->enh.analog_camera && !out->camera_x && !out->camera_y) {
                    out->camera_x = (int16_t)(dx * gain * (profile->enh.camera_invert_x ? -1 : 1));
                    out->camera_y = (int16_t)(dy * gain * (profile->enh.camera_invert_y ? 1 : -1));
                }
                continue;
            }
            if (profile->enh.analog_movement && !out->move_x && !out->move_y) {
                out->move_x = (int16_t)(dx * gain);
                out->move_y = (int16_t)(-dy * gain);
            }
            if (SDL_fabsf(dx) > len * .38268f)
                bits |= 1u << (dx > 0 ? KHDAYS_ACT_RIGHT : KHDAYS_ACT_LEFT);
            if (SDL_fabsf(dy) > len * .38268f)
                bits |= 1u << (dy > 0 ? KHDAYS_ACT_DOWN : KHDAYS_ACT_UP);
        }
    }
    out->ds_buttons |= bits | menu_bits;
    out->ds_buttons_field |= bits;
}
