/* The window's picture (gpu_present.h): the GPU device with every shader format the build carries,
 * the window's renderer on it; both screens' 2D composed by gfx_render.c, engine A's 3D drawn by
 * gpu_raster3d.c, one screen decided by onescreen.c. A graphics card is required. Testing knobs
 * (KHDAYS_SHOTS_HD, KHDAYS_GFX=reference|check, KHDAYS_PROFILE): docs/RENDERING.md. */
#include "gpu_present.h"
#include "../app/fs_path.h"
#include "../app/instance.h"
#include "../app/devices.h"
#include "../app/mobile_touch.h"
#include "gfx_render.h"
#include "gpu_hd.h"
#include "gpu_raster3d.h"
#include "../movies/movie_hd.h"
#include "../movies/movie_subtitles.h"
#include "../../runtime/menus/newgame.h"
#include "onescreen.h"
#include "onescreen_images.h"
#include "picture_pace.h"
#include "png_io.h"
#include "two_screens.h"
#include "../screens/ds_select_pages.h"
#include "../../ui/composition.h"
#include "../screens/movie_pause.h"
#include "../screens/ui_text.h"
#include "../screens/shop_screen.h"
#include "../../runtime/core/clock.h"
#include "../../runtime/core/events.h"
#include "../../runtime/display/frame_package.h"
#include "../../runtime/movies/movie_hd.h"
#include "../../runtime/core/session_log.h"
#include "../settings/settings_ui.h"
#include "../../runtime/mods/textures.h"
#include "../../gfx/g3d_interp.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "render_counts.h" /* (the allocations and read-backs counted) */

#define W KHDAYS_FRAME_W
#define H KHDAYS_FRAME_H

#define SHADER_FORMATS (SDL_GPU_SHADERFORMAT_DXIL | SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_MSL | SDL_GPU_SHADERFORMAT_METALLIB)

static SDL_Window *window;
static SDL_GPUDevice *device; /* NULL before the window is made, and while it is remade */
static SDL_Renderer *renderer;
static SDL_Texture *screens;      /* the two screens, upper above lower */
static uint32_t shown[2 * W * H]; /* what it holds, to upload it again after a reset */
static KhdaysVideo video;
static KhdaysNotice notice;
static int said_backend;
static char card_line[320]; /* the graphics API, the card and its driver, for the session log */
static int card_logged;     /* card_line written to it */

/* The older HD path: engine A's screen at N x, and which screen it goes on. */
static int vsync_now = 1;     /* the renderer's VSync (khdays_present_wait_for_refresh) */
static unsigned vsync_changes; /* how many times it changed (the "pace:" summary) */
static int raster_ready;      /* gpu_raster3d.c opened on this device */
static SDL_Texture *hd;       /* this frame's, or NULL to show the 1x picture as it is */
static SDL_Texture *hd_movie; /* an HD video's picture, NV12 */
#ifdef KHDAYS_MOBILE
static SDL_Texture *ds_movie_text; /* owned by onescreen.c */
#endif
static int hd_movie_w, hd_movie_h;
static double hd_movie_time, hd_movie_fps; /* the picture's time and its file's rate, for its subtitles */
static float hd_movie_level = 1.0f;        /* how much of it shows through its fades */
static int hd_upper;                       /* engine A is the upper screen */
static int hd_columns;                     /* its width in DS pixels (256 is the DS's) */
static int columns;                        /* the picture's width now, in DS pixels (the logical presentation's) */
static int refused_scale;                  /* a scale the device could not make (reported once) */

/* The graphics card stopped answering (a driver reset: D3D12's device removed, hung or reset, Vulkan's
 * lost). SDL's renderer does not notice on D3D12, so the port notices from its own calls' errors and
 * draws nothing until the window makes the renderer again. */
static int device_lost;
static int lost_scale, lost_times; /* the internal resolution it was lost at, and how often */
static int backend_change;         /* the Video section chose another graphics API: remake the renderer */

static int lost_error(void)
{
    const char *e = SDL_GetError();
    return e != NULL && (SDL_strstr(e, "0x887A0005") != NULL || SDL_strstr(e, "0x887A0006") != NULL ||
                         SDL_strstr(e, "0x887A0007") != NULL || SDL_strstr(e, "0x887A0020") != NULL ||
                         SDL_strstr(e, "0x887a0005") != NULL || SDL_strstr(e, "0x887a0006") != NULL ||
                         SDL_strstr(e, "0x887a0007") != NULL || SDL_strstr(e, "0x887a0020") != NULL ||
                         SDL_strstr(e, "VK_ERROR_DEVICE_LOST") != NULL);
}

static int scale_now(void);
static float shown_scale(void); /* (the window's pixels a DS dot the picture is shown at) */

static void check_lost(void)
{
    char last[2048];
    if (device_lost || !lost_error()) {
        return;
    }
    device_lost = 1;
    khdays_raster3d_recent(last, sizeof(last));
    fprintf(stderr, "host: the graphics card stopped answering (%s); the last 3D it was sent:\n%s", SDL_GetError(),
            last);
    fflush(stderr);
    khdays_log("graphics: the card stopped answering at internal resolution %d (%s); the last 3D:\n%s", scale_now(),
               SDL_GetError(), last);
}

int khdays_present_lost(void)
{
    return device_lost || backend_change;
}

static void layout(void); /* where the screens go, for the picture's width */
static int lower_view;       /* the lower-screen view is asked for (khdays_present_set_lower_view) */
static int lower_view_shown; /* and the last picture drawn shows it */
static SDL_FRect lower_view_at; /* where, in the logical presentation */

/* KHDAYS_GFX: the port's own 2D */
static int port2d_mode = -1;         /* 0 off, 1 port, 2 check */
static int port2d_ready;             /* gfx_render.c opened on this device */
static int port2d_drawn;             /* this frame's screens were drawn by it */
static int one_drawn;                /* and the one-screen picture made from them */
static int one_made;                 /* a one-screen picture has been made (the last one stays shown until the next) */
static int one_kind;                 /* how the frame's screens are shown on one screen (KHDAYS_SCREENS_*) */
static int presented_w, presented_h; /* the logical presentation set now */
static int port2d_upper;             /* the engine on the upper screen */
static struct {
    int frames;
    unsigned long long pixels;
} port2d_check;

static int port2d_wanted(void)
{
    if (port2d_mode < 0) {
        const char *v = SDL_getenv("KHDAYS_GFX");
        port2d_mode = v != NULL && SDL_strcmp(v, "reference") == 0 ? 0
                      : v != NULL && SDL_strcmp(v, "check") == 0   ? 2
                                                                   : 1;
    }
    return port2d_mode;
}

/* KHDAYS_PROFILE */
static int profile;
static uint32_t last_frame;
static struct {
    int frames, hd_frames, not_drawn;
    double hd_ms, hd_max_ms;
} stats;

/* KHDAYS_SHOTS_HD: each frame asked, taken at the first frame presented from it on (a frame showing what the last
 * one did is not presented) */
typedef struct {
    uint32_t frame;
    int taken;
    int after; /* KHDAYS_SHOTS_BETWEEN: the pictures after it still to be taken */
} Shot;
static const char *shot_dir;
static Shot *shots;
static int shot_count;
static SDL_AtomicInt shots_asked; /* pictures the game thread asked for since the last package (khdays_present_shot_soon) */
/* KHDAYS_SHOTS_BETWEEN=1: of a frame asked, also the next five pictures, drawn from the same two game frames (no
 * newer one taken meanwhile) at 0, a quarter, a half, three quarters and all but all of the way (picture_pace
 * smooth), named frame_<n>_one_<k>_a<alpha x 1000>.png: the pictures the smoothing makes, whatever the timing */
static int shots_between;
static double picture_alpha; /* the picture being drawn's place between the two latest game frames (1: the newest) */

/* Wine or Proton (a Steam Deck, Linux): its ntdll names its version. */
static int under_wine(void)
{
    SDL_SharedObject *ntdll = SDL_LoadObject("ntdll.dll");
    int wine = 0;
    if (ntdll != NULL) {
        wine = SDL_LoadFunction(ntdll, "wine_get_version") != NULL;
        SDL_UnloadObject(ntdll);
    }
    SDL_ClearError();
    return wine;
}

/* A GPU device by `name` (NULL: the system's choice). KHDAYS_GPU_LOW_POWER=1 asks for the low-power card (a
 * PC's integrated graphics beside its own card), to measure or look at the picture there. */
static SDL_GPUDevice *make_device(int debug, const char *name)
{
    SDL_PropertiesID props;
    SDL_GPUDevice *made;
    if (SDL_getenv("KHDAYS_GPU_LOW_POWER") == NULL) {
        return SDL_CreateGPUDevice(SHADER_FORMATS, debug, name);
    }
    props = SDL_CreateProperties();
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_DEBUGMODE_BOOLEAN, debug != 0);
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_PREFERLOWPOWER_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_DXIL_BOOLEAN, true); /* SHADER_FORMATS */
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_SPIRV_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_MSL_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_METALLIB_BOOLEAN, true);
    if (name != NULL) {
        SDL_SetStringProperty(props, SDL_PROP_GPU_DEVICE_CREATE_NAME_STRING, name);
    }
    made = SDL_CreateGPUDeviceWithProperties(props);
    SDL_DestroyProperties(props);
    return made;
}

/* Makes a renderer on a new GPU device. Returns NULL with the reason in `why`. */
static SDL_Renderer *gpu_renderer(char *why, size_t size)
{
    static const char *const names[KHDAYS_BACKEND_COUNT] = {NULL, "direct3d12", "vulkan"};
    const int debug = SDL_getenv("KHDAYS_GPU_DEBUG") != NULL;
    const char *name = video.backend > 0 && video.backend < KHDAYS_BACKEND_COUNT ? names[video.backend] : NULL;
    SDL_GPUDevice *made = NULL;
    SDL_Renderer *r;
    if (name == NULL && SDL_GetHint(SDL_HINT_GPU_DRIVER) == NULL && under_wine()) {
        /* Automatic under Wine: its Direct3D 12 is made of Vulkan (vkd3d), so Vulkan straight away */
        made = make_device(debug, "vulkan");
    }
    device = made != NULL ? made : make_device(debug, name);
    if (device == NULL && name != NULL) {
        /* the graphics API asked for is not available: use the system's (the settings menu says so) */
        char text[480];
        SDL_snprintf(text, sizeof(text), khdays_text(TXT_BACKEND_REFUSED), name, SDL_GetError());
        fprintf(stderr, "host: %s\n", text);
        if (notice != NULL) {
            notice(text);
        }
        device = make_device(debug, NULL);
    }
    if (device == NULL) {
        SDL_snprintf(why, size, "no GPU device: %s", SDL_GetError());
        return NULL;
    }
    r = SDL_CreateGPURenderer(device, window);
    if (r == NULL) {
        SDL_snprintf(why, size, "no renderer on the %s device: %s", SDL_GetGPUDeviceDriver(device), SDL_GetError());
        SDL_DestroyGPUDevice(device);
        device = NULL;
        return NULL;
    }
    /* One frame in flight: each picture is drawn for the refresh that shows it, so an interpolated 3D is
     * seen where it was placed. */
    if (!SDL_SetGPUAllowedFramesInFlight(device, 1)) {
        fprintf(stderr, "host: the graphics card keeps more than one frame in flight: %s\n", SDL_GetError());
    }
    {
        /* reported at the start, and again when it changes (the Video section, a lost device) */
        static char said[32];
        const char *now = SDL_GetGPUDeviceDriver(device);
        if (!said_backend || SDL_strcmp(said, now) != 0) {
            /* which card and driver (a laptop has two: the session log says which one plays, once it is open) */
            const SDL_PropertiesID props = SDL_GetGPUDeviceProperties(device);
            const char *driver = SDL_GetStringProperty(props, SDL_PROP_GPU_DEVICE_DRIVER_NAME_STRING, "");
            SDL_snprintf(card_line, sizeof(card_line), "%s on %s (driver %s%s%s)", now,
                         SDL_GetStringProperty(props, SDL_PROP_GPU_DEVICE_NAME_STRING, "an unnamed card"), driver,
                         driver[0] != '\0' ? " " : "",
                         SDL_GetStringProperty(props, SDL_PROP_GPU_DEVICE_DRIVER_VERSION_STRING, "of no version"));
            card_logged = 0;
            fprintf(stderr, "host: the picture goes through the graphics card: %s\n", card_line);
            SDL_strlcpy(said, now, sizeof(said));
            said_backend = 1;
        }
    }
    raster_ready = khdays_raster3d_open(device);
    if (!raster_ready) {
        fprintf(stderr, "host: no higher internal resolution on this device: %s\n", SDL_GetError());
    }
    if (port2d_wanted()) {
        port2d_ready = khdays_gfx_render_open(device);
        fprintf(stderr,
                port2d_ready ? "host: the 2D is the port's own renderer's\n"
                             : "host: the port's own 2D renderer cannot run here: %s\n",
                SDL_GetError());
    }
    khdays_render_pipelines_report(); /* "shaders: N pipelines in X ms" (render_counts.h), once */
    return r;
}

static int make_texture(void)
{
    screens = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_STREAMING, W, 2 * H);
    if (screens == NULL) {
        return 0;
    }
    SDL_SetTextureScaleMode(screens, video.smooth_scaling ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
    SDL_UpdateTexture(screens, NULL, shown, W * 4);
    return 1;
}

/* Makes the renderer and the screens' texture: on the graphics card if it
 * can be used, else with SDL's own renderer (reported once). */
static int make_renderer(void)
{
    char why[320];
    renderer = gpu_renderer(why, sizeof(why));
    if (renderer == NULL) {
        /* no Direct3D 12 or Vulkan: there is no other way to draw */
        char text[640];
        SDL_snprintf(text, sizeof(text), khdays_text(TXT_NEEDS_GRAPHICS_CARD), why);
        fprintf(stderr, "host: %s\n", text);
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Kingdom Hearts 358/2 Days (native)", text, window);
        exit(1);
    }
    SDL_SetRenderVSync(renderer, 1);
    vsync_now = 1; /* (khdays_present_wait_for_refresh) */
    layout();
    return make_texture();
}

static void destroy(void)
{
    hd = NULL;
#ifdef KHDAYS_MOBILE
    ds_movie_text = NULL;
    khdays_onescreen_movie_text_close();
#endif
    if (hd_movie != NULL) {
        SDL_DestroyTexture(hd_movie);
        hd_movie = NULL;
    }
    khdays_movie_subtitles_release();
    port2d_drawn = 0;
    if (port2d_ready) {
        khdays_gfx_render_close(); /* close it before the renderer and the device */
        port2d_ready = 0;
        one_made = 0;
    }
    if (raster_ready) {
        khdays_raster3d_close(); /* close it before the renderer and the device */
        raster_ready = 0;
    }
    if (screens != NULL) {
        SDL_DestroyTexture(screens);
        screens = NULL;
    }
    if (renderer != NULL) {
        SDL_DestroyRenderer(renderer);
        renderer = NULL;
    }
    if (device != NULL) {
        SDL_DestroyGPUDevice(device);
        device = NULL;
    }
}

SDL_Renderer *khdays_present_open(SDL_Window *w, KhdaysNotice tell)
{
    window = w;
    notice = tell;
    profile = SDL_getenv("KHDAYS_PROFILE") != NULL;
    khdays_gfx_render_set_keep(SDL_getenv("KHDAYS_KEEP_2D") == NULL || SDL_atoi(SDL_getenv("KHDAYS_KEEP_2D")) != 0);
    khdays_gfx_render_set_once(SDL_getenv("KHDAYS_2D_ONCE") == NULL || SDL_atoi(SDL_getenv("KHDAYS_2D_ONCE")) != 0);
    /* the screens whole on one screen too: asked for, or read back whole by the check (port2d_compare) */
    khdays_gfx_render_set_parts(port2d_wanted() != 2 && (SDL_getenv("KHDAYS_PARTS_2D") == NULL ||
                                                         SDL_atoi(SDL_getenv("KHDAYS_PARTS_2D")) != 0));
    shot_dir = SDL_getenv("KHDAYS_SHOTS_HD");
    shots_between = SDL_getenv("KHDAYS_SHOTS_BETWEEN") != NULL;
    SDL_free(shots);
    shots = NULL;
    shot_count = 0;
    if (shot_dir != NULL && SDL_getenv("KHDAYS_SHOTS") != NULL) {
        const char *text = SDL_getenv("KHDAYS_SHOTS");
        while (*text != '\0') {
            char *end;
            const unsigned long frame = SDL_strtoul(text, &end, 10);
            if (end == text) {
                ++text;
                continue;
            }
            Shot *grown = (Shot *)SDL_realloc(shots, (size_t)(shot_count + 1) * sizeof(Shot));
            if (grown == NULL)
                break;
            shots = grown;
            shots[shot_count].frame = (uint32_t)frame;
            shots[shot_count].after = 0;
            shots[shot_count++].taken = 0;
            text = end;
        }
    }
    if (shot_dir != NULL) {
        {
            khdays_fs_create_directory(shot_dir);
        }
    }
    if (!make_renderer()) {
        destroy();
        return NULL;
    }
    return renderer;
}

void khdays_present_close(void)
{
    destroy();
    window = NULL;
}

int khdays_present_gpu(void)
{
    return device != NULL;
}

/* Two screens side by side ([video] two_screens): each the DS's width, whatever the aspect. */
static int side_by_side(void)
{
    return !video.one_screen && video.two_screens == KHDAYS_TWO_SIDE_BY_SIDE;
}

#ifdef KHDAYS_MOBILE
/* FILL, the phone's single screen (the owner's rule, 2026-11-21: "not fit but fill"): every picture -- the
 * field, battles, the title, the menus, a mod's HD layouts, the lower-screen view, the movies -- goes over the
 * whole window, edge to edge, under the notch, the rounded corners and the home bar, with no safe-area margin.
 * The game's picture is made for the window's shape where it can be (as many columns as the window's width
 * takes at 192 rows); what cannot take that shape is scaled to cover the window and its overflow cut, centred
 * (SDL's logical presentation OVERSCAN). Only the touch keys (mobile_touch.c), the HUD and the subtitles keep
 * to the visible safe area. [video] picture = fit (the Settings' Picture: Fit) brings back the old layout,
 * whole inside the safe area; movie_picture the same for the movies. */
static int fill_now(void)
{
    /* The connection prompt spans the upper screen, including both outer text margins. */
    if ((khdays_onescreen_states() & (1u << KHDAYS_ST_CONNECTION_ERROR)) && khdays_mobile_portrait(window)) {
        return 0;
    }
    return video.one_screen && (khdays_onescreen_scene() == KHDAYS_SIT_MOVIE ? !video.movies_fit : !video.picture_fit);
}

static int movies_fill_now(void)
{
    return !video.movies_fit;
}
#endif

/* The part of the window the picture is laid out in, in pixels: the window; on the phone its safe area
 * (inside the notch, the corners and the home bar), which changes as the phone is turned or folded --
 * but the whole window when the picture fills it (fill_now). */
static void picture_area(int *pw, int *ph)
{
    SDL_GetWindowSizeInPixels(window, pw, ph);
#ifdef KHDAYS_MOBILE
    if (!fill_now()) {
        SDL_Rect safe;
        int ww = 0, wh = 0;
        if (khdays_mobile_safe(window, &safe) && safe.w > 0 && safe.h > 0 && SDL_GetWindowSize(window, &ww, &wh) &&
            ww > 0 && wh > 0) {
            *pw = (int)((double)safe.w * *pw / ww);
            *ph = (int)((double)safe.h * *ph / wh);
        }
    }
#endif
}

#ifdef KHDAYS_MOBILE
/* Round 9 (owner, 2026-11-23: "i dont really care for the bottom screen, i want a single screen
 * experience"): round 8's presentation with room below the picture upright is gone -- the logical
 * presentation is the picture's own `columns` x 192 in both orientations. Portrait is laid out as
 * landscape: [video] picture = fill covers the window, Fit centres it whole inside the safe area; the
 * lower screen appears only when it is asked for, over the picture (view_below, ui/composition.c's
 * add_lower_view). */

/* FILL: the window's visible safe area (host/app/mobile_touch.h khdays_mobile_visible: inside the notch, the
 * home bar and clear of the rounded corners) in the units of the presentation `cols` x 192 that covers the
 * window, as OVERSCAN places it: centred, its overflow cut. 0 when not filling or with no safe area. */
static int visible_presented_rows(int cols, int rows, SDL_FRect *r)
{
    SDL_FRect vis;
    int ow = 0, oh = 0;
    if (rows <= 0 || !fill_now() || window == NULL || cols <= 0 || !khdays_mobile_visible(window, &vis, NULL) ||
        !SDL_GetWindowSizeInPixels(window, &ow, &oh) || ow <= 0 || oh <= 0) {
        return 0;
    }
    {
        const float s = SDL_max((float)ow / (float)cols, (float)oh / (float)rows);
        const float ox = ((float)ow - (float)cols * s) / 2, oy = ((float)oh - (float)rows * s) / 2;
        r->x = (vis.x - ox) / s;
        r->y = (vis.y - oy) / s;
        r->w = vis.w / s;
        r->h = vis.h / s;
    }
    return 1;
}

static int visible_presented(int cols, SDL_FRect *r)
{
    return visible_presented_rows(cols, H, r);
}

/* Round 12 (owner, 2026-11-24: "days in portrait in mission select the world menu really really small cant see
 * the mission summar objectives text"). Upright, the world selector's composition put the lower screen -- the
 * mission's panel: its header, the Summary / Objectives / Rewards tabs and their text, the buttons' help -- at
 * the picture's right at 0.38 of the DS's size, a third of the phone's width, over the world. A composition may
 * now ask for the lower screen below the picture instead (`lower-below <share>`, ui/composition.h; only the
 * world selector's does, docs/COMPOSITIONS.md): the presentation is `columns` wide and as tall as the window's
 * shape gives; the lower screen whole at the foot of the visible safe area, `share` of its width, centred; the
 * picture (the worlds in space, the header, the world's name) covering the room above it -- its top and bottom
 * rows cut when that room is lower than the picture, its sides when it is taller (the folded phone) -- with the
 * HUD's frame the part of it that shows inside the visible safe area, so the header and the world's name stay
 * whole. A finger on the lower screen is the stylus. */
#define SPLIT_GAP 3.0f  /* DS dots between the picture and the lower screen */
#define SPLIT_FOOT 2.0f /* DS dots between the lower screen and the visible safe area's foot */

typedef struct Split {
    int rows;           /* the presentation's rows, `columns` wide */
    SDL_FRect pic_from; /* the part of the picture shown, in its DS dots (`made` x 192) */
    SDL_FRect pic_at;   /* where, in the presentation */
    SDL_FRect lower_at; /* the lower screen, in the presentation */
    float frame[4];     /* the HUD's frame: the part of the picture shown inside the visible safe area, its DS dots */
} Split;

/* the last composition's `lower-below` (0: none); the HUD's frame of a picture is set before it is composed,
 * from this (the first picture of the world selector is composed with the frame of the scene before) */
static float split_share;

static int split_layout(int made, float share, Split *o)
{
    int pw = 0, ph = 0;
    SDL_FRect vis;
    if (window == NULL || !video.one_screen || !khdays_mobile_portrait(window) || made <= 0 || columns <= 0 ||
        share <= 0.0f) {
        return 0;
    }
    picture_area(&pw, &ph); /* (filling: the window; Fit: its safe area, where the presentation then goes) */
    if (pw <= 0 || ph <= pw) {
        return 0;
    }
    o->rows = (int)((double)columns * ph / pw);
    if (o->rows <= H) {
        return 0;
    }
    if (!visible_presented_rows(columns, o->rows, &vis)) {
        vis = (SDL_FRect){0.0f, 0.0f, (float)columns, (float)o->rows};
    }
    {
        const float x0 = SDL_max(0.0f, vis.x), y0 = SDL_max(0.0f, vis.y);
        const float x1 = SDL_min((float)columns, vis.x + vis.w), y1 = SDL_min((float)o->rows, vis.y + vis.h);
        float lw = share * (x1 - x0), lh = lw * (float)H / (float)W, room, s;
        if (x1 - x0 < 16.0f || y1 - y0 < 64.0f) {
            return 0;
        }
        /* the picture keeps at least the DS's half height above it (a nearly square window) */
        if (y1 - SPLIT_FOOT - lh - SPLIT_GAP < (float)H / 2) {
            lh = SDL_max(16.0f, y1 - SPLIT_FOOT - SPLIT_GAP - (float)H / 2);
            lw = lh * (float)W / (float)H;
        }
        o->lower_at = (SDL_FRect){x0 + (x1 - x0 - lw) / 2, y1 - SPLIT_FOOT - lh, lw, lh};
        room = o->lower_at.y - SPLIT_GAP;
        o->pic_at = (SDL_FRect){0.0f, 0.0f, (float)columns, room};
        /* the picture covering that room, centred, its overflow cut */
        s = SDL_max((float)columns / (float)made, room / (float)H);
        o->pic_from.w = (float)columns / s;
        o->pic_from.h = room / s;
        o->pic_from.x = ((float)made - o->pic_from.w) / 2;
        o->pic_from.y = ((float)H - o->pic_from.h) / 2;
        /* what shows of it inside the visible safe area */
        o->frame[0] = o->pic_from.x + x0 / s;
        o->frame[1] = o->pic_from.y + y0 / s;
        o->frame[2] = o->pic_from.x + x1 / s;
        o->frame[3] = o->pic_from.y + SDL_min(y1, room) / s;
    }
    return 1;
}

/* Whether the next picture is laid out with the lower screen below it, and its layout. */
static int split_now(int made, Split *o)
{
    return split_share > 0.0f && split_layout(made, split_share, o);
}

/* Round 13 (owner 2026-11-24, from sonofskywalker3's khdays-358-android beta 13: "the lower screen shown whole is
 * drawn at the scale it shows at"): a page -- a tutorial's, the load menu's, a world list's -- is the lower screen
 * shown whole in the picture, and it was composed at the 2D's capped scale and enlarged by the window, its text
 * soft. Such a page is drawn by the window now, from the lower screen composed at the scale the window shows it
 * at (gfx_render.h lower_shown), in its place in the picture; the pass leaves it out. KHDAYS_LOWER_WHOLE=0 keeps
 * the setting everywhere, to compare. */
#ifndef LOWER_SCALE_MOST
#define LOWER_SCALE_MOST 16 /* the largest the lower screen is composed at: 4096 x 3072, memory kept in bounds */
#endif
static struct {
    int on;
    int engine;   /* the engine on the lower screen */
    float src[4]; /* the page's part of that screen, DS dots */
    float dst[4]; /* its place in the picture, DS dots */
} lower_page;

/* Whole lower-screen pages embedded in the one-screen picture (title, tutorial, mission list).
 * Small HUD cutouts and dim backdrops leave the floating controls available. */
static SDL_FRect embedded_lower;
static float embedded_round;

static void find_embedded_lower(const KhdaysComposition *c)
{
    SDL_zero(embedded_lower);
    for (int i = c->shape_count - 1; i >= 0; --i) {
        const uint32_t *w = c->shapes[i].words;
        float src[4], dst[4];
        if ((w[KO_FLAGS] & (KOF_LOWER | KOF_IMAGE | KOF_DIM | KOF_3D)) != KOF_LOWER)
            continue;
        SDL_memcpy(src, w + KO_SRC_X, sizeof(src));
        if (src[0] != 0 || src[1] != 0 || src[2] != W || src[3] != H)
            continue;
        SDL_memcpy(dst, w + KO_DST_X1, sizeof(dst));
        embedded_lower = (SDL_FRect){dst[0], dst[1], dst[2] - dst[0], dst[3] - dst[1]};
        embedded_round = 0;
        if (w[KO_FLAGS] & KOF_ROUND)
            SDL_memcpy(&embedded_round, w + KO_ROUND, sizeof(embedded_round));
        return;
    }
}

static int lower_whole_wanted(void)
{
    static int wanted = -1;
    if (wanted < 0) {
        const char *v = SDL_getenv("KHDAYS_LOWER_WHOLE");
        wanted = !(v != NULL && v[0] == '0');
    }
    return wanted;
}

/* Round 14: held upright, the cutscene subtitles drawn as large as the phone's own text (60 pixels of
 * glyph ink, the mission panel's) instead of the file's (a video's or the game's own). Each off keeps
 * them as they were, to compare (KHDAYS_SUBTITLE_SCALE=0: the HD videos'; KHDAYS_MOVIE_TEXT_SCALE=0:
 * the game's own movie text). */
static int subtitle_scale_wanted(void)
{
    static int wanted = -1;
    if (wanted < 0) {
        const char *v = SDL_getenv("KHDAYS_SUBTITLE_SCALE");
        wanted = !(v != NULL && v[0] == '0');
    }
    return wanted;
}

/* The engine's scale the page is shown at: the window's pixels a DS dot of the picture, the shape's own scale
 * times it, rounded up (khdays_onescreen_lower_scale), `LOWER_SCALE_MOST` at most. The larger of the presentation's
 * two scales to the window: on the phone the picture covers it (OVERSCAN), and a page composed a little finer than
 * a fitted picture is drawn is only memory (the window draws it at its own size either way). */
static int lower_page_scale(const uint32_t *shapes, int count)
{
    int pw = 0, ph = 0, n;
    float sx, sy, shown;
    if (window == NULL || columns <= 0) {
        return 0;
    }
    picture_area(&pw, &ph);
    if (pw <= 0 || ph <= 0) {
        return 0;
    }
    sx = (float)pw / (float)columns;
    sy = (float)ph / (float)H;
    shown = SDL_max(sx, sy);
    if (shown < 1.0f) {
        return 0;
    }
    n = khdays_onescreen_lower_scale(shapes, count, shown);
    if (n > LOWER_SCALE_MOST) {
        n = LOWER_SCALE_MOST;
    }
    if (n > 0) {
        /* (once a scale: what a page is composed at, and the window it is for) */
        static int last_n = -1, last_pw = -1, last_ph = -1;
        if ((n != last_n || pw != last_pw || ph != last_ph) && khdays_log_on()) {
            last_n = n;
            last_pw = pw;
            last_ph = ph;
            khdays_log("graphics: the lower screen shown whole at %dx (the window %dx%d pixels, the picture %d "
                       "columns, %.2f pixels a DS dot)",
                       n, pw, ph, columns, (double)shown);
        }
    }
    return n;
}

/* FILL: where draw_fill puts a picture `made` DS columns wide in the presentation (`columns` wide, `*rows`
 * high): as wide as the presentation -- made wider (a turn while the game stands still) its sides cut,
 * narrower (a screen of the DS's 256 in a wider presentation) its top and bottom -- centred both ways, on
 * the presentation's own 192 rows in either orientation (round 9: no room below the picture upright). */
static SDL_FRect fill_at(int made, int *rows)
{
    const float k = made > 0 && made < columns ? (float)columns / (float)made : 1.0f;
    if (rows != NULL) {
        *rows = H;
    }
    return (SDL_FRect){((float)columns - (float)made * k) / 2, ((float)H - (float)H * k) / 2, (float)made * k,
                       (float)H * k};
}

/* FILL: the HUD's frame for a one-screen picture `made` DS columns wide (ui/composition.h
 * khdays_composition_set_hud_frame): the part of it the window shows inside its visible safe area, in its
 * DS dots. 0 when not filling (the picture is then inside the safe area: the whole of it is the frame). */
static int fill_hud_frame(int made, float box[4])
{
    SDL_FRect vis;
    Split split;
    if (split_now(made, &split)) {
        SDL_memcpy(box, split.frame, sizeof(split.frame));
        return box[2] > box[0] && box[3] > box[1];
    }
    if (made <= 0 || !visible_presented(columns, &vis)) {
        return 0;
    }
    {
        const SDL_FRect at = fill_at(made, NULL);
        const float k = at.w / (float)made;
        box[0] = SDL_max(0.0f, (vis.x - at.x) / k);
        box[1] = SDL_max(0.0f, (vis.y - at.y) / k);
        box[2] = SDL_min((float)made, (vis.x + vis.w - at.x) / k);
        box[3] = SDL_min((float)H, (vis.y + vis.h - at.y) / k);
    }
    return box[2] > box[0] && box[3] > box[1];
}

/* FILL: the pieces of the last composition inside the HUD's frame, in window pixels, for the reports. */
#define HUD_PIECES 64
static struct {
    char name[64];
    SDL_FRect px;
} hud_pieces[HUD_PIECES];
static int hud_piece_count;

int khdays_present_hud_pieces(void)
{
    return hud_piece_count;
}

const char *khdays_present_hud_piece(int i, SDL_FRect *px)
{
    if (i < 0 || i >= hud_piece_count) {
        return NULL;
    }
    *px = hud_pieces[i].px;
    return hud_pieces[i].name;
}

static void hud_piece(const char *name, float x0, float y0, float x1, float y1, const float frame[4], int made)
{
    int ow = 0, oh = 0, rows;
    if (hud_piece_count >= HUD_PIECES || x1 <= x0 || y1 <= y0 || window == NULL ||
        !SDL_GetWindowSizeInPixels(window, &ow, &oh) || ow <= 0 || oh <= 0 || columns <= 0) {
        return;
    }
    if (x0 <= frame[0] + 0.5f && y0 <= frame[1] + 0.5f && x1 >= frame[2] - 0.5f && y1 >= frame[3] - 0.5f) {
        return; /* (it covers the frame: the picture itself, not a piece in it) */
    }
    {
        Split split;
        SDL_FRect at = fill_at(made, &rows);
        float k = at.w / (float)made, sx0 = 0.0f, sy0 = 0.0f;
        if (split_now(made, &split)) {
            /* (the picture's part shown above the lower screen; reported filling only: with Fit the presentation
             * sits in the safe area, which this arithmetic does not place) */
            if (!fill_now()) {
                return;
            }
            rows = split.rows;
            at = split.pic_at;
            k = split.pic_at.w / split.pic_from.w;
            sx0 = split.pic_from.x;
            sy0 = split.pic_from.y;
        }
        const float s = SDL_max((float)ow / (float)columns, (float)oh / (float)rows);
        const float ox = ((float)ow - (float)columns * s) / 2, oy = ((float)oh - (float)rows * s) / 2;
        const float px0 = ox + (at.x + (x0 - sx0) * k) * s, py0 = oy + (at.y + (y0 - sy0) * k) * s;
        SDL_strlcpy(hud_pieces[hud_piece_count].name, name, sizeof(hud_pieces[0].name));
        hud_pieces[hud_piece_count++].px = (SDL_FRect){px0, py0, (x1 - x0) * k * s, (y1 - y0) * k * s};
    }
}

static void note_hud_pieces(const KhdaysComposition *c, int made, int framed)
{
    float frame[4];
    hud_piece_count = 0;
    if (!framed) {
        return;
    }
    khdays_composition_hud_frame(frame);
    for (int i = 0; i < c->shape_count; ++i) {
        const uint32_t *w = c->shapes[i].words;
        float src[4], dst[4], opacity;
        char name[64];
        SDL_memcpy(src, &w[KO_SRC_X], sizeof(src));
        SDL_memcpy(dst, &w[KO_DST_X1], sizeof(dst));
        SDL_memcpy(&opacity, &w[KO_OPACITY], sizeof(opacity));
        if (opacity <= 0.0f) {
            continue;
        }
        if (w[KO_FLAGS] & KOF_IMAGE) {
            SDL_snprintf(name, sizeof(name), "image %d", i);
        } else {
            SDL_snprintf(name, sizeof(name), "%s %.0f,%.0f %.0fx%.0f", (w[KO_FLAGS] & KOF_LOWER) ? "lower" : "upper",
                         (double)src[0], (double)src[1], (double)src[2], (double)src[3]);
        }
        hud_piece(name, dst[0], dst[1], dst[2], dst[3], frame, made);
    }
    for (int i = 0; i < c->shape3d_count; ++i) {
        const KhdaysShape3d *d = &c->shapes3d[i];
        /* the HUD's 3D: the part of its rectangle on the DS's screen (its polygons are drawn only there) */
        const float x0 = SDL_max(d->src_x, 0.0f), y0 = SDL_max(d->src_y, 0.0f);
        const float x1 = SDL_min(d->src_x + d->src_w, 256.0f), y1 = SDL_min(d->src_y + d->src_h, 192.0f);
        char name[64];
        if (d->hide || d->group != KHDAYS_SHAPE3D_HUD || x1 <= x0 || y1 <= y0) {
            continue;
        }
        SDL_snprintf(name, sizeof(name), "3d hud %.0f,%.0f %.0fx%.0f", (double)d->src_x, (double)d->src_y,
                     (double)d->src_w, (double)d->src_h);
        hud_piece(name, d->x + (x0 - d->src_x) * d->scale, d->y + (y0 - d->src_y) * d->scale,
                  d->x + (x1 - d->src_x) * d->scale, d->y + (y1 - d->src_y) * d->scale, frame, made);
    }
}

/* The lower-screen view never goes below the picture any more (round 9: portrait has no room for it, the
 * owner wants a single screen). Everywhere it is asked for, it is drawn over the picture, whole in the
 * middle or the 0.62 inset at the right, inside the visible safe area -- the composition's own placement
 * (ui/composition.c add_lower_view), or draw_fill's / draw_screens' for a scene showing both screens. */
static int view_below(int cols, SDL_FRect *at)
{
    (void)cols;
    (void)at;
    return 0;
}
#endif

/* The width of engine A's screen for the aspect setting, in DS pixels: 256 at 4:3; 342 at 16:9 and 308
 * at 16:10 (rounded up to even, so the DS's 256 columns sit whole in the middle); for "window", as wide
 * as the window at the screens' height, up to three times the DS's. */
static int columns_now(void)
{
    int pw = 0, ph = 0, n;
    if (device == NULL || !raster_ready || side_by_side()) {
        return W;
    }
    switch (video.aspect) {
    case KHDAYS_ASPECT_16_9: return 342;
    case KHDAYS_ASPECT_16_10: return 308;
    case KHDAYS_ASPECT_WINDOW:
        picture_area(&pw, &ph);
        /* the window's width at the picture's height: 384 lines for two screens, 192 for one */
        n = ph > 0 ? (int)((double)pw * (video.one_screen ? H : 2 * H) / ph) & ~1 : W;
        return n < W ? W : n > 3 * W ? 3 * W : n;
    default: return W;
    }
}

/* The window's pixels a DS pixel the picture is shown at: the presentation
 * (the picture's columns, one screen's rows or two) fitted into the window. */
static float shown_scale(void)
{
    int pw = 0, ph = 0;
    const KhdaysTwoScreensLayout two = khdays_two_screens_layout(side_by_side(), columns_now(), W, W);
    const int across = video.one_screen ? columns_now() : two.width, rows = video.one_screen ? H : two.height;
    float sx, sy;
    picture_area(&pw, &ph);
    sx = (float)pw / (float)across;
    sy = (float)ph / (float)rows;
#ifdef KHDAYS_MOBILE
    if (fill_now()) {
        /* covering the window (OVERSCAN): the larger of the two, over the presentation's 192 rows (round 9:
         * no room below the picture in either orientation) */
        sy = (float)ph / (float)H;
        return sx > sy ? sx : sy;
    }
#endif
    return sx < sy ? sx : sy;
}

/* The internal resolution now: the setting, or for "window" the window's own size (smooth scaling:
 * the whole multiple at least as large, shrunk on the card; sharp: the largest that fits with square
 * DS pixels). If the card could not make a scale (refused_scale) the next one down is used. */
static int auto_scale(int window_scale);

static int scale_now(void)
{
    int n = video.internal_resolution;
    if (n == KHDAYS_RESOLUTION_WINDOW || n == KHDAYS_RESOLUTION_AUTO) {
        const float s = shown_scale();
        n = video.smooth_scaling ? (int)SDL_ceilf(s - 0.01f) : (int)SDL_floorf(s);
        n = n < 1 ? 1 : n;
        if (video.internal_resolution == KHDAYS_RESOLUTION_AUTO) {
            n = auto_scale(n);
        }
    }
    if (refused_scale > 1 && n >= refused_scale) {
        n = refused_scale - 1;
    }
    return n;
}

/* internal_resolution = auto (profile.h, the phone's default): the window's scale `n`, made smaller until the 3D's
 * picture (the picture's columns by the DS's 192 rows, at the scale) is no larger than about 1088 x 768 pixels --
 * the unfolded Duo lying at 4x, which held 60 pictures a second at the DS's pace on the phone (the owner,
 * 2026-11-21), where the window's 10x ran at about 10. KHDAYS_AUTO_PIXELS=N changes the budget. */
static int auto_scale(int n)
{
    static long budget = -1;
    const long columns = columns_now();
    if (budget < 0) {
        const char *v = SDL_getenv("KHDAYS_AUTO_PIXELS");
        budget = v != NULL && SDL_atoi(v) > 0 ? SDL_atoi(v) : 1088L * 768L;
    }
    while (n > 1 && (long)n * columns * n * H > budget) {
        --n;
    }
    return n;
}

/* Whether the 2D's scale is kept to a pixel budget (KHDAYS_AUTO_2D_PIXELS). On the phone always, whatever
 * internal_resolution says: a screen with the card's 3D under it -- every field and battle, engine A -- is
 * composed at every output pixel (`compose2d.hlsl`, the 2D once a DS dot's PRE_EACH dots; docs/RENDERING.md),
 * so the window's own scale multiplies the field's 2D cost, and the composition is finer than the display can
 * show anyway: the owner's phone, 2026-11-23, composed the field's 2D at 13x (3328 x 2496) for a 1880 px wide
 * window -- 14 to 33 ms a picture on the card, 26-36 pictures a second -- while the title's 2D, which reads no
 * 3D and so takes the once-a-dot path (a dot composed once, its pixels copied), cost 4-6 ms at the same 13x.
 * Elsewhere only internal_resolution = auto does (desktop runs keep the setting the player chose). */
static int cap_2d_now(void)
{
#ifdef KHDAYS_MOBILE
    return 1;
#else
    return video.internal_resolution == KHDAYS_RESOLUTION_AUTO;
#endif
}

/* The 2D's scale over a 3D at `n3d`: the window's own (smooth scaling: the whole multiple at least as large,
 * shrunk on the card; sharp: the largest that fits), so the HUD, menus and text stay as sharp as the window
 * whatever the internal resolution; the 3D's when that is finer (an internal resolution above the
 * window's). The 2D check (KHDAYS_GFX=check) compares at the 3D's. */
static int scale2d_now(int n3d)
{
    const float s = shown_scale();
    const int windowed = video.smooth_scaling ? (int)SDL_ceilf(s - 0.01f) : (int)SDL_floorf(s);
    int n = windowed;
    if (cap_2d_now()) {
        /* the 2D kept to twice the 3D's pixels (KHDAYS_AUTO_2D_PIXELS; 0 the window's own scale, uncapped).
         * Sharp, the DS's own pixels come out the same at any whole scale -- each 10 or 11 of the screen's at
         * the unfolded phone's 10.45 -- so only what is finer than them (a mod's HD tiles and fonts, the HD
         * pack's HUD pieces) is drawn coarser: at 5x instead of 14x upright on the phone. */
        static long budget = -1;
        const long columns = columns_now();
        if (budget < 0) {
            const char *v = SDL_getenv("KHDAYS_AUTO_2D_PIXELS");
            budget = v != NULL ? SDL_atoi(v) : 2L * 1088L * 768L;
        }
        while (budget > 0 && n > n3d && (long)n * columns * n * H > budget) {
            --n;
        }
        if (n < windowed) {
            /* one line each time the cap bites anew (the phone's console says what the picture cost) */
            static int last_windowed = -1, last_n = -1;
            if (windowed != last_windowed || n != last_n) {
                fprintf(stderr,
                        "graphics: the 2D at %dx: the window's %dx (%d x %d) kept to %ld pixels or fewer "
                        "(KHDAYS_AUTO_2D_PIXELS)\n",
                        n, windowed, (int)(columns * windowed), H * windowed, budget);
                last_windowed = windowed;
                last_n = n;
            }
        }
    }
    if (port2d_mode == 2 || n < n3d) {
        n = n3d;
    }
    return n < 1 ? 1 : n;
}

/* Whether engine A's 3D is drawn on the graphics card: at an internal
 * resolution above 1, or wider than the DS's. */
static int drawing_3d(void)
{
    /* (on one screen: always, with its 3D as wide as the picture) */
    return device != NULL && raster_ready && (scale_now() > 1 || columns_now() > W || video.one_screen);
}

int khdays_present_wants(void)
{
    /* not at a scale the device refused: then the 1x picture is shown */
    int wants = drawing_3d() && scale_now() != refused_scale ? KHDAYS_WANT_3D | KHDAYS_WANT_COMPOSITION : 0;
    if (port2d_ready) {
        /* the 3D for engine A's screen; the 2D engines' records only for checking against the old way */
        wants = KHDAYS_WANT_2D | KHDAYS_WANT_3D | (port2d_mode == 2 ? wants : 0);
    }
    if (video.one_screen) {
        wants |= KHDAYS_WANT_SITUATION; /* what the one-screen picture needs to tell the situation */
    }
    return wants;
}

int khdays_present_columns(void)
{
    return drawing_3d() ? columns_now() : W;
}

int khdays_present_scale(void)
{
    return port2d_ready && device != NULL ? scale2d_now(scale_now()) : 1;
}

/* Lays out the picture for its width now: the two screens one above the other or side by side
 * (two_screens.h), the DS's 256 columns of each, fitted to the window. */
static void present_size(int w, int h);

static void lower_view_apply(void);

static void layout(void)
{
    const KhdaysTwoScreensLayout two = khdays_two_screens_layout(side_by_side(), khdays_present_columns(), W, W);
    columns = khdays_present_columns();
    lower_view_apply(); /* (the phone turned: the view over the picture, always) */
    /* one screen: each frame sets what it shows (khdays_present_draw); until then, leave it */
    presented_w = presented_h = 0;
    present_size(video.one_screen ? columns : two.width, video.one_screen ? H : two.height);
}

static void present_latest_again(void);

void khdays_present_resized(void)
{
    layout();
#ifdef KHDAYS_MOBILE
    present_latest_again(); /* the picture for the new shape at once, even while the game stands still */
#endif
}

/* Saves one screen as a PNG; `pixels` are 0x00RRGGBB. */
static void save_png(uint32_t frame, const char *which, const uint32_t *pixels, int w, int h)
{
    char path[512];
    uint8_t *rgba = (uint8_t *)SDL_malloc((size_t)w * (size_t)h * 4);
    const char *error;
    if (rgba == NULL) {
        return;
    }
    for (int i = 0; i < w * h; ++i) {
        rgba[4 * i] = (uint8_t)(pixels[i] >> 16);
        rgba[4 * i + 1] = (uint8_t)(pixels[i] >> 8);
        rgba[4 * i + 2] = (uint8_t)pixels[i];
        rgba[4 * i + 3] = 255;
    }
    SDL_snprintf(path, sizeof(path), "%s/frame_%05u_%s.png", shot_dir, frame, which);
    error = khdays_png_write(path, rgba, w, h);
    if (error != NULL) {
        fprintf(stderr, "host: cannot write %s: %s\n", path, error);
    } else {
        fprintf(stderr, "host: frame saved to %s (%dx%d)\n", path, w, h);
    }
    SDL_free(rgba);
}

/* The texture and width in DS columns a screen shows: engine `engine`'s
 * picture, or for engine B the capture of engine A's kept (the 3D on both
 * screens, gfx_render.c). */
static SDL_Texture *screen_texture(int engine, int *width)
{
    SDL_Texture *captured = engine == 1 ? khdays_gfx_render_captured(renderer, width) : NULL;
    if (captured != NULL) {
        return captured;
    }
    *width = khdays_gfx_render_columns(engine);
    return khdays_gfx_render_texture(renderer, engine);
}

/* The part of a screen's texture, `width` DS columns wide, that holds the
 * DS's own 256 columns: all of it, or the middle of engine A drawn wider. */
static SDL_FRect ds_columns(SDL_Texture *texture, int width)
{
    float pw = 0.0f, ph = 0.0f;
    SDL_FRect part;
    SDL_GetTextureSize(texture, &pw, &ph);
    if (width <= W) {
        part.x = 0.0f;
        part.w = pw;
    } else {
        const float per_column = pw / (float)width;
        part.x = (float)(width - W) / 2.0f * per_column;
        part.w = (float)W * per_column;
    }
    part.y = 0.0f;
    part.h = ph;
    return part;
}

/* KHDAYS_SHOTS_HD: the screens of this frame, as presented, for each shot asked at it or before it not yet taken
 * (`first`: the frame's first picture); with KHDAYS_SHOTS_BETWEEN, the one-screen picture drawn again between it and
 * the next game frame too. */
static void save_shots_now(const KhdaysFramePackage *p, int first);

/* The game's time held while the pictures are read back and written (KHDAYS_HOLD_SHOT): a frame asked is never
 * skipped by the game catching up after a slow write, so frames asked in a row make a smooth picture sequence. */
static void save_shots(const KhdaysFramePackage *p, int first)
{
    /* the game thread's asks: this package's frame, as KHDAYS_SHOTS names one (more asks for it, the same picture) */
    if (first && shot_dir != NULL && SDL_SetAtomicInt(&shots_asked, 0) > 0) {
        Shot *grown = (Shot *)SDL_realloc(shots, (size_t)(shot_count + 1) * sizeof(Shot));
        if (grown != NULL) {
            shots = grown;
            shots[shot_count].frame = p->frame;
            shots[shot_count].after = 0;
            shots[shot_count++].taken = 0;
        }
    }
    if (shot_count == 0) {
        return;
    }
    khdays_clock_hold(KHDAYS_HOLD_SHOT, 1);
    save_shots_now(p, first);
    khdays_clock_hold(KHDAYS_HOLD_SHOT, 0);
}

static void save_shots_now(const KhdaysFramePackage *p, int first)
{
    for (int n = 0; one_drawn && n < shot_count; ++n) {
        int w = 0, h = 0;
        uint32_t *pixels = shots[n].after > 0 ? khdays_gfx_render_read(2, &w, &h) : NULL;
        if (pixels != NULL) {
            char which[48];
            SDL_snprintf(which, sizeof(which), "one_%02d_a%03d", 6 - shots[n].after,
                         (int)SDL_lround(picture_alpha * 1000.0));
            save_png(shots[n].frame, which, pixels, w, h);
            SDL_free(pixels);
            --shots[n].after;
        }
    }
    if (!first) {
        return;
    }
    for (int n = 0; n < shot_count; ++n) {
        if (shots[n].taken || shots[n].frame > p->frame)
            continue;
        shots[n].taken = 1;
        shots[n].after = shots_between ? 5 : 0;
        if (one_drawn) {
            /* the one-screen picture */
            int w = 0, h = 0;
            uint32_t *pixels = khdays_gfx_render_read(2, &w, &h);
            if (pixels != NULL) {
                save_png(p->frame, "one", pixels, w, h);
                SDL_free(pixels);
            }
        } else if (port2d_drawn) {
            /* the port's own screens, as they are presented */
            for (int e = 0; e < 2; ++e) {
                int w = 0, h = 0;
                uint32_t *pixels = khdays_gfx_render_read(e == 1 && khdays_gfx_render_captured_shown() ? 3 : e, &w, &h);
                if (pixels != NULL) {
                    save_png(p->frame, (e == 0) == (p->upper == 0) ? "upper" : "lower", pixels, w, h);
                    SDL_free(pixels);
                }
            }
        } else {
            int w = 0, h = 0;
            uint32_t *a = hd != NULL ? khdays_raster3d_read(&w, &h) : NULL;
            const char *engine_a = p->upper == 0 ? "upper" : "lower";
            if (a != NULL) {
                save_png(p->frame, engine_a, a, w, h);
                SDL_free(a);
            } else {
                save_png(p->frame, engine_a, p->screens[0], W, H);
            }
            save_png(p->frame, p->upper == 0 ? "lower" : "upper", p->screens[1], W, H);
        }
    }
}

/* KHDAYS_PROFILE: counts one frame drawn; `hd_ms` is how long its 3D at N x took (negative: none). */
static void count_frame(const KhdaysFramePackage *p, double hd_ms)
{
    if (last_frame != 0 && p->frame > last_frame + 1 + p->alike) {
        stats.not_drawn += (int)(p->frame - last_frame - 1 - p->alike); /* not counting frames that showed the same */
    }
    last_frame = p->frame;
    if (hd_ms >= 0) {
        stats.hd_frames++;
        stats.hd_ms += hd_ms;
        stats.hd_max_ms = hd_ms > stats.hd_max_ms ? hd_ms : stats.hd_max_ms;
    }
    if (++stats.frames == 300) {
        fprintf(stderr,
                "host: 300 frames drawn, %d frames the game showed not drawn; %d at internal resolution %d, "
                "prepared in %.2f ms on average, %.2f at most\n",
                stats.not_drawn, stats.hd_frames, scale_now(), stats.hd_frames ? stats.hd_ms / stats.hd_frames : 0.0,
                stats.hd_max_ms);
        {
            /* the screens kept from the picture before (gfx_render.c kept_screen), of the pictures drawn meanwhile */
            static unsigned kept_before[2];
            const unsigned kept_a = khdays_gfx_render_kept(0), kept_b = khdays_gfx_render_kept(1);
            fprintf(stderr, "host: meanwhile engine A's screen was kept %u times and engine B's %u\n",
                    kept_a - kept_before[0], kept_b - kept_before[1]);
            kept_before[0] = kept_a;
            kept_before[1] = kept_b;
        }
        SDL_zero(stats);
    }
}

/* KHDAYS_GFX=check at N x: compares engine A as the port composed it with the
 * same 3D composed the old way (gpu_raster3d.c's records). */
static void port2d_compare_hd(const KhdaysFramePackage *p, int scale)
{
    int w = 0, h = 0, w2 = 0, h2 = 0;
    uint32_t *mine = khdays_gfx_render_read(0, &w, &h), *old = NULL;
    unsigned long long differing = 0;
    khdays_raster3d_set_fine(0);
    if (mine != NULL && khdays_raster3d_draw(p, scale, video.texture_smoothing)) {
        old = khdays_raster3d_read(&w2, &h2);
    }
    if (mine != NULL && old != NULL && w == w2 && h == h2) {
        for (int i = 0; i < w * h; ++i) {
            differing += (mine[i] & 0xffffff) != (old[i] & 0xffffff);
        }
        if (differing != 0 && port2d_check.pixels == 0) {
            fprintf(stderr,
                    "host: the port's 2D at %dx: frame %u, engine A differs from the old composition in %llu "
                    "pixels\n",
                    scale, p->frame, differing);
            if (SDL_getenv("KHDAYS_SHOT_DIR") != NULL) {
                /* save both pictures, to look at */
                const char *saved = shot_dir;
                shot_dir = SDL_getenv("KHDAYS_SHOT_DIR");
                save_png(p->frame, "gfxcheck_port", mine, w, h);
                save_png(p->frame, "gfxcheck_old", old, w, h);
                shot_dir = saved;
            }
        }
        port2d_check.pixels += differing;
    }
    SDL_free(mine);
    SDL_free(old);
    if (++port2d_check.frames == 300) {
        fprintf(stderr, "host: the port's 2D at %dx against the old composition: %llu pixels differed in 300 frames\n",
                scale, port2d_check.pixels);
        port2d_check.frames = 0;
        port2d_check.pixels = 0;
    }
}

/* KHDAYS_GFX=check: reads the port's screens back and compares them with the 2D engines'. */
static void port2d_compare(const KhdaysFramePackage *p)
{
    for (int e = 0; e < 2; ++e) {
        int w = 0, h = 0;
        uint32_t *mine = khdays_gfx_render_read(e, &w, &h);
        unsigned long long differing = 0;
        if (mine == NULL || w != W || h != H) {
            SDL_free(mine);
            continue;
        }
        for (int i = 0; i < W * H; ++i) {
            differing += (mine[i] & 0xffffff) != (p->screens[e][i] & 0xffffff);
        }
        if (differing != 0 && port2d_check.pixels == 0) {
            fprintf(stderr, "host: the port's 2D: frame %u, engine %c differs in %llu pixels\n", p->frame,
                    e ? 'B' : 'A', differing);
        }
        port2d_check.pixels += differing;
        SDL_free(mine);
    }
    if (++port2d_check.frames == 300) {
        fprintf(stderr, "host: the port's 2D against the 2D engines: %llu pixels differed in 300 frames\n",
                port2d_check.pixels);
        port2d_check.frames = 0;
        port2d_check.pixels = 0;
    }
}

/* --- The 3D at the monitor's refresh rate ---------------- */

/* The 3D lists of the latest game frames since a cut, up to three (the oldest first), when the game made each (its
 * clock) and the screen each is on. A picture shows the game's time a steady while ago (`picture_delay`): a game
 * frame and the longest the latest lists took to reach the window, so the next list is there before the picture
 * reaches the newest -- placed between the two lists about that time. Placed from each list's arrival instead, it
 * stood still for a refresh whenever a list reached the window later than the one before: a display not a multiple
 * of the game's 30 pictures a second (144, 165 Hz) takes them 5 and 6 refreshes apart, so the camera stuttered some
 * three times a second (seen 2026-11-06 at 165 Hz: 427 times in 157 s of play, none since; the picture 6.5 ms
 * later). */
#define KEPT_LISTS 3
static KhdaysG3dList logic_list[KEPT_LISTS];
static uint64_t logic_time[KEPT_LISTS];
static uint8_t logic_upper[KEPT_LISTS];
/* each kept list's native sequences (the lock-on marks, the heart counter, the prizes): a polygon of them names
 * the program made with its own list, so a picture between two older lists is drawn with the newer one's, not
 * with the latest package's -- its pieces were left out of such pictures. logic_programs[i] is the row of list i */
static KhdaysSequenceImage program_rows[KEPT_LISTS][KSI_3D_PROGRAMS];
static uint8_t logic_programs[KEPT_LISTS] = {0, 1, 2};
_Static_assert(KEPT_LISTS == 3, "logic_programs names a row for each kept list");
static uint32_t logic_serial = ~0u;
static int logic_count, logic_cut;
static int logic_pair = -1; /* the older of the two lists the last picture was placed between (-1 none) */
static uint64_t logic_arrival; /* the VBlank of the package that brought the newest list (smooth_unblocked) */
/* how long the latest lists took from being made to being taken by the window, for picture_delay */
#define LATE_KEPT 32
static uint64_t logic_late[LATE_KEPT];
static int late_count, late_next;
static KhdaysG3dList between; /* the list being drawn, interpolated */
static KhdaysG3dInterp interp;
static const KhdaysFramePackage *latest; /* the package shown now */
static int latest_drawn_by_card;         /* its 3D was drawn by the graphics card */
static int backdrop_moving;              /* its one-screen picture has an animated backdrop */
/* That picture's settings buttons (KhdaysButton rectangles, 4 floats each, in the backdrop's
 * texels), the backdrop's size and anchor, and where the window drew the one picture
 * (khdays_present_draw: its left and width, in the renderer's logical units). */
static float *settings_buttons;
static int settings_button_count, settings_button_room;
static float button_picture_w, button_picture_h, button_ax, button_ay;
static int button_fit;
static float one_at_x, one_at_w;
static float one_at_y, one_at_h; /* its top and height (the presentation's 192 rows, unless shown smaller) */
static uint64_t last_refresh; /* the game's time of the last picture */

/* The field's room change (Ov002_UpdateSceneFrame): a quad of the world's shape growing or shrinking about the
 * view's middle, and black rectangles round it over the DS's 256 columns only (a scaled W: widescreen neither
 * stretches nor covers them). While the wipe runs (the package's `field_wipe`), the picture made from a list
 * holding that quad -- its texture (A5I3 64 x 32, or its HD replacement), in screen space, its middle the
 * view's, 4:3 -- is black outside it over the window's width (`wipe`, in DS dots of the view). */
static struct {
    int on;
    float x0, y0, x1, y1;
} wipe, wipe_next;

static int wipe_polygon(const KhdaysG3dPolygon *p, const KhdaysG3dVertex *v)
{
    const char *name;
    float x0, x1, y0, y1, w, h;
    if (p->count < 3 || (p->flags & (KHDAYS_G3D_HUD | KHDAYS_G3D_MOD)) || ((p->tex >> 26) & 7u) != 6u ||
        ((p->tex >> 20) & 7u) != 3u || ((p->tex >> 23) & 7u) != 2u) {
        return 0; /* the shape: A5I3, 64 x 32 */
    }
    if (p->replacement >= 0) {
        name = khdays_textures_name(p->replacement);
        if (name == NULL || SDL_strstr(name, "ba/tr/") == NULL || SDL_strstr(name, "_wipe") == NULL) {
            return 0;
        }
    }
    x0 = x1 = v[0].x;
    y0 = y1 = v[0].y;
    for (int k = 0; k < p->count; ++k) {
        if (SDL_fabsf(v[k].w - v[0].w) > 0.5f) {
            return 0; /* not drawn in screen space */
        }
        x0 = SDL_min(x0, v[k].x);
        x1 = SDL_max(x1, v[k].x);
        y0 = SDL_min(y0, v[k].y);
        y1 = SDL_max(y1, v[k].y);
    }
    w = x1 - x0;
    h = y1 - y0;
    if (w < 2.0f || h < 2.0f || SDL_fabsf((x0 + x1) / 2 - W / 2.0f) > 1.5f ||
        SDL_fabsf((y0 + y1) / 2 - H / 2.0f) > 1.5f) {
        return 0; /* the view's middle */
    }
    /* 4:3, unless cut at the top and bottom of the view (then wider than it, and centred) */
    return SDL_fabsf(w / h - 4.0f / 3.0f) < 0.04f || (y0 <= 0.5f && y1 >= (float)H - 0.5f && w >= (float)W - 1.0f);
}

static void find_wipe(const KhdaysG3dList *list)
{
    SDL_zero(wipe_next);
    if (list == NULL || list->polys == NULL || list->verts == NULL) {
        return;
    }
    for (int i = 0; i < list->npolys; ++i) {
        const KhdaysG3dPolygon *p = &list->polys[i];
        const KhdaysG3dVertex *v = &list->verts[p->first];
        if (p->first < 0 || p->first + p->count > list->nverts || !wipe_polygon(p, v)) {
            continue;
        }
        for (int k = 0; k < p->count; ++k) {
            if (!wipe_next.on) {
                wipe_next.x0 = wipe_next.x1 = v[k].x;
                wipe_next.y0 = wipe_next.y1 = v[k].y;
                wipe_next.on = 1;
            }
            wipe_next.x0 = SDL_min(wipe_next.x0, v[k].x);
            wipe_next.x1 = SDL_max(wipe_next.x1, v[k].x);
            wipe_next.y0 = SDL_min(wipe_next.y0, v[k].y);
            wipe_next.y1 = SDL_max(wipe_next.y1, v[k].y);
        }
        return; /* the game draws one */
    }
}

/* Black outside the wipe's quad, the picture at `at` (logical units: DS dots), the DS's columns in its
 * middle. Half a dot inside the quad's edge: its border texels are the cover's black anyway. */
static void draw_wipe(const SDL_FRect *at, float k)
{
    /* (`k`: the picture's size there, 1 but on the phone for a picture made wider than it is shown now;
     * the phone upright has the picture at the top of a taller presentation: the bands end at its foot) */
    const float ds0 = at->x + (at->w - (float)W * k) / 2;
    const float x0 = ds0 + (wipe.x0 + 0.5f) * k, x1 = ds0 + (wipe.x1 - 0.5f) * k;
    const float y0 = at->y + (wipe.y0 + 0.5f) * k, y1 = at->y + (wipe.y1 - 0.5f) * k;
    const float left = 0.0f, right = (float)columns, top = at->y, bottom = at->y + at->h;
    const SDL_FRect bands[4] = {{left, top, right - left, SDL_max(y0 - top, 0.0f)},
                                {left, y1, right - left, SDL_max(bottom - y1, 0.0f)},
                                {left, y0, SDL_max(x0 - left, 0.0f), SDL_max(y1 - y0, 0.0f)},
                                {x1, y0, SDL_max(right - x1, 0.0f), SDL_max(y1 - y0, 0.0f)}};
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    for (int i = 0; i < 4; ++i) {
        if (bands[i].w > 0.0f && bands[i].h > 0.0f) {
            SDL_RenderFillRect(renderer, &bands[i]);
        }
    }
}

static void fps_count(void); /* Video: Show FPS (below) */

/* How the camera went from list `a` to list `b` (their view matrices: a world point w is w R + t in
 * the camera's space, which looks down -z): the cosine of the angle it turned, how far its matrix's
 * translation moved, and the point on its view axis it turned about -- `pivot` that point's distance
 * in front, `drift` how far it then is from b's view axis, `depth` its distance in front of b. */
typedef struct CameraStep {
    double cosine, moved, pivot, drift, depth;
} CameraStep;

static int camera_step(const KhdaysG3dList *a, const KhdaysG3dList *b, CameraStep *step);
static int camera_cut(const KhdaysG3dList *a, const KhdaysG3dList *b);

/* KHDAYS_FRAME_LOG=1 writes a line per picture to saves/logs/frames-<time>.log. */
static FILE *frame_log;
static int frame_log_tried;

static void log_picture(const char *what, double alpha)
{
    if (!frame_log_tried) {
        frame_log_tried = 1;
        if (SDL_getenv("KHDAYS_FRAME_LOG") != NULL) {
            char path[256];
            SDL_Time now;
            SDL_DateTime t;
            SDL_GetCurrentTime(&now);
            SDL_TimeToDateTime(now, &t, true);
            char logs[160];
            SDL_snprintf(logs, sizeof(logs), "%s/logs", khdays_host_user_folder()); /* the user's, as the session log */
            SDL_snprintf(path, sizeof(path), "%s/frames-%04d%02d%02d-%02d%02d%02d.log", logs, t.year, t.month, t.day,
                         t.hour, t.minute, t.second);
            khdays_fs_create_directory(logs);
            frame_log = fopen(path, "w");
            if (frame_log != NULL) {
                fprintf(frame_log, "# ms (the game's time), logic frame, alpha, polygons placed between / all, what, "
                                   "the two lists' times, the camera's step, the newer list's flushes, a cut, the "
                                   "polygons drawn where the newer list has them: the KH2 effects' and markers', "
                                   "those moved too far\n");
            }
        }
    }
    if (frame_log != NULL) {
        /* the camera's step between the two lists (camera_step): the degrees it turned, its move, and
         * the point it turned about */
        CameraStep step = {1.0, 0.0, 0.0, 0.0, 0.0};
        const int a = logic_pair >= 0 ? logic_pair : logic_count >= 2 ? logic_count - 2 : 0, b = a + 1;
        if (logic_count >= 2) {
            camera_step(&logic_list[a], &logic_list[b], &step);
        }
        fprintf(frame_log,
                "%.3f %u %.3f %d/%d %s %.3f %.3f moved %.4f turned %.3f pivot %.3f drift %.4f depth %.3f %d %d "
                "effects %d jumped %d\n",
                (double)khdays_clock_cycles() * 1000.0 / KHDAYS_CLOCK_HZ, logic_serial, alpha, interp.matched,
                interp.polygons, what, (double)logic_time[a] * 1000.0 / KHDAYS_CLOCK_HZ,
                (double)logic_time[b] * 1000.0 / KHDAYS_CLOCK_HZ, step.moved,
                acos(step.cosine > 1.0    ? 1.0
                     : step.cosine < -1.0 ? -1.0
                                          : step.cosine) *
                    180.0 / 3.14159265358979,
                step.pivot, step.drift, step.depth, logic_list[b].flushes, logic_cut, interp.effects, interp.jumped);
    }
}

/* Takes a package's 3D list as the newest game frame's, when its serial changed. */
static void note_logic_frame(const KhdaysFramePackage *p)
{
    int at = logic_count;
    if (!(p->wants & KHDAYS_WANT_3D) || p->list3d_serial == logic_serial) {
        return;
    }
    for (int n = 0; n < shot_count; ++n) {
        if (shots[n].after > 0) {
            return; /* KHDAYS_SHOTS_BETWEEN: the same game frames until its pictures are taken */
        }
    }
    if (at == KEPT_LISTS) {
        const KhdaysG3dList oldest = logic_list[0]; /* its memory reused for the copy */
        const uint8_t oldest_programs = logic_programs[0];
        for (int i = 0; i + 1 < KEPT_LISTS; ++i) {
            logic_list[i] = logic_list[i + 1];
            logic_time[i] = logic_time[i + 1];
            logic_upper[i] = logic_upper[i + 1];
            logic_programs[i] = logic_programs[i + 1];
        }
        logic_list[--at] = oldest;
        logic_programs[at] = oldest_programs;
    }
    logic_serial = p->list3d_serial;
    logic_arrival = p->time;
    if (!khdays_g3d_list_copy(&logic_list[at], &p->list3d)) {
        logic_count = 0; /* out of memory: no interpolation until there are two lists again */
        return;
    }
    logic_time[at] = p->list3d_time;
    logic_upper[at] = p->upper;
    memcpy(program_rows[logic_programs[at]], p->sequence3d_images, sizeof(program_rows[0]));
    /* a cut (the game's, the camera's, or the 3D on the other screen: the 3D on both screens, one VBlank the
     * upper's, the next the lower's): nothing between it and the lists before, which are let go -- drawn after it,
     * they would show what the screens had before it, their textures perhaps gone */
    /* (two lists of one time: the clock held while a shot was written, KHDAYS_SHOTS_HD -- not a cut then) */
    logic_cut = at > 0 && (p->list3d_cut || p->upper != logic_upper[at - 1] || logic_time[at] < logic_time[at - 1] ||
                           (logic_time[at] == logic_time[at - 1] && shot_count == 0) ||
                           camera_cut(&logic_list[at - 1], &logic_list[at]));
    if (logic_cut) {
        const KhdaysG3dList kept = logic_list[0];
        const uint8_t kept_programs = logic_programs[0];
        logic_list[0] = logic_list[at];
        logic_list[at] = kept;
        logic_programs[0] = logic_programs[at];
        logic_programs[at] = kept_programs;
        logic_time[0] = logic_time[at];
        logic_upper[0] = logic_upper[at];
        at = 0;
    }
    logic_count = at + 1;
    if (khdays_clock_cycles() > p->list3d_time) {
        /* (the game's time as the window takes it: the package waits for the window's next refresh) */
        logic_late[late_next] = khdays_clock_cycles() - p->list3d_time;
        late_next = (late_next + 1) % LATE_KEPT;
        late_count += late_count < LATE_KEPT;
    }
}

/* How long ago (the game's clock) a picture shows: the latest game frame's length and the longest the latest lists
 * took to be taken (one more than two game frames late, a hitch, not counted). */
static uint64_t picture_delay(void)
{
    const uint64_t period = logic_time[logic_count - 1] - logic_time[logic_count - 2];
    uint64_t late = 0;
    for (int i = 0; i < late_count; ++i) {
        if (logic_late[i] <= 2 * period && logic_late[i] > late) {
            late = logic_late[i];
        }
    }
    return period + late;
}

static int camera_step(const KhdaysG3dList *a, const KhdaysG3dList *b, CameraStep *step)
{
    double r[3][3], s[3][3], m[3][3], t1[3], t2[3], c[3], trace = 0.0, moved = 0.0, along;
    if (a->flushes == 0 || b->flushes == 0) {
        return 0;
    }
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            r[i][j] = (double)a->camera[3 * i + j] / 4096.0;
            s[i][j] = (double)b->camera[3 * i + j] / 4096.0;
        }
        t1[i] = (double)a->camera[9 + i] / 4096.0;
        t2[i] = (double)b->camera[9 + i] / 4096.0;
        moved += (t2[i] - t1[i]) * (t2[i] - t1[i]);
    }
    /* m = r^T s takes a's camera space to b's: q2 = (q1 - t1) m + t2 */
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            m[i][j] = r[0][i] * s[0][j] + r[1][i] * s[1][j] + r[2][i] * s[2][j];
        }
        trace += m[i][i];
    }
    for (int j = 0; j < 3; ++j) {
        c[j] = t2[j] - (t1[0] * m[0][j] + t1[1] * m[1][j] + t1[2] * m[2][j]);
    }
    /* a's axis point (0, 0, -d) lands at c - d m[2]: the d that keeps it nearest b's axis */
    along = m[2][0] * m[2][0] + m[2][1] * m[2][1];
    step->cosine = (trace - 1.0) / 2.0; /* trace(r^T s) = 1 + 2 cos(angle) */
    step->moved = sqrt(moved);
    step->pivot = along > 1e-9 ? (m[2][0] * c[0] + m[2][1] * c[1]) / along : 0.0;
    step->drift = hypot(c[0] - step->pivot * m[2][0], c[1] - step->pivot * m[2][1]);
    step->depth = step->pivot * m[2][2] - c[2];
    return 1;
}

/* Whether the camera cut between two lists: it turned more than the field camera can in one game
 * frame (Ov002_Camera_UpdateFollow caps its turn at 0xa00, 14.06 degrees), or it moved more than 1.0
 * (normal frames move at most about 0.05, a cutscene's cuts 3.2 or more) other than by turning about
 * a point in front of it that stays in the middle of the view (the field camera turned around the
 * player: that point moves no more than 1.0, nearer or aside). */
static int camera_cut(const KhdaysG3dList *a, const KhdaysG3dList *b)
{
    CameraStep step;
    if (!camera_step(a, b, &step)) {
        return 0;
    }
    if (step.cosine < cos(14.0625 * 3.14159265358979 / 180.0)) {
        return 1;
    }
    return step.moved > 1.0 && !(step.pivot > 0.0 && step.drift <= 1.0 && fabs(step.depth - step.pivot) <= 1.0);
}

/* The smooth pace without VSync: while the screen's lock holds (clock.h: the game's VBlanks a few ms
 * before the screen's refreshes, at 60, 120 or 240 Hz), each package is drawn as it comes, as at the DS's
 * pace -- presented without waiting (MAILBOX), shown at the coming refresh -- and with more than one
 * refresh a VBlank a picture is drawn at each refresh between packages (khdays_present_between_due_ms).
 * With VSync the window's thread waited in each present for most of a refresh, the presses with it, and
 * each picture was shown a refresh after it was drawn. The refreshes a VBlank, or 0 (the lock off: the
 * screen at 75 or 144 Hz, a session, the time held; KHDAYS_SMOOTH_VSYNC=1) -- VSync then, as before. */
static int smooth_unblocked(void)
{
    static int vsync = -1;
    if (vsync < 0) {
        const char *v = SDL_getenv("KHDAYS_SMOOTH_VSYNC");
        vsync = v != NULL && v[0] != '\0' && v[0] != '0';
    }
    return vsync ? 0 : khdays_clock_screen_refreshes();
}

/* --- The phone's picture rate (picture_pace.h) ------------------------------------------------------------
 * On the phone, at picture_pace = smooth, the window draws 120 pictures a second while they hold their time,
 * 60 when they do not or the phone is hot (thermal state serious), the game's own at critical; the game keeps
 * the DS's rate throughout. Elsewhere it is off (the screen's refreshes, as upstream), unless
 * KHDAYS_PICTURE_RATE=auto|120|60|game asks (also on the phone: 120, 60 and game pin it there). */
static KhdaysPace pace;
static int pace_mode = -1; /* 0 off, 1 the rule, 2 pinned (KHDAYS_PICTURE_RATE); -1 not decided yet */
static int pace_pinned = KHDAYS_PACE_SCREEN;
static int pace_asked_hz; /* the rate last asked of the display (iOS's display link) */
static Uint64 pace_thermal_ns; /* when the thermal state was last read */
#define VBLANK_NS ((Uint64)((double)KHDAYS_CYCLES_PER_FRAME / KHDAYS_CLOCK_HZ * 1e9))

static void pace_decide(void)
{
    const char *v = SDL_getenv("KHDAYS_PICTURE_RATE");
#ifdef KHDAYS_MOBILE
    pace_mode = 1;
#else
    pace_mode = 0;
#endif
    if (v != NULL && v[0] != '\0') {
        if (SDL_strcasecmp(v, "auto") == 0) {
            pace_mode = 1;
        } else if (SDL_strcmp(v, "120") == 0 || SDL_strcasecmp(v, "screen") == 0) {
            pace_mode = 2;
            pace_pinned = KHDAYS_PACE_SCREEN;
        } else if (SDL_strcmp(v, "60") == 0) {
            pace_mode = 2;
            pace_pinned = KHDAYS_PACE_VBLANK;
        } else if (SDL_strcmp(v, "30") == 0 || SDL_strcasecmp(v, "game") == 0) {
            pace_mode = 2;
            pace_pinned = KHDAYS_PACE_GAME;
        } else {
            fprintf(stderr, "pace: KHDAYS_PICTURE_RATE=%s is not auto, 120, 60 or game: %s\n", v,
                    pace_mode ? "the rule" : "off");
        }
    }
    khdays_pace_init(&pace, pace_mode == 2 ? pace_pinned : KHDAYS_PACE_SCREEN, KHDAYS_PACE_SCREEN, SDL_GetTicksNS());
}

/* Whether the picture rate is chosen here (not at picture_pace = ds: the player's choice, exact). */
static int pace_on(void)
{
    if (pace_mode < 0) {
        pace_decide();
    }
    return pace_mode != 0 && !video.picture_ds;
}

static int pace_level(void)
{
    return pace_on() ? pace.level : KHDAYS_PACE_SCREEN;
}

/* The DS's pace: the player's, or the game's own pictures chosen here. */
static int pace_ds(void)
{
    return video.picture_ds || pace_level() == KHDAYS_PACE_GAME;
}

/* The screen's refreshes a VBlank the pictures follow: smooth_unblocked's, but one below the screen's rate. */
static int pace_refreshes(void)
{
    const int r = smooth_unblocked();
    return r > 1 && pace_level() < KHDAYS_PACE_SCREEN ? 1 : r;
}

/* The most refreshes a VBlank the screen can show (iOS: its maximumFramesPerSecond, whatever the display link
 * is asked for now); else the screen's lock's, 1 when it is off. */
static int screen_most_refreshes(void)
{
    int r = smooth_unblocked();
#ifdef KHDAYS_MOBILE
    const int hz = khdays_ios_screen_most_hz();
    if (hz > 0) {
        r = (int)((double)hz * VBLANK_NS / 1e9 + 0.5);
    }
#endif
    return r < 1 ? 1 : r;
}

/* The time the picture being made has: a refresh at 120 (drawn for one of the screen's refreshes between the
 * game's VBlanks), else a VBlank; 0 with the screen's lock off (VSync paces the pictures: no time to miss). */
static Uint64 pace_budget(void)
{
    const int r = pace_refreshes();
    if (smooth_unblocked() <= 0) {
        return 0;
    }
    return r > 1 && khdays_present_smooth() ? VBLANK_NS / (Uint64)r : VBLANK_NS;
}

static void pace_tell_display(void)
{
#ifdef KHDAYS_MOBILE
    /* the display link asked for the rate (the screen at 60 cools the phone and keeps the clock's lock at 60) */
    /* (picture_pace = ds: nothing is drawn between the game's VBlanks, so the screen at 60 too) */
    const int most = khdays_ios_screen_most_hz();
    const int hz = !video.picture_ds && pace_level() == KHDAYS_PACE_SCREEN && most > 0 ? most : 60;
    if (hz != pace_asked_hz) {
        pace_asked_hz = hz;
        khdays_ios_picture_rate(hz);
    }
#endif
}

/* Called at each picture: the thermal state now and then, the screen, the rule's second. */
static void pace_tick(void)
{
    const Uint64 now = SDL_GetTicksNS();
    const int most = screen_most_refreshes();
    int was;
    if (!pace_on()) {
        pace_tell_display();
        return;
    }
    was = pace.level;
    if (pace_thermal_ns == 0 || now - pace_thermal_ns >= 500000000u) {
#ifdef KHDAYS_MOBILE
        khdays_pace_thermal(&pace, khdays_ios_thermal_state());
#endif
        pace_thermal_ns = now;
    }
    khdays_pace_screen(&pace, most, VBLANK_NS);
    /* the screen's lock off (none to keep to, the app in the background): the screen's own, VSync-paced */
    khdays_pace_set_highest(&pace, pace_mode == 2 ? pace_pinned
                                   : most > 1 || smooth_unblocked() <= 0 ? KHDAYS_PACE_SCREEN
                                                                          : KHDAYS_PACE_VBLANK);
    if (pace_mode == 2) {
        pace.level = pace_pinned; /* (pinned: kept whatever the pictures' times and the heat) */
        pace_tell_display();
        return;
    }
    if (khdays_pace_tick(&pace, now) || pace.level != was) {
        fprintf(stderr, "pace: the picture rate now %s (was %s): %s\n", khdays_pace_name(pace.level, most),
                khdays_pace_name(was, most), pace.why);
        fflush(stderr);
        khdays_log("pace: the picture rate now %s: %s", khdays_pace_name(pace.level, most), pace.why);
    }
    pace_tell_display();
}

/* The list to draw for a picture now: one placed between the two kept game frames about the time it shows
 * (picture_delay), or NULL to draw the package's own (at the DS's pace, without two lists since a cut, or once the
 * newest is reached). */
static const KhdaysG3dList *picture_list(const KhdaysFramePackage *p, double *alpha)
{
    uint64_t now, delay, at_time;
    int forced = 0, a;
    *alpha = 1.0;
    logic_pair = -1;
    for (int n = 0; n < shot_count; ++n) {
        forced |= shots[n].after > 0; /* KHDAYS_SHOTS_BETWEEN: the game frames kept */
    }
    if (pace_ds() || !(p->wants & KHDAYS_WANT_3D) || logic_count < 2 ||
        (p->list3d_serial != logic_serial && !forced)) {
        return NULL;
    }
    now = khdays_clock_cycles();
    if (smooth_unblocked() > 0 && !forced) {
        /* at the screen's refreshes (smooth_unblocked): between the two latest lists, the newer's share by
         * the refreshes since its package came (each picture shown at the refresh after it, the same time
         * on), a refresh's share already at the first -- at 60 Hz half, then the newer whole at the next
         * package, evenly; with a new list each VBlank (a press's early frame), the newest at once */
        const double refresh = (double)KHDAYS_CYCLES_PER_FRAME / pace_refreshes(); /* (60 on the phone: a VBlank) */
        const double since = (double)(now > logic_arrival ? now - logic_arrival : 0u);
        const double period = (double)(logic_time[logic_count - 1] - logic_time[logic_count - 2]);
        const double x = (floor(since / refresh + 0.5) + 1.0) * refresh / period;
        if (x >= 0.999) {
            return NULL; /* the newest reached */
        }
        a = logic_count - 2;
        logic_pair = a;
        *alpha = x;
        khdays_g3d_interp_pair(&interp, logic_time[a], logic_time[a + 1]); /* else a pair named before is kept */
        if (!khdays_g3d_interpolate(&interp, &logic_list[a], &logic_list[a + 1], (float)*alpha, &between)) {
            return NULL;
        }
        return &between;
    }
    delay = picture_delay();
    at_time = forced ? logic_time[logic_count - 2] : now > delay ? now - delay : 0;
    /* (KHDAYS_SHOTS_BETWEEN: the two latest, whatever their times -- the clock held while a shot is written can
       give both the same time, and the pictures between were all the newest's) */
    if (!forced && at_time >= logic_time[logic_count - 1]) {
        return NULL; /* the newest reached */
    }
    for (a = logic_count - 2; !forced && a > 0 && at_time < logic_time[a]; --a) {
    }
    logic_pair = a;
    *alpha = at_time <= logic_time[a] ? 0.0
                                      : (double)(at_time - logic_time[a]) / (double)(logic_time[a + 1] - logic_time[a]);
    for (int n = 0; n < shot_count; ++n) {
        if (shots[n].after > 0) {
            *alpha = shots[n].after > 1 ? (double)(5 - shots[n].after) * 0.25 : 0.999; /* KHDAYS_SHOTS_BETWEEN */
        }
    }
    khdays_g3d_interp_pair(&interp, logic_time[a], logic_time[a + 1]); /* the same two again: their match kept */
    if (!khdays_g3d_interpolate(&interp, &logic_list[a], &logic_list[a + 1], (float)*alpha, &between)) {
        return NULL;
    }
    return &between;
}

static void present(const KhdaysFramePackage *p, int first);

/* Video: Show FPS -- counts the pictures shown (khdays_present_draw), over half a second at a time. */
static unsigned fps_pictures;
static int fps_shown;
static Uint64 fps_since;

static void fps_count(void)
{
    const Uint64 now = SDL_GetTicksNS();
    ++fps_pictures;
    if (fps_since == 0) {
        fps_since = now;
    } else if (now - fps_since >= 500000000u) {
        fps_shown = (int)(fps_pictures / ((double)(now - fps_since) / 1e9) + 0.5);
        fps_pictures = 0;
        fps_since = now;
    }
}

int khdays_present_fps(int *pictures)
{
    *pictures = fps_shown;
    return video.show_fps;
}

/* The session log's speed line, every SPEED_EVERY_NS of pictures (from sonofskywalker3's khdays-358-android beta 13,
 * log "a speed line every 20 seconds of play"): the pictures a second, the game's VBlanks a second beside them (a
 * game at full speed under slow pictures is the card's work, not the game's), the longest wait between two
 * pictures, and what they were drawn with -- the screens as shown, each screen's 2D scale and the 3D's as used (not
 * as set: the phone's cap, a lower screen shown whole), a mod's finer tiles, the picture's pace and antialiasing.
 * A log a player sends in then says by itself whether a slow device is held back by the game or by its graphics
 * card. A wait over SPEED_AWAY_NS (the app put away, a loading) or the settings menu (it draws while the game
 * stands still) starts the count again. */
#define SPEED_EVERY_NS 20000000000u
#define SPEED_AWAY_NS 2000000000u
static struct {
    Uint64 since, last, gap_most;
    unsigned pictures, finer, by_card;
    uint32_t first_frame, first_vblanks;
    /* as the last picture was drawn */
    int n2d, n2d_b, n3d, hd_tiles;
    const char *screens;
} speed;

/* The screens as the pictures are drawn (the session log's speed line): what the composition shows. */
static const char *screens_shown(void)
{
    if (!video.one_screen) {
        return "two screens";
    }
    if (one_kind == KHDAYS_SCREENS_SIDE_BY_SIDE) {
        return "one screen, both side by side";
    }
    if (one_kind == KHDAYS_SCREENS_STACKED) {
        return "one screen, both stacked";
    }
    return "one screen";
}

static void speed_drew(const char *screens, int n2d, int n2d_b, int n3d, int finer)
{
    speed.screens = screens;
    speed.n2d = n2d;
    speed.n2d_b = n2d_b;
    speed.n3d = n3d;
    speed.hd_tiles = finer;
    ++speed.by_card;
    speed.finer += finer != 0;
}

static void speed_count(void)
{
    const Uint64 now = SDL_GetTicksNS();
    const uint32_t vblanks = khdays_events_vblank_count();
    if (!khdays_log_on() || latest == NULL) {
        return;
    }
    if (speed.since == 0 || now - speed.last > SPEED_AWAY_NS || khdays_settings_is_open()) {
        speed.since = speed.last = now;
        speed.gap_most = 0;
        speed.pictures = speed.finer = speed.by_card = 0;
        speed.first_frame = latest->frame;
        speed.first_vblanks = vblanks;
        return;
    }
    ++speed.pictures;
    speed.gap_most = SDL_max(speed.gap_most, now - speed.last);
    speed.last = now;
    if (now - speed.since >= SPEED_EVERY_NS) {
        const double s = (double)(now - speed.since) / 1e9;
        khdays_log("speed: %.0f pictures a second, the game's VBlanks %.0f, the longest wait %.0f ms, over %.0f s; "
                   "%s, the 2D at %dx (the lower screen's at %dx), the 3D at %dx; the card's 2D composed %u "
                   "pictures, %u with a mod's finer tiles; %s pace, antialiasing %s, the picture rate %s",
                   speed.pictures / s, (double)(vblanks - speed.first_vblanks) / s, (double)speed.gap_most / 1e6, s,
                   speed.screens != NULL ? speed.screens : "?", speed.n2d, speed.n2d_b, speed.n3d, speed.by_card,
                   speed.finer, video.picture_ds ? "the DS's" : "smooth", video.antialiasing > 1 ? "on" : "off",
                   khdays_pace_name(pace_level(), screen_most_refreshes()));
        speed.since = now;
        speed.gap_most = 0;
        speed.pictures = speed.finer = speed.by_card = 0;
        speed.first_frame = latest->frame;
        speed.first_vblanks = vblanks;
    }
}

/* The game's pause over an HD scene's paused video: the video's picture as RGBA, taken once a pause
 * (-1 when none could be), in two buffers used in turn, so the next pause's picture is a backdrop
 * the card has not kept (gfx_render.c knows a backdrop by its address). */
static uint8_t *paused_rgba[2];
static size_t paused_capacity[2];
static int paused_turn, paused_w, paused_h, paused_got;

/* One screen: the video's picture behind everything, fitted inside the picture as the video shows,
 * and no 3D. The pause's panel is the upper screen's 2D (seen: engine A's BG3 over the scene's 3D,
 * the 3D alone darkened), which the situation's shapes draw over it; the scene the game holds under
 * the pause is its 3D. */
static void under_paused_video(KhdaysOneScreenDraw *one)
{
    if (paused_got == 0) {
        paused_turn ^= 1;
        uint8_t **rgba = &paused_rgba[paused_turn];
        paused_got = khdays_hd_picture_rgba(rgba, &paused_capacity[paused_turn], &paused_w, &paused_h) ? 1 : -1;
    }
    if (paused_got > 0) {
        one->backdrop = paused_rgba[paused_turn];
        one->backdrop_w = paused_w;
        one->backdrop_h = paused_h;
        one->backdrop_ax = one->backdrop_ay = 0.5f;
        one->backdrop_fit = 1;
        one->animated = 0;
        one->picture_w = one->picture_h = 0;
        one->pieces = NULL;
        one->piece_count = 0;
    }
    one->hide3d_all = 1;
}

int khdays_present_lower_view(void)
{
    return lower_view;
}

/* Tells the composition of the lower-screen view: whether it is on, its style, and whether the window
 * draws it apart instead of in the picture (round 9: never -- it is always drawn over the picture). */
static void lower_view_apply(void)
{
    khdays_composition_set_lower_view(lower_view, video.lower_view == KHDAYS_LOWER_VIEW_INSET);
#ifdef KHDAYS_MOBILE
    khdays_composition_set_lower_view_apart(window != NULL && view_below(columns_now(), NULL));
#endif
}

static void present_latest_again(void)
{
    if (latest != NULL && !device_lost && renderer != NULL) {
        present(latest, 0);
    }
}

void khdays_present_set_lower_view(int on)
{
    lower_view = on != 0;
    lower_view_apply();
    present_latest_again(); /* the picture again, with or without it, even while the game stands still */
}

/* The Moogle Shop's timings, in the session log every 5 seconds while it shows: the game's pictures that
 * reached the window and the VBlanks they cover, the pictures drawn (present: the one-screen picture's
 * situation and composition, the card's 3D and 2D), the window's drawing over them and its presenting,
 * and the shop's screens composed apart (onescreen.c). Each picture of the shop over 25 ms is noted too. */
static struct {
    Uint64 since;
    unsigned packages, presents, redraws, slow;
    uint32_t first_frame, last_frame;
    Uint64 present_ns, present_most, drawing_ns, drawing_most, presenting_ns, presenting_most;
} perf;
static Uint64 package_ns; /* when the latest package came */
static int between_drawn;  /* the pictures drawn since, at the refreshes between packages (smooth_unblocked) */
static int between_owed;   /* and how many are due before the next (120 Hz: one) */

/* The picture being made: the window thread's time for it so far (present), whether one is made and not yet
 * drawn, and the time it has (pace_budget). */
static Uint64 pic_prepare_ns, pic_budget;
static int pic_pending;

/* The summary on the console ("pace:" every KHDAYS_PACE_LOG seconds; 10 on the phone, elsewhere with
 * KHDAYS_PROFILE only): what the pictures cost and the rate chosen. */
static struct {
    Uint64 since;
    unsigned pictures, between, packages, lists, timed;
    Uint64 prepare_ns, draw_ns, present_ns, most_ns;
    u64 busy_cycles;
    uint32_t vblanks;
    unsigned allocations, readbacks, vsyncs;
} sum;
static int sum_period = -1; /* seconds, 0 none */

static void summary_tick(void)
{
    const Uint64 now = SDL_GetTicksNS();
    if (sum_period < 0) {
        const char *v = SDL_getenv("KHDAYS_PACE_LOG");
#ifdef KHDAYS_MOBILE
        sum_period = 10;
#else
        sum_period = profile ? 10 : 0;
#endif
        sum_period = v != NULL ? SDL_atoi(v) : sum_period;
    }
    if (sum_period <= 0) {
        return;
    }
    if (sum.since == 0) {
        SDL_zero(sum);
        sum.since = now;
        sum.busy_cycles = khdays_events_busy_cycles();
        sum.vblanks = khdays_events_vblank_count();
        sum.allocations = khdays_render_allocations;
        sum.readbacks = khdays_render_readbacks;
        sum.vsyncs = vsync_changes;
        return;
    }
    if (now - sum.since < (Uint64)sum_period * 1000000000u) {
        return;
    }
    {
        const double secs = (double)(now - sum.since) / 1e9, n = sum.timed ? (double)sum.timed : 1.0;
        const uint32_t vblanks = khdays_events_vblank_count() - sum.vblanks;
        const u64 busy = khdays_events_busy_cycles() - sum.busy_cycles;
        const int most = screen_most_refreshes();
        char card[200];
        double ms2d = 0.0, ms3d = 0.0;
        int n2d = 0, n3d = 0;
        khdays_gfx_render_gpu_take(&ms2d, &n2d);
        khdays_raster3d_gpu_take(&ms3d, &n3d);
        if (n2d > 0 || n3d > 0) {
            SDL_snprintf(card, sizeof(card), "the card %.2f ms of 2D (%d pictures) and %.2f ms of 3D (%d) a picture, waited for",
                         n2d ? ms2d / n2d : 0.0, n2d, n3d ? ms3d / n3d : 0.0, n3d);
        } else {
            SDL_strlcpy(card, "the card's time not measured (KHDAYS_PROFILE_GPU=1)", sizeof(card));
        }
        fprintf(stderr,
                "pace: %.1f s: %.1f pictures a second (%.1f of the game's packages, %.1f between them), the game's 3D "
                "frames %.1f and VBlanks %.1f a second; a picture %.2f ms on the window's thread (made %.2f, drawn "
                "%.2f, presented %.2f; at most %.2f), the game's thread %.2f ms a VBlank; %s; %.1f allocations and "
                "%.1f read-backs a second, VSync switched %u times; thermal state %s; the 3D at %dx, the 2D at %dx; the "
                "picture rate %s%s "
                "(the screen %d refreshes a VBlank at most), since %.1f s: %s\n",
                secs, sum.pictures / secs, sum.packages / secs, sum.between / secs, sum.lists / secs, vblanks / secs,
                (double)(sum.prepare_ns + sum.draw_ns + sum.present_ns) / 1e6 / n, (double)sum.prepare_ns / 1e6 / n,
                (double)sum.draw_ns / 1e6 / n, (double)sum.present_ns / 1e6 / n, (double)sum.most_ns / 1e6,
                vblanks ? (double)busy * 1000.0 / KHDAYS_CLOCK_HZ / vblanks : 0.0, card,
                (khdays_render_allocations - sum.allocations) / secs, (khdays_render_readbacks - sum.readbacks) / secs,
                vsync_changes - sum.vsyncs, khdays_thermal_name(pace_on() ? pace.thermal : 0), device != NULL ? scale_now() : 0,
                device != NULL ? scale2d_now(scale_now()) : 0,
                video.picture_ds ? "the DS's (picture_pace = ds)" : khdays_pace_name(pace_level(), most),
                !pace_on() ? (video.picture_ds ? "" : ", chosen by no rule here") : pace_mode == 2 ? ", pinned by KHDAYS_PICTURE_RATE" : "",
                most, pace_on() ? (double)(now - pace.changed_at) / 1e9 : 0.0, pace_on() ? pace.why : "-");
        fflush(stderr);
        SDL_zero(sum);
        sum.since = now;
        sum.busy_cycles = khdays_events_busy_cycles();
        sum.vblanks = khdays_events_vblank_count();
        sum.allocations = khdays_render_allocations;
        sum.readbacks = khdays_render_readbacks;
        sum.vsyncs = vsync_changes;
    }
}

static void perf_tick(void)
{
    const Uint64 now = SDL_GetTicksNS();
    if (!khdays_shop_screen_shown()) {
        if (perf.since != 0) {
            unsigned jobs, alike;
            double ms, most;
            khdays_onescreen_shop_work(&jobs, &ms, &most, &alike); /* (forgotten) */
        }
        SDL_zero(perf);
        return;
    }
    if (perf.since == 0) {
        perf.since = now;
        return;
    }
    if (now - perf.since >= 5000000000u) {
        const double s = (double)(now - perf.since) / 1e9;
        unsigned jobs, alike;
        double ms, most;
        khdays_onescreen_shop_work(&jobs, &ms, &most, &alike);
        khdays_log("shop: timings over %.1f s: the game's pictures %.0f a second (its VBlanks %.0f), pictures drawn "
                   "%.0f, window %.0f; a picture %.2f ms (most %.2f), the window's drawing %.2f ms (most %.2f), "
                   "presenting %.2f ms (most %.2f); over 25 ms: %u; the DS's screens composed %u times, %.2f ms each "
                   "(most %.2f), %u pictures alike",
                   s, perf.packages / s, perf.packages ? (double)(perf.last_frame - perf.first_frame + 1u) / s : 0.0,
                   perf.presents / s, perf.redraws / s, perf.presents ? perf.present_ns / 1e6 / perf.presents : 0.0,
                   perf.present_most / 1e6, perf.redraws ? perf.drawing_ns / 1e6 / perf.redraws : 0.0,
                   perf.drawing_most / 1e6, perf.redraws ? perf.presenting_ns / 1e6 / perf.redraws : 0.0,
                   perf.presenting_most / 1e6, perf.slow, jobs, jobs ? ms / jobs : 0.0, most, alike);
        SDL_zero(perf);
        perf.since = now;
    }
}

void khdays_present_redraw_took(uint64_t drawing_ns, uint64_t presenting_ns)
{
    if (pic_pending) {
        /* a picture of the game made, drawn and presented: its time for the picture rate and the summary */
        const Uint64 busy = pic_prepare_ns + drawing_ns + presenting_ns;
        if (pace_on()) {
            khdays_pace_picture(&pace, busy, pic_budget);
        }
        sum.prepare_ns += pic_prepare_ns;
        sum.draw_ns += drawing_ns;
        sum.present_ns += presenting_ns;
        sum.most_ns = busy > sum.most_ns ? busy : sum.most_ns;
        ++sum.timed;
        pic_pending = 0;
        pic_prepare_ns = 0;
        pace_tick();
    }
    summary_tick();
    if (perf.since == 0) {
        return;
    }
    ++perf.redraws;
    perf.drawing_ns += drawing_ns;
    perf.presenting_ns += presenting_ns;
    perf.drawing_most = drawing_ns > perf.drawing_most ? drawing_ns : perf.drawing_most;
    perf.presenting_most = presenting_ns > perf.presenting_most ? presenting_ns : perf.presenting_most;
    if (drawing_ns + presenting_ns > 25000000u) {
        ++perf.slow;
    }
    perf_tick();
}

void khdays_present_shot_soon(void)
{
    if (shot_dir != NULL) {
        SDL_AddAtomicInt(&shots_asked, 1);
    }
}

void khdays_present_package(const KhdaysFramePackage *p)
{
    if (!khdays_movie_hd_scene_paused()) {
        paused_got = 0; /* the next pause takes the video's picture anew */
    }
    {
        /* the refreshes between the last package and this one that were due and not drawn (the pictures too
         * slow for 120): late, for the picture rate */
        const Uint64 at = SDL_GetTicksNS();
        if (pace_on() && between_owed > between_drawn && package_ns != 0) {
            const Uint64 refresh = VBLANK_NS / (Uint64)(between_owed + 1);
            unsigned missed = 0;
            for (int k = between_drawn + 1; k <= between_owed; ++k) {
                missed += package_ns + (Uint64)k * refresh + refresh / 2 < at;
            }
            khdays_pace_late(&pace, missed);
        }
    }
    sum.lists += p->list3d_serial != logic_serial && (p->wants & KHDAYS_WANT_3D);
    ++sum.packages;
    note_logic_frame(p);
    latest = p;
    package_ns = SDL_GetTicksNS();
    between_drawn = 0;
    if (perf.since != 0) {
        if (perf.packages++ == 0) {
            perf.first_frame = p->frame;
        }
        perf.last_frame = p->frame;
    }
    present(p, 1);
    /* the pictures owed between this package and the next, at the screen's refreshes (smooth_unblocked) */
    between_owed = khdays_present_smooth() && smooth_unblocked() > 1 ? pace_refreshes() - 1 : 0;
}

int khdays_present_smooth(void)
{
    return !pace_ds() && latest != NULL && latest_drawn_by_card && logic_count >= 2;
}

int khdays_present_settings_button(void)
{
    return latest != NULL && one_drawn && settings_button_count > 0;
}

int khdays_present_settings_button_at(float x, float y)
{
    float lx = 0.0f, ly = 0.0f, s, bx, by;
    if (!khdays_present_settings_button() || renderer == NULL || one_at_w <= 0.0f || one_at_h <= 0.0f ||
        button_picture_w <= 0.0f ||
        !SDL_RenderCoordinatesFromWindow(renderer, x, y, &lx, &ly)) {
        return 0;
    }
    /* the window's point in the one picture, then in the backdrop that covers it or fits in it
     * (gfx_render.c) */
    s = (one_at_w / button_picture_w > one_at_h / button_picture_h) != (button_fit != 0) ? one_at_w / button_picture_w
                                                                                         : one_at_h / button_picture_h;
    bx = (lx - one_at_x - (one_at_w - button_picture_w * s) * button_ax) / s;
    by = (ly - one_at_y - (one_at_h - button_picture_h * s) * button_ay) / s;
    for (int b = 0; b < settings_button_count; ++b) {
        const float *r = &settings_buttons[4 * b];
        if (bx >= r[0] && bx < r[2] && by >= r[1] && by < r[3]) {
            return 1;
        }
    }
    return 0;
}

int khdays_present_backdrop_moving(void)
{
    return latest != NULL && backdrop_moving;
}

int khdays_present_refresh_backdrop(void)
{
    /* while the game's pictures keep coming (one at each of its VBlanks: within a VBlank and a half), each
     * draws the backdrop as it is then: drawing it again between them only drew the whole picture -- its
     * 3D, its 2D -- two and three times as often (a display faster than the game's 60) */
    if (!khdays_present_backdrop_moving() || SDL_GetTicksNS() - package_ns < 25000000u) {
        return 0;
    }
    present(latest, 0);
    return 1;
}

int khdays_present_settling(void)
{
    return latest != NULL && video.one_screen && khdays_onescreen_settling(latest);
}

int khdays_present_refresh_settling(void)
{
    static uint32_t refreshed_at;
    const uint32_t now = khdays_events_vblank_count();
    if (!khdays_present_settling() || now == refreshed_at) {
        return 0; /* (once a VBlank) */
    }
    refreshed_at = now;
    present(latest, 0);
    return 1;
}

/* Without VSync at the smooth pace, when the next picture between packages is due (SDL's ns), at each
 * of the screen's refreshes a VBlank but the package's own (120 Hz: one, 240: three); 0 for none. */
static Uint64 between_due_ns(void)
{
    const int refreshes = pace_refreshes();
    if (refreshes < 2 || between_drawn + 1 >= refreshes || !khdays_present_smooth()) {
        return 0;
    }
    return package_ns + (Uint64)((double)(between_drawn + 1) * (double)KHDAYS_CYCLES_PER_FRAME / KHDAYS_CLOCK_HZ *
                                 1e9 / refreshes);
}

int khdays_present_smooth_unblocked(void)
{
    return khdays_present_smooth() && smooth_unblocked() > 0;
}

int khdays_present_between_due_ms(int most)
{
    const Uint64 due = between_due_ns(), now = SDL_GetTicksNS();
    if (due == 0) {
        return most;
    }
    if (due <= now) {
        return 0;
    }
    {
        const Uint64 ms = (due - now + 999999u) / 1000000u;
        return ms < (Uint64)most ? (int)ms : most;
    }
}

int khdays_present_refresh(void)
{
    const uint64_t now = khdays_clock_cycles();
    if (!khdays_present_smooth() || now == last_refresh) {
        return 0; /* the game's time stands still (paused): keep the same picture */
    }
    if (smooth_unblocked() > 0) {
        const Uint64 due = between_due_ns(), at = SDL_GetTicksNS();
        if (due == 0 || at < due) {
            return 0; /* the packages draw the rest */
        }
        if (pace_on() && at > due + VBLANK_NS / (Uint64)(2 * pace_refreshes())) {
            khdays_pace_late(&pace, 1); /* drawn over half a refresh after its time */
        }
        ++between_drawn;
    } else if (pace_level() < KHDAYS_PACE_SCREEN) {
        return 0; /* (the screen's lock off, 60 chosen: the packages only) */
    }
    present(latest, 0);
    return 1;
}

/* Whether the frame's 2D has tiles a mod draws instead (runtime/mods/tiles2d.h), or elements
 * finer than the DS's pixels (KES_FINE: a mod's font). */
static int has_hd_tiles(const KhdaysFramePackage *p)
{
    for (size_t i = 0; i < SDL_arraysize(p->hd2d); ++i) {
        if (p->hd2d[i] != 0u) {
            return 1;
        }
    }
    for (int s = 0; s < 2; ++s) {
        for (uint32_t i = 0; i < p->elements[s].count; ++i) {
            if (p->elements[s].records[i * KE_WORDS + KE_SLOT] & KES_FINE) {
                return 1;
            }
        }
    }
    return 0;
}
static void present_now(const KhdaysFramePackage *p, int first);

/* Draws package `p`. `first` is set the first time (so its shots and profile
 * are counted only once). Timed while the Moogle Shop shows (perf). */
static void present(const KhdaysFramePackage *p, int first)
{
    const Uint64 start = SDL_GetTicksNS();
    present_now(p, first);
    pic_prepare_ns += SDL_GetTicksNS() - start; /* (the picture's time, with its drawing: khdays_present_redraw_took) */
    pic_pending = 1;
    pic_budget = pace_budget();
    ++sum.pictures;
    sum.between += !first;
    if (perf.since != 0) {
        const Uint64 took = SDL_GetTicksNS() - start;
        ++perf.presents;
        perf.present_ns += took;
        perf.present_most = took > perf.present_most ? took : perf.present_most;
    }
    perf_tick();
}

static void present_now(const KhdaysFramePackage *p, int first)
{
    const uint32_t full = KHDAYS_WANT_3D | KHDAYS_WANT_COMPOSITION;
    int scale;
    Uint64 start;
    double alpha;
    const KhdaysG3dList *list = picture_list(p, &alpha);
    picture_alpha = alpha;
    {
        /* KHDAYS_TEST_GPU_LOST=FRAME: at that frame, pretend the card was lost, to check the port remakes its
         * renderer and carries on */
        static long lost_at = -2;
        if (lost_at == -2) {
            const char *v = SDL_getenv("KHDAYS_TEST_GPU_LOST");
            lost_at = v != NULL ? SDL_strtol(v, NULL, 10) : -1;
        }
        if (lost_at >= 0 && first && p->frame >= (uint32_t)lost_at) {
            lost_at = -1;
            SDL_SetError("KHDAYS_TEST_GPU_LOST (0x887A0006)");
            check_lost();
            return;
        }
    }
    last_refresh = khdays_clock_cycles();
    log_picture(list != NULL ? "between" : logic_cut ? "cut" : "newest", alpha);
    khdays_raster3d_use_list(list,
                             list != NULL && logic_pair >= 0 ? program_rows[logic_programs[logic_pair + 1]] : NULL);
    latest_drawn_by_card = 0;
    port2d_drawn = 0;
    if (port2d_ready && (p->wants & KHDAYS_WANT_2D)) {
        /* Engine A's 3D is drawn at N x (also at 1x: the software 3D is off
         * while the window draws it), then composed with the 2D. With
         * KHDAYS_GFX=check at 1x the software 3D is used instead, to compare
         * the 2D with the 2D engines' exactly. */
        const int n = scale_now();
        /* 8 bits per channel when a mod's HD textures are drawn (not when
         * comparing with the old way, which keeps the DS's 6) */
        khdays_raster3d_set_fine(port2d_mode == 1 && khdays_textures_replacements() > 0);
        KhdaysComposition composition;
        KhdaysOneScreenDraw one;
        int drawn, picture = 0;
#ifdef KHDAYS_MOBILE
        int hud_framed = 0;
        lower_page.on = 0; /* (set below, for a picture whose lower screen is a page shown whole: round 13) */
#endif
        SDL_zero(composition);
        SDL_zero(one);
        one_drawn = 0;
        backdrop_moving = 0;
        khdays_shop_screen_wanted(video.one_screen); /* the shop's moogle turned to its menu on one screen */
        if (video.one_screen) {
            /* One screen: first the situation and its composition. A picture of the upper or lower screen is
             * made by the one-screen pass, as wide as the 3D list; "side by side" and "stacked" show the two
             * screens as they are. */
            const int wide = (int)SDL_lroundf(p->list3d.widen * W);
#ifdef KHDAYS_MOBILE
            {
                /* filling the window, the HUD (and every piece that does not cover the picture) goes inside the
                 * visible safe area: its part of the picture is the composition's frame */
                float frame[4];
                const int made = wide > W ? wide : W;
                hud_framed = fill_hud_frame(made, frame);
                khdays_composition_set_hud_frame(made, hud_framed ? frame : NULL);
            }
#endif
#ifdef KHDAYS_MOBILE
            /* the compositions' `upright` sections (the world selector's lower screen below the picture) */
            khdays_composition_set_upright(window != NULL && khdays_mobile_portrait(window));
#endif
            khdays_onescreen_prepare(p, wide > W ? wide : W, &composition, &one);
#ifdef KHDAYS_MOBILE
            split_share = composition.screens == KHDAYS_SCREENS_UPPER ? composition.lower_below : 0.0f;
            if (split_share > 0.0f && lower_whole_wanted()) {
                /* round 13: the lower screen below the picture (round 12's world selector) is drawn at the size it
                 * is shown there too, not the 2D's capped scale enlarged */
                Split sp;
                if (split_layout(wide > W ? wide : W, split_share, &sp)) {
                    int ow = 0, oh = 0;
                    if (window != NULL && SDL_GetWindowSizeInPixels(window, &ow, &oh) && ow > 0 && oh > 0) {
                        const float s = SDL_max((float)ow / (float)columns, (float)oh / (float)sp.rows);
                        int n = (int)SDL_ceilf(sp.lower_at.w * s / (float)W - 0.01f);
                        n = n < 1 ? 1 : n > LOWER_SCALE_MOST ? LOWER_SCALE_MOST : n;
                        one.lower_shown = n;
                    }
                }
            }
            ds_movie_text = NULL;
            if (khdays_onescreen_scene() == KHDAYS_SIT_MOVIE && movies_fill_now() && !lower_view &&
                khdays_subtitles_shown() && !khdays_movie_hd_showing()) {
                const int engine = composition.screens == KHDAYS_SCREENS_LOWER ? !p->upper : p->upper;
                ds_movie_text = khdays_onescreen_movie_text(renderer, p, engine);
                if (ds_movie_text) one.movie_text_engines = 1u << engine;
            }
            note_hud_pieces(&composition, wide > W ? wide : W,
                            hud_framed && (composition.screens == KHDAYS_SCREENS_UPPER ||
                                           composition.screens == KHDAYS_SCREENS_LOWER));
            /* Round 13: a page (a tutorial's, the load menu's, a world list's) is the lower screen shown whole in
             * the picture. It is drawn by the window from that screen composed at the scale it is shown at
             * (gfx_render.h lower_shown); the pass leaves it out, so it is not read at the 2D's capped scale.
             * KHDAYS_LOWER_WHOLE=0 keeps the setting everywhere, to compare. */
            lower_page.on = 0;
            if (lower_whole_wanted() && composition.shape_count > 0 &&
                (composition.screens == KHDAYS_SCREENS_UPPER || composition.screens == KHDAYS_SCREENS_LOWER)) {
                const uint32_t *words = (const uint32_t *)(const void *)composition.shapes;
                float src[4], dst[4];
                if (khdays_onescreen_lower_page(words, composition.shape_count, src, dst)) {
                    const int lower_scale = lower_page_scale(words, composition.shape_count);
                    if (lower_scale > 0 && composition.shape_count < 97) {
                        /* the composition's shapes without the page (the only lower one) */
                        static KhdaysShape page_shapes[96];
                        int kept = 0;
                        for (int i = 0; i < composition.shape_count; ++i) {
                            if (composition.shapes[i].words[KO_FLAGS] & KOF_LOWER) {
                                continue;
                            }
                            if (kept < (int)(sizeof(page_shapes) / sizeof(page_shapes[0]))) {
                                page_shapes[kept++] = composition.shapes[i];
                            }
                        }
                        one.shapes = (const uint32_t *)(const void *)page_shapes;
                        one.shape_count = kept;
                        one.lower_shown = lower_scale;
                        lower_page.on = 1;
                        lower_page.engine = !p->upper;
                        SDL_memcpy(lower_page.src, src, sizeof(lower_page.src));
                        SDL_memcpy(lower_page.dst, dst, sizeof(lower_page.dst));
                    }
                }
            }
#endif
            one_kind = composition.screens;
            picture = one_kind == KHDAYS_SCREENS_UPPER || one_kind == KHDAYS_SCREENS_LOWER;
            backdrop_moving = picture && composition.animated;
            settings_button_count = 0;
            for (int b = 0; picture && b < composition.button_count; ++b) {
                if (SDL_strcmp(composition.buttons[b].action, "open_settings") != 0) {
                    continue;
                }
                if (settings_button_count >= settings_button_room) {
                    const int room = settings_button_room != 0 ? 2 * settings_button_room : 4;
                    float *more = (float *)SDL_realloc(settings_buttons, (size_t)room * 4 * sizeof(float));
                    if (more == NULL) {
                        break;
                    }
                    settings_buttons = more;
                    settings_button_room = room;
                }
                SDL_memcpy(&settings_buttons[4 * settings_button_count++], composition.buttons[b].rect,
                           4 * sizeof(float));
            }
            button_picture_w = (float)composition.picture_w;
            button_picture_h = (float)composition.picture_h;
            button_ax = composition.backdrop_ax;
            button_ay = composition.backdrop_ay;
            button_fit = composition.backdrop_fit;
            if (picture && one_made && !khdays_onescreen_makes_picture(p)) {
                /* this VBlank's 3D is the other screen's: keep the previous picture */
                one_drawn = 1;
                port2d_drawn = 1;
                khdays_raster3d_use_list(NULL, NULL);
                return;
            }
#ifdef KHDAYS_MOBILE
            find_embedded_lower(&composition);
#endif
        }
        /* a mod's tiles are drawn at full resolution even without 3D, or they would come out blurred */
        const int hd_tiles = has_hd_tiles(p);
        khdays_raster3d_set_one_screen(picture);
        khdays_raster3d_set_hud_shapes(picture ? composition.shapes3d : NULL, picture ? composition.shape3d_count : 0);
        /* a screen blend's frame: engine A shows a VRAM bank, drawn from its 3D at this resolution too */
        const int blend_frame = khdays_gfx_render_capture_frame(p);
        const int can_raster = raster_ready && !(port2d_mode == 2 && n == 1 && columns_now() == W) &&
                               n != refused_scale && (p->wants & KHDAYS_WANT_3D) && (p->info[0].is3d || blend_frame);
        int n2d = scale2d_now(n);
#ifdef KHDAYS_MOBILE
        if (video.one_screen && one_kind == KHDAYS_SCREENS_STACKED && khdays_mobile_portrait(window) &&
            lower_whole_wanted()) {
            int w, h;
            picture_area(&w, &h);
            const float scale = SDL_min((float)w / W, (float)h / (2 * H));
            n2d = SDL_max(n2d, SDL_min(LOWER_SCALE_MOST, (int)SDL_ceilf(scale)));
        }
#endif
        khdays_gpu_hd_next_frame(); /* (what the last picture drew may leave the card) */
        /* the 3D coarser than the 2D (an internal resolution below the window's): the HUD's polygons (the
         * command menu) drawn apart at the 2D's scale, as sharp as the rest of the HUD */
        khdays_raster3d_set_hud_apart(n2d > n);
        if (can_raster && n2d > n && !khdays_raster3d_rasterize_hud(p, n2d, video.texture_smoothing)) {
            static int told;
            if (!told) {
                told = 1;
                khdays_log("graphics: the HUD's 3D could not be drawn apart at %dx (%s): drawn with the rest", n2d,
                           SDL_GetError());
            }
            khdays_raster3d_set_hud_apart(0); /* drawn with the rest */
        }
        if (!card_logged && khdays_log_on()) {
            khdays_log("graphics: the picture goes through %s", card_line);
            card_logged = 1;
        }
        {
            static int last_apart = -1;
            const int apart = can_raster && n2d > n;
            if (apart != last_apart) {
                khdays_log("graphics: the 2D at %dx, the 3D at %dx%s", n2d, n,
                           apart ? ", the HUD's 3D apart at the 2D's" : "");
                last_apart = apart;
            }
        }
        khdays_raster3d_set_fxaa(video.antialiasing > 1);
        const int raster = can_raster && khdays_raster3d_rasterize(p, n, video.texture_smoothing);
        /* shrunk to the size the window shows it at (smooth scaling: its own pixels; sharp: the DS's
         * pixels kept square, then stretched by whole pixels) */
        khdays_gfx_render_set_shown(video.smooth_scaling ? shown_scale() : n2d > n ? (float)n2d : (float)n);
        khdays_gfx_render_set_smooth_3d(video.smooth_scaling);
        if (picture) {
            SDL_GPUTexture *c3d = NULL, *a3d = NULL;
            int raster_columns = one.columns;
            if (raster && khdays_raster3d_targets(&c3d, &a3d, &raster_columns)) {
                one.columns = raster_columns;
            }
            if (khdays_movie_hd_scene_paused()) {
                under_paused_video(&one);
            }
            /* at the DS's own size without 3D, but for a picture with a backdrop of its own (the
             * camp's Preferences page: an HD picture, no model) or a mod's tiles */
            drawn = khdays_gfx_render_draw_one(
                p, raster || one.backdrop != NULL || hd_tiles || port2d_mode != 2 ? n2d : 1, n, raster, &one);
            one_drawn = drawn;
            one_made = one_made || drawn;
            /* the room change's quad, in the list this picture was drawn from, when its 3D shows in it */
            find_wipe(raster && p->field_wipe && one_kind == KHDAYS_SCREENS_UPPER && p->upper == 0
                          ? (list != NULL ? list : &p->list3d)
                          : NULL);
            if (drawn) {
                if (wipe_next.on && !wipe.on) {
                    khdays_log("field wipe: the room change's quad found (%.0f-%.0f x %.0f-%.0f): the widescreen "
                               "beside it made black",
                               (double)wipe_next.x0, (double)wipe_next.x1, (double)wipe_next.y0, (double)wipe_next.y1);
                } else if (!wipe_next.on && wipe.on) {
                    khdays_log("field wipe: over");
                }
                wipe = wipe_next;
            }
        } else {
            drawn = khdays_gfx_render_draw(p, raster || hd_tiles || port2d_mode != 2 ? n2d : 1, n, raster);
        }
        if (drawn) {
            port2d_drawn = 1;
            port2d_upper = p->upper;
            /* (the session log's settings: a page's lower screen at the scale it is shown at, else the 2D's) */
            speed_drew(screens_shown(), n2d, one.lower_shown > n2d ? one.lower_shown : n2d, n, hd_tiles);
            latest_drawn_by_card = raster;
            khdays_raster3d_use_list(NULL, NULL);
            if (port2d_mode == 2 && !blend_frame) { /* a screen blend's frame is not the DS's picture */
                if (raster) {
                    port2d_compare_hd(p, n);
                } else {
                    port2d_compare(p);
                }
            }
            hd = NULL;
            save_shots(p, first);
            if (first && profile) {
                count_frame(p, -1.0);
            }
            return;
        }
        fprintf(stderr, "host: the port's 2D could not draw frame %u: %s\n", p->frame, SDL_GetError());
        check_lost();
        if (device_lost) {
            return;
        }
    }
    memcpy(shown, p->screens[p->upper], sizeof(p->screens[0]));
    memcpy(shown + W * H, p->screens[!p->upper], sizeof(p->screens[0]));
    if (screens != NULL) {
        SDL_UpdateTexture(screens, NULL, shown, W * 4);
    }
    hd = NULL;
    scale = scale_now();
    if (!drawing_3d() || (p->wants & full) != full || !p->info[0].is3d || scale == refused_scale) {
        khdays_raster3d_use_list(NULL, NULL);
        if (first) {
            save_shots(p, 1); /* the 1x picture: no 3D this frame, or none was asked for */
            if (profile) {
                count_frame(p, -1.0);
            }
        }
        return;
    }
    start = SDL_GetPerformanceCounter();
    khdays_raster3d_set_fine(0);
    hd = khdays_raster3d_draw(p, scale, video.texture_smoothing) ? khdays_raster3d_texture(renderer) : NULL;
    if (hd == NULL) {
        check_lost();
        if (device_lost) {
            return;
        }
    }
    khdays_raster3d_use_list(NULL, NULL);
    latest_drawn_by_card = hd != NULL;
    if (profile && first) {
        count_frame(p, (double)(SDL_GetPerformanceCounter() - start) * 1000.0 / (double)SDL_GetPerformanceFrequency());
    }
    hd_upper = p->upper == 0;
    hd_columns = (int)SDL_lroundf(p->list3d.widen * W);
    if (hd == NULL) {
        char text[480];
        SDL_snprintf(text, sizeof(text), khdays_text(TXT_SCALE_REFUSED), scale, SDL_GetError());
        if (notice != NULL) {
            notice(text);
        }
        refused_scale = scale;
    } else {
        SDL_SetTextureScaleMode(hd, video.smooth_scaling ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
    }
    if (first) {
        save_shots(p, 1);
    }
}

void khdays_present_screens(const uint32_t *upper_then_lower)
{
    memcpy(shown, upper_then_lower, sizeof(shown));
    if (screens != NULL) {
        SDL_UpdateTexture(screens, NULL, shown, W * 4);
    }
}

/* Read by the game thread (textures.c): two ints, each written in one go. */
static volatile int graphics_flags;

int khdays_host_graphics_flags(void)
{
    return graphics_flags;
}

/* Read by the game thread each VBlank (runtime/display/display.c, khdays_g3d_set_zoom): the factor the 3D's
 * projection's x and y are drawn at, in thousandths (1000 the game's own field of view, less a wider one:
 * [video] camera_zoom, a percent, inverted here). */
static volatile int camera_zoom = 1000;

float khdays_host_camera_zoom(void)
{
    const int z = camera_zoom;
    return z > 0 ? (float)z / 1000.0f : 1.0f;
}

#ifdef KHDAYS_MOBILE
static int mobile_layout;
static SDL_FRect stylus_rect, embedded_at;

static void place_embedded_lower(SDL_FRect picture, float scale)
{
    embedded_at = (SDL_FRect){picture.x + embedded_lower.x * scale, picture.y + embedded_lower.y * scale,
                              embedded_lower.w * scale, embedded_lower.h * scale};
}
static bool drawing_mobile;
/* Where the last picture drawn put the game's picture and the lower-screen view: in the logical
 * presentation as drawn, then (khdays_present_draw) in the window's pixels, for the report. */
static SDL_FRect picture_at, picture_px, view_px, stylus_px;
static const char *view_where = "none";
#endif

void khdays_present_set_video(const KhdaysVideo *v)
{
#ifdef KHDAYS_MOBILE
    KhdaysVideo mobile = *v;
    mobile_layout = khdays_ios_layout();
    mobile.one_screen = mobile_layout == 2;
    /* (the phone's own choice of the two screens' arrangement: two_screens.h draws it) */
    mobile.two_screens = mobile_layout == 1 ? KHDAYS_TWO_SIDE_BY_SIDE : KHDAYS_TWO_STACKED;
    v = &mobile;
#endif
    graphics_flags =
        (v->hd_graphics ? KHDAYS_HOST_HD_GRAPHICS : 0) | (v->dump_graphics ? KHDAYS_HOST_DUMP_GRAPHICS : 0) |
        (v->movies == KHDAYS_MOVIES_DS ? KHDAYS_HOST_MOVIES_DS : 0) |
        (v->movies == KHDAYS_MOVIES_HD ? KHDAYS_HOST_MOVIES_HD : 0) | (v->one_screen ? KHDAYS_HOST_ONE_SCREEN : 0) |
        (v->culling ? 0 : KHDAYS_HOST_NO_CULLING);
    khdays_subtitles_set(v->subtitles);
    if (v->internal_resolution != video.internal_resolution) {
        refused_scale = 0; /* try the new choice */
    }
    if (v->backend != video.backend && renderer != NULL) {
        backend_change = 1; /* the window remakes the renderer with it (khdays_present_lost) */
    }
    video = *v;
    /* [video] camera_zoom, a percent of the game's field of view (115: 15% wider): the game thread draws the
     * projection at its inverse (100000 / 115 = 870 thousandths) */
    camera_zoom = video.camera_zoom > 0 ? 100000 / video.camera_zoom : 1000;
    khdays_composition_set_hud_size(video.hud_size);
#ifdef KHDAYS_MOBILE
    /* the compositions' `phone` sections, their screens whole and their backdrops covering the picture */
    khdays_composition_set_fill(video.one_screen && !video.picture_fit, video.one_screen && movies_fill_now());
#endif
    if (screens != NULL) {
        SDL_SetTextureScaleMode(screens, video.smooth_scaling ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
    }
    layout();
}

/* Whether a present waits for a free swapchain image (VSync) or hands its picture over at once, the newest
 * shown at the next refresh in place of one not shown yet (SDL's renderer: MAILBOX where the card has it,
 * no tearing). Waiting, the window's thread -- which also takes the keyboard's and the gamepads' events --
 * sat in SDL_RenderPresent for most of a refresh at the DS's pace: a press waited 12 ms on average to reach
 * the window, and a picture a refresh more to be presented (KHDAYS_TRACE_LATENCY, a 60 Hz screen). The
 * window keeps VSync for what it draws on its own time (the smooth pace, a movie, a moving backdrop):
 * without it those would be drawn as fast as the card goes. KHDAYS_VSYNC=always keeps it on throughout. */

void khdays_present_wait_for_refresh(int wait)
{
    static int always = -1;
    if (always < 0) {
        const char *v = SDL_getenv("KHDAYS_VSYNC");
        always = v != NULL && SDL_strcmp(v, "always") == 0;
    }
    wait = wait || always;
    if (renderer != NULL && wait != vsync_now) {
        /* without VSync three frames in flight, three swapchain images (SDL makes as many, two at the least):
         * with two, where the picture goes to the screen without the compositor (a borderless window over
         * it: Windows' independent flip), each present waited for the other image to come off the screen --
         * 15 ms of each refresh on the window's thread, as with VSync (KHDAYS_TRACE_LATENCY: a press 87 ms
         * to the picture, 52 with three, as in a window). SDL builds the swapchain anew at each change. */
        if (device != NULL && !SDL_SetGPUAllowedFramesInFlight(device, wait ? 1 : 3)) {
            fprintf(stderr, "host: frames in flight: %s\n", SDL_GetError());
        }
        if (SDL_SetRenderVSync(renderer, wait ? 1 : 0)) {
            vsync_now = wait;
        }
        ++vsync_changes; /* (each a new swapchain: the summary counts them) */
    }
}

/* The logical presentation `w` x `h`, set when it changes: letterboxed (whole in the window, bars beside
 * it), or on the phone covering the window (`cover`: OVERSCAN, the overflow cut, centred). */
static int presented_cover;
#ifdef KHDAYS_MOBILE
static char fill_note[200] = "not drawn yet"; /* how the last picture covered the window, for the reports */
#endif

static void present_size_as(int w, int h, int cover)
{
    if (renderer != NULL && (w != presented_w || h != presented_h || cover != presented_cover)) {
        SDL_SetRenderLogicalPresentation(renderer, w, h,
                                         cover ? SDL_LOGICAL_PRESENTATION_OVERSCAN : SDL_LOGICAL_PRESENTATION_LETTERBOX);
        presented_w = w;
        presented_h = h;
        presented_cover = cover;
    }
#ifdef KHDAYS_MOBILE
    SDL_Rect safe;
    if (drawing_mobile && renderer && cover) {
        /* the whole window: no safe-area fit (that would bring the bars back) */
        int ow = 0, oh = 0;
        SDL_SetRenderViewport(renderer, NULL);
        SDL_SetRenderScale(renderer, 1, 1);
        picture_at = (SDL_FRect){0, 0, (float)w, (float)h};
        if (SDL_GetRenderOutputSize(renderer, &ow, &oh) && w > 0 && h > 0 && ow > 0 && oh > 0) {
            const float k = SDL_max((float)ow / (float)w, (float)oh / (float)h);
            SDL_snprintf(fill_note, sizeof(fill_note),
                         "fill: %dx%d covering the window %dx%d at %.3f, shown %.0fx%.0f, cut %.0f each side and %.0f "
                         "at the top and the bottom",
                         w, h, ow, oh, (double)k, (double)(w * k), (double)(h * k),
                         (double)SDL_max(0.0f, ((float)w * k - (float)ow) / 2), (double)SDL_max(0.0f, ((float)h * k - (float)oh) / 2));
        }
    } else if (drawing_mobile && renderer && khdays_mobile_safe(window, &safe)) {
        /* a picture that does not fill the window is centred in the safe area, both ways up (round 9: no
         * room below it upright any more; the owner asked for the game picture centred, letterboxed) */
        khdays_mobile_view_at(renderer, safe, w, h, false);
        picture_at = (SDL_FRect){0, 0, (float)w, (float)h};
        SDL_snprintf(fill_note, sizeof(fill_note), "fit: %dx%d inside the safe area", w, h);
    }
#endif
}

static void present_size(int w, int h)
{
#ifdef KHDAYS_MOBILE
    present_size_as(w, h, fill_now());
#else
    present_size_as(w, h, 0);
#endif
}

/* Black over the whole picture, `amount` of it (0 none, 1 all): a fade. */
static void darken(float amount)
{
    SDL_BlendMode mode;
    Uint8 r, g, b, a;
    if (amount <= 0.0f) {
        return;
    }
    SDL_GetRenderDrawBlendMode(renderer, &mode);
    SDL_GetRenderDrawColor(renderer, &r, &g, &b, &a);
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, (Uint8)(SDL_min(amount, 1.0f) * 255.0f + 0.5f));
    SDL_RenderFillRect(renderer, NULL);
    SDL_SetRenderDrawBlendMode(renderer, mode);
    SDL_SetRenderDrawColor(renderer, r, g, b, a);
}

#ifdef KHDAYS_MOBILE
/* Draws in the window's own pixels from here (the logical presentation set aside), and gives the largest
 * rectangle of shape `w` x `h` inside the window's visible safe area, in its middle: where what must be seen
 * whole over a covering picture goes (a movie's subtitles, its pause panel). out_of_safe_area puts the
 * presentation back. 0 (nothing changed) without a safe area. */
static int saved_w, saved_h;
static SDL_RendererLogicalPresentation saved_mode;

static int in_safe_area(float w, float h, SDL_FRect *at)
{
    SDL_Rect safe;
    int ww = 0, wh = 0, ow = 0, oh = 0;
    float k, sx, sy;
    if (renderer == NULL || w <= 0 || h <= 0 || !khdays_mobile_safe(window, &safe) || safe.w <= 0 || safe.h <= 0 ||
        !SDL_GetWindowSize(window, &ww, &wh) || ww <= 0 || wh <= 0) {
        return 0;
    }
    SDL_GetRenderLogicalPresentation(renderer, &saved_w, &saved_h, &saved_mode);
    SDL_SetRenderLogicalPresentation(renderer, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
    SDL_SetRenderViewport(renderer, NULL);
    SDL_SetRenderScale(renderer, 1, 1);
    SDL_GetRenderOutputSize(renderer, &ow, &oh);
    sx = (float)ow / (float)ww; /* the safe area is in the window's points; the output in pixels */
    sy = (float)oh / (float)wh;
    k = SDL_min((float)safe.w * sx / w, (float)safe.h * sy / h);
    at->w = w * k;
    at->h = h * k;
    at->x = (float)safe.x * sx + ((float)safe.w * sx - at->w) / 2;
    at->y = (float)safe.y * sy + ((float)safe.h * sy - at->h) / 2;
    return 1;
}

static void out_of_safe_area(void)
{
    SDL_SetRenderViewport(renderer, NULL);
    SDL_SetRenderLogicalPresentation(renderer, saved_w, saved_h, saved_mode);
}
#endif

/* An HD video in a movie's place: its newest picture due, over the whole window, letterboxed (on the phone
 * covering it); the last one stays while the game finishes its movie. */
static void draw_hd_movie(void)
{
    KhdaysHdPicture p;
    if (khdays_hd_picture_begin(&p)) {
        if (hd_movie == NULL || p.width != hd_movie_w || p.height != hd_movie_h) {
            const SDL_PropertiesID props = SDL_CreateProperties();
            if (hd_movie != NULL) {
                SDL_DestroyTexture(hd_movie);
            }
            SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, SDL_PIXELFORMAT_NV12);
            SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, SDL_TEXTUREACCESS_STREAMING);
            SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, p.width);
            SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, p.height);
            SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_COLORSPACE_NUMBER, SDL_COLORSPACE_BT709_LIMITED);
            hd_movie = SDL_CreateTextureWithProperties(renderer, props);
            SDL_DestroyProperties(props);
            hd_movie_w = p.width;
            hd_movie_h = p.height;
            if (hd_movie == NULL) {
                static int said;
                if (!said) {
                    said = 1;
                    fprintf(stderr, "host: no NV12 texture for the HD video: %s\n", SDL_GetError());
                    khdays_log("graphics: no NV12 texture for the HD video: %s", SDL_GetError());
                }
            } else {
                SDL_SetTextureScaleMode(hd_movie, SDL_SCALEMODE_LINEAR);
            }
        }
        if (hd_movie != NULL) {
            SDL_UpdateNVTexture(hd_movie, NULL, p.luma, p.pitch, p.chroma, p.pitch);
        }
        hd_movie_time = p.time;
        hd_movie_fps = p.fps;
        hd_movie_level = p.level;
        khdays_hd_picture_done();
    }
    if (hd_movie != NULL) {
#ifdef KHDAYS_MOBILE
        /* the phone: covering the whole window, its overflow cut, centred (Movies' picture: Fill), or whole in
         * the safe area (Fit); the subtitles inside the visible safe area either way (in_safe_area) */
        present_size_as(hd_movie_w, hd_movie_h, movies_fill_now());
        SDL_RenderTexture(renderer, hd_movie, NULL, NULL);
        if (khdays_subtitles_shown()) {
            SDL_FRect at;
            /* round 14: held upright, the phone's own text size for the lines the video's file has small
             * (the mission panel's, 56-64 pixels of glyph); lying or on a desktop, the file's own size */
            const float least_ink =
                window != NULL && khdays_mobile_portrait(window) && subtitle_scale_wanted() ? 60.0f : 0.0f;
            if (movies_fill_now() && in_safe_area((float)hd_movie_w, (float)hd_movie_h, &at)) {
                const SDL_Rect port = {(int)at.x, (int)at.y, (int)at.w, (int)at.h};
                SDL_SetRenderViewport(renderer, &port);
                khdays_movie_subtitles_draw(renderer, hd_movie_time, hd_movie_fps, port.w, port.h, least_ink);
                out_of_safe_area();
            } else {
                khdays_movie_subtitles_draw(renderer, hd_movie_time, hd_movie_fps, hd_movie_w, hd_movie_h, 0.0f);
            }
        }
#else
        present_size(hd_movie_w, hd_movie_h);
        SDL_RenderTexture(renderer, hd_movie, NULL, NULL);
        if (khdays_subtitles_shown()) {
            khdays_movie_subtitles_draw(renderer, hd_movie_time, hd_movie_fps, hd_movie_w, hd_movie_h, 0.0f);
        }
#endif
        darken(1.0f - hd_movie_level);
    }
}

/* The pause over a paused HD movie (runtime/movies/movie_hd.h): the video darkened as the DS darkens
 * under its pause, the panel centred over it at 4:3. */
static void draw_movie_pause(void)
{
    int selected, lit, language;
    SDL_Texture *panel;
    if (hd_movie == NULL || !khdays_movie_hd_movie_pause(&selected, &lit, &language)) {
        return;
    }
    darken(0.5f);
    panel = khdays_movie_pause_panel(renderer, language, selected, lit);
    if (panel != NULL) {
        const float h = (float)hd_movie_h, w = h * 4.0f / 3.0f;
        const SDL_FRect at = {((float)hd_movie_w - w) / 2.0f, 0.0f, w, h};
        SDL_SetTextureScaleMode(panel, video.smooth_scaling ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
#ifdef KHDAYS_MOBILE
        {
            /* over a covering video the panel is whole inside the visible safe area, not cut with the video */
            SDL_FRect safe_at;
            if (presented_cover && in_safe_area(w, h, &safe_at)) {
                static SDL_Rect said;
                const SDL_Rect now = {(int)safe_at.x, (int)safe_at.y, (int)safe_at.w, (int)safe_at.h};
                SDL_RenderTexture(renderer, panel, NULL, &safe_at);
                out_of_safe_area();
                if (!SDL_RectsEqual(&now, &said)) {
                    said = now;
                    fprintf(stderr, "movies: the pause panel at %d,%d %dx%d (window pixels), whole in the safe area over the "
                                    "covering video\n", now.x, now.y, now.w, now.h);
                }
                return;
            }
        }
#endif
        SDL_RenderTexture(renderer, panel, NULL, &at);
    }
}

int khdays_present_one_picture(void)
{
    return one_drawn && (one_kind == KHDAYS_SCREENS_UPPER || one_kind == KHDAYS_SCREENS_LOWER);
}

/* The scale mode for texture `t` shown as `w` x `h` DS pixels: nearest when it already has the
 * window's pixels for them (shrunk to the size shown, gfx_render.c) -- drawn one to one, a filter
 * would only blur it -- linear when it has FEWER than them (the phone's 2D budget, round 10: a 5x
 * composition shown at the window's 9x or 13x; nearest would draw each of its texels as an uneven
 * block, and the 3D inside it -- 4x -- worse), else the setting's. */
static SDL_ScaleMode mode_for(SDL_Texture *t, float w, float h)
{
    float tw = 0.0f, th = 0.0f;
    const float s = shown_scale();
    if (SDL_GetTextureSize(t, &tw, &th)) {
        if (SDL_fabsf(tw - w * s) <= 1.0f && SDL_fabsf(th - h * s) <= 1.0f) {
            return SDL_SCALEMODE_NEAREST;
        }
        if (tw < w * s - 1.0f || th < h * s - 1.0f) {
            return SDL_SCALEMODE_LINEAR;
        }
    }
    return video.smooth_scaling ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST;
}

/* How the last picture was drawn, for the picture report (window.c): which of draw_screens' ways, with
 * the sizes it used. */
static char draw_note[400];
static const char *draw_way = "nothing yet";

const char *khdays_present_note(void)
{
    float sx = 0.0f, sy = 0.0f;
    SDL_Rect view = {0, 0, 0, 0};
    int ow = 0, oh = 0;
    if (renderer == NULL) {
        return "no renderer";
    }
    SDL_GetRenderScale(renderer, &sx, &sy);
    SDL_GetRenderViewport(renderer, &view);
    SDL_GetCurrentRenderOutputSize(renderer, &ow, &oh);
    SDL_snprintf(draw_note, sizeof(draw_note),
                 "drawn as %s; %d columns, internal scale %d, logical %dx%d in output %dx%d, viewport %d,%d %dx%d, "
                 "scale %.3f, 2D %s, 2D scale %d, one-screen setting %d, lower view %s, game level %.2f"
#ifdef KHDAYS_MOBILE
                 ", layout %d, stylus %.0f,%.0f %.0fx%.0f, %s"
#endif
                 ,
                 draw_way, columns, scale_now(), presented_w, presented_h, ow, oh, view.x, view.y, view.w, view.h,
                 (double)sx, port2d_drawn ? "the port's" : port2d_ready ? "not drawn yet" : "off",
                 device != NULL ? khdays_present_scale() : 1, video.one_screen,
                 !lower_view ? "off" : lower_view_shown ? "shown" : "on (this picture has the lower screen already)",
                 (double)khdays_movie_hd_game_level()
#ifdef KHDAYS_MOBILE
                     ,
                 mobile_layout, (double)stylus_rect.x, (double)stylus_rect.y, (double)stylus_rect.w,
                 (double)stylus_rect.h, khdays_mobile_view_note()
#endif
    );
    return draw_note;
}

#ifdef KHDAYS_MOBILE
/* FILL (fill_now): the picture `pic` (its rectangle `from`, `made` DS columns wide) over the whole window.
 * `composed`: it is the one-screen picture, whose composition may hold the lower-screen view; else the
 * upper screen of a scene that shows both (a composition's "side by side" or "stacked": the boot logos and
 * the title without a mod's HD pictures, the camp's menu, the shop, a mission's results, the credits, the
 * field with the 3D on both screens and the view on) -- single screen there too, the lower screen whole
 * with the lower-screen view. `lower` / `lower_from`: the lower screen (the view); `is_lower`: the picture
 * is the lower screen itself (a list's).
 *
 * Both orientations (round 9): the presentation is the picture, `columns` wide (as the window's width
 * takes at 192 rows) and covering the window, centred; the lower-screen view, when asked for, over it.
 * The one exception: upright, a scene that shows the two DS screens raw (a game menu: the camp's, the
 * shop's, a mission's results -- `composed` 0) cannot cover a portrait window without cutting its left
 * and right content (the camp menu's list starts at the DS screen's left edge, the pause's item), so it
 * is fitted by width, whole and centred ("as large as fits", the owner, 2026-11-23), its bars black;
 * the field's own one-screen picture still covers and crops per the Picture setting. */
static void draw_fill(SDL_Texture *pic, const SDL_FRect *from, int made, int composed, SDL_Texture *lower,
                      SDL_FRect lower_from, int is_lower)
{
    int rows;
    const SDL_FRect at = fill_at(made, &rows);
    const float k = made > 0 && made < columns ? (float)columns / (float)made : 1.0f;
    const int fit_screen = !composed && khdays_mobile_portrait(window);
    SDL_FRect view, vis;
    present_size_as(columns, rows, !fit_screen);
    picture_at = at;
    if (is_lower) {
        stylus_rect = (SDL_FRect){at.x + ((float)made - (float)W) / 2 * k, at.y, (float)W * k, (float)H * k};
    }
    if (composed) {
        place_embedded_lower(at, k);
        float r[4];
        lower_view_shown = one_kind == KHDAYS_SCREENS_UPPER && khdays_composition_lower_view_rect(r);
        if (lower_view_shown) {
            lower_view_at = (SDL_FRect){at.x + r[0] * k, at.y + r[1] * k, r[2] * k, r[3] * k};
            stylus_rect = lower_view_at;
            view_where = "over the picture";
        }
    }
    one_at_x = at.x;
    one_at_w = at.w;
    one_at_y = at.y;
    one_at_h = at.h;
    SDL_SetTextureScaleMode(pic, from == NULL ? mode_for(pic, at.w, at.h)
                                              : video.smooth_scaling ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
    SDL_RenderTexture(renderer, pic, from, &at);
    if (wipe.on && composed) {
        draw_wipe(&at, k);
    }
    if (!lower_view || lower == NULL || is_lower || (composed && one_kind != KHDAYS_SCREENS_UPPER) ||
        (composed && lower_view_shown)) {
        return;
    }
    if (view_below(columns, &view)) {
        view_where = "below the picture";
    } else if (!composed) {
        /* over the picture, as the composition places it: whole at the full height in the middle, or the
         * inset (0.62 of that) at the right */
        float kv = video.lower_view == KHDAYS_LOWER_VIEW_INSET ? 0.62f : 1.0f;
        float x0 = 0.0f, y0 = 0.0f, across = (float)columns, high = (float)H;
        if (fit_screen) {
            /* upright, on the picture's own place (the same whole screen, there): the picture is fitted
             * inside the safe area and this is its box in the presentation's units */
            x0 = at.x;
            y0 = at.y;
            across = at.w;
            high = at.h;
        } else if (visible_presented(columns, &vis)) {
            /* inside the visible safe area (as the composition's view: ui/composition.c add_lower_view) */
            x0 = SDL_max(0.0f, vis.x);
            y0 = SDL_max(0.0f, vis.y);
            across = SDL_min((float)columns, vis.x + vis.w) - x0;
            high = SDL_min((float)rows, vis.y + vis.h) - y0;
            kv = SDL_min(kv, SDL_min(across / (float)W, high / (float)H));
        }
        view.w = (float)W * kv;
        view.h = (float)H * kv;
        view.x = video.lower_view == KHDAYS_LOWER_VIEW_INSET ? x0 + across - view.w - 4.0f : x0 + (across - view.w) / 2;
        view.y = y0 + (SDL_min(high, (float)H) - view.h) / 2;
        view_where = "over the picture";
    } else {
        return;
    }
    SDL_SetTextureScaleMode(lower, mode_for(lower, (float)W, (float)H));
    SDL_RenderTexture(renderer, lower, &lower_from, &view);
    lower_view_shown = 1;
    lower_view_at = view;
    stylus_rect = view;
}

/* Upright, a composition with `lower-below` (round 12: the world selector): the one-screen picture `pic` (`made`
 * DS columns wide) covering the room at the top, the lower screen whole below it (split_layout), on black. */
static void draw_split(SDL_Texture *pic, int made, const Split *sp, SDL_Texture *lower, SDL_FRect lower_from)
{
    float tw = 0.0f, th = 0.0f;
    SDL_FRect from;
    present_size_as(columns, sp->rows, fill_now());
    SDL_GetTextureSize(pic, &tw, &th);
    from = (SDL_FRect){sp->pic_from.x * tw / (float)made, sp->pic_from.y * th / (float)H,
                       sp->pic_from.w * tw / (float)made, sp->pic_from.h * th / (float)H};
    picture_at = sp->pic_at;
    one_at_x = sp->pic_at.x;
    one_at_w = sp->pic_at.w;
    one_at_y = sp->pic_at.y;
    one_at_h = sp->pic_at.h;
    SDL_SetTextureScaleMode(pic, mode_for(pic, sp->pic_at.w, sp->pic_at.h));
    SDL_RenderTexture(renderer, pic, &from, &sp->pic_at);
    if (wipe.on) {
        draw_wipe(&sp->pic_at, sp->pic_at.w / sp->pic_from.w);
    }
    if (lower != NULL) {
        SDL_SetTextureScaleMode(lower, mode_for(lower, sp->lower_at.w, sp->lower_at.h));
        SDL_RenderTexture(renderer, lower, &lower_from, &sp->lower_at);
        lower_view_shown = 1; /* (the lower screen is in the picture, whole: the view's button has nothing to add) */
        lower_view_at = sp->lower_at;
        stylus_rect = sp->lower_at;
        view_where = "below the picture (the composition's lower-below)";
    }
    SDL_snprintf(fill_note, sizeof(fill_note),
                 "split: %dx%d %s, the picture's %.1f,%.1f %.1fx%.1f at %.1f,%.1f %.1fx%.1f, the lower screen at "
                 "%.1f,%.1f %.1fx%.1f",
                 columns, sp->rows, fill_now() ? "covering the window" : "inside the safe area",
                 (double)sp->pic_from.x, (double)sp->pic_from.y, (double)sp->pic_from.w, (double)sp->pic_from.h,
                 (double)sp->pic_at.x, (double)sp->pic_at.y, (double)sp->pic_at.w, (double)sp->pic_at.h,
                 (double)sp->lower_at.x, (double)sp->lower_at.y, (double)sp->lower_at.w, (double)sp->lower_at.h);
}
#endif

#ifdef KHDAYS_MOBILE
/* Round 13: the page (the lower screen shown whole) drawn by the window at the size it is shown -- a tutorial's
 * page, the load menu -- from that screen composed at the window's scale (gfx_render.h lower_shown), into its
 * place in the picture, `pic_at` (the picture's own place in the presentation, `made` DS columns wide). */
static void draw_lower_page(const SDL_FRect *pic_at, int made)
{
    SDL_Texture *lower;
    float tw = 0.0f, th = 0.0f, x0, y0, x1, y1, sw, sh, wsrc, hsrc;
    SDL_FRect from, dst;
    if (!lower_page.on || pic_at == NULL || made <= 0 || pic_at->w <= 0.0f || pic_at->h <= 0.0f) {
        return;
    }
    lower = khdays_gfx_render_texture(renderer, lower_page.engine);
    if (lower == NULL || !SDL_GetTextureSize(lower, &tw, &th) || tw <= 0.0f || th <= 0.0f) {
        return;
    }
    /* the page's place, cut to the picture */
    x0 = SDL_max(0.0f, lower_page.dst[0]);
    y0 = SDL_max(0.0f, lower_page.dst[1]);
    x1 = SDL_min((float)made, lower_page.dst[2]);
    y1 = SDL_min((float)H, lower_page.dst[3]);
    if (x1 <= x0 || y1 <= y0) {
        return;
    }
    sw = lower_page.dst[2] - lower_page.dst[0];
    sh = lower_page.dst[3] - lower_page.dst[1];
    wsrc = lower_page.src[2];
    hsrc = lower_page.src[3];
    if (sw <= 0.0f || sh <= 0.0f || wsrc <= 0.0f || hsrc <= 0.0f) {
        return;
    }
    /* its source, cut as its place was: the screen's texels are its scale's a DS dot */
    from = (SDL_FRect){(lower_page.src[0] + (x0 - lower_page.dst[0]) * (wsrc / sw)) * tw / (float)W,
                       (lower_page.src[1] + (y0 - lower_page.dst[1]) * (hsrc / sh)) * th / (float)H,
                       (x1 - x0) * (wsrc / sw) * tw / (float)W, (y1 - y0) * (hsrc / sh) * th / (float)H};
    dst = (SDL_FRect){pic_at->x + x0 * pic_at->w / (float)made, pic_at->y + y0 * pic_at->h / (float)H,
                      (x1 - x0) * pic_at->w / (float)made, (y1 - y0) * pic_at->h / (float)H};
    SDL_SetTextureScaleMode(lower, mode_for(lower, x1 - x0, y1 - y0));
    SDL_RenderTexture(renderer, lower, &from, &dst);
    draw_way = "the one-screen picture, the page from the lower screen at the size it is shown";
}
#endif

/* A screen's place as an SDL rectangle. */
static SDL_FRect at_place(KhdaysScreenPlace p)
{
    const SDL_FRect r = {p.x, p.y, p.w, p.h};
    return r;
}

static void draw_screens(void)
{
    const int beside = side_by_side();
    KhdaysScreenPlace lower_place = {0.0f, 0.0f, 0.0f, 0.0f}; /* the two screens' lower one, where drawn */
#ifdef KHDAYS_MOBILE
    SDL_zero(stylus_rect);
    SDL_zero(embedded_at);
    SDL_zero(picture_at);
    view_where = "none";
#endif
    if (device_lost) {
        draw_way = "nothing (the graphics device is lost)";
        return;
    }
    draw_way = "nothing (no screens to draw)";
    lower_view_shown = 0;
    fps_count();
    speed_count(); /* (round 13: the session log's line every 20 s of play) */
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    /* the game's pause over a scene's paused video: on one screen its panel over the video's picture
     * (under_paused_video), on two the game's screens as they are (the panel is engine A's 2D, over the
     * scene's 3D: no picture of it apart) */
    const int paused = khdays_movie_hd_scene_paused();
    if (khdays_movie_hd_showing() && !paused) {
        draw_way = "an HD movie";
        draw_hd_movie();
        draw_movie_pause();
        return;
    }
    if (hd_movie != NULL && !paused) {
        SDL_DestroyTexture(hd_movie); /* the video is over */
        hd_movie = NULL;
        khdays_movie_subtitles_release();
    }
#ifdef KHDAYS_MOBILE
    /* Menu pages use both finished DS textures so the upper model and its 2D share their native priority. */
    if (port2d_drawn && video.one_screen && one_kind == KHDAYS_SCREENS_STACKED && khdays_mobile_portrait(window)) {
        present_size_as(W, 2 * H, 0);
        for (int i = 0; i < 2; ++i) {
            int width;
            SDL_Texture *texture = screen_texture(i ? !port2d_upper : port2d_upper, &width);
            if (texture != NULL) {
                const SDL_FRect from = ds_columns(texture, width), at = {0, i * H, W, H};
                SDL_SetTextureScaleMode(texture, mode_for(texture, W, H));
                SDL_RenderTexture(renderer, texture, &from, &at);
                if (i) {
                    stylus_rect = lower_view_at = at;
                    lower_view_shown = 1;
                    view_where = "below the upper screen";
                } else {
                    picture_at = at;
                }
            }
        }
        draw_way = "the two menu screens stacked";
        darken(1.0f - khdays_movie_hd_game_level());
        return;
    }
    if (fill_now() && one_drawn) {
        int made = 0, wl = 0;
        SDL_Texture *picture = khdays_gfx_render_picture(renderer, &made);
        /* the other screen, for the lower-screen view */
        SDL_Texture *other = screen_texture(one_kind == KHDAYS_SCREENS_LOWER ? port2d_upper : !port2d_upper, &wl);
        Split split;
        draw_way = picture != NULL ? "the one-screen picture" : "nothing (no one-screen picture)";
        if (picture != NULL && one_kind == KHDAYS_SCREENS_UPPER && split_now(made, &split)) {
            draw_way = "the one-screen picture, the lower screen below it";
            draw_split(picture, made, &split, other, other != NULL ? ds_columns(other, wl) : (SDL_FRect){0, 0, 0, 0});
        } else if (picture != NULL) {
            draw_fill(picture, NULL, made, 1, other, other != NULL ? ds_columns(other, wl) : (SDL_FRect){0, 0, 0, 0},
                      one_kind == KHDAYS_SCREENS_LOWER);
            draw_lower_page(&picture_at, made); /* (round 13: the page, at the size it is shown) */
            SDL_FRect text_at;
            if (ds_movie_text && khdays_onescreen_scene() == KHDAYS_SIT_MOVIE && !lower_view &&
                in_safe_area(256, 192, &text_at)) {
                SDL_RenderTexture(renderer, ds_movie_text, NULL, &text_at);
                out_of_safe_area();
            }
        }
        darken(1.0f - khdays_movie_hd_game_level());
        return;
    }
    if (fill_now() && (port2d_drawn || screens != NULL)) {
        /* a scene that shows both screens: on the phone's single screen the upper one covers the window and
         * the lower one shows whole with the lower-screen view, over it (the 1x screens alike, before the
         * port's 2D draws) */
        int wu = W, wl = W;
        SDL_Texture *upper = port2d_drawn ? screen_texture(port2d_upper, &wu) : screens;
        SDL_Texture *lower = port2d_drawn ? screen_texture(!port2d_upper, &wl) : screens;
        const SDL_FRect upper_whole = {0, 0, W, H}, lower_whole = {0, H, W, H};
        draw_way = upper == NULL || lower == NULL ? "nothing (a screen's texture is missing)"
                   : port2d_drawn                 ? "the upper screen filling the window, both screens' scene"
                                                  : "the 1x upper screen filling the window";
        if (upper != NULL && lower != NULL) {
            /* the DS's own 256 columns of it, covering (engine A drawn wider has the 3D's clear colour beside
             * the 2D there: seen as blue bands at the camp menu's sides) */
            const SDL_FRect upper_from = port2d_drawn ? ds_columns(upper, wu) : upper_whole;
            draw_fill(upper, &upper_from, W, 0, lower, port2d_drawn ? ds_columns(lower, wl) : lower_whole, 0);
        }
        darken(1.0f - khdays_movie_hd_game_level());
        return;
    }
#endif
    if (one_drawn) {
        /* the one picture, as wide as it was made, in the middle; nothing touched */
        int made = 0;
        SDL_Texture *picture = khdays_gfx_render_picture(renderer, &made);
#ifdef KHDAYS_MOBILE
        Split split;
        if (picture != NULL && one_kind == KHDAYS_SCREENS_UPPER && split_now(made, &split)) {
            /* (Fit, upright: the world selector's lower screen below the picture, in the safe area) */
            int wl = 0;
            SDL_Texture *lower = screen_texture(!port2d_upper, &wl);
            draw_way = "the one-screen picture, the lower screen below it";
            draw_split(picture, made, &split, lower, lower != NULL ? ds_columns(lower, wl) : (SDL_FRect){0, 0, 0, 0});
            darken(1.0f - khdays_movie_hd_game_level());
            return;
        }
        /* (round 9: no room below the picture upright either: the picture's 192 rows, centred) */
        present_size(columns, H);
#else
        present_size(columns, H);
#endif
        draw_way = picture != NULL ? "the one-screen picture" : "nothing (no one-screen picture)";
        if (picture != NULL) {
#ifdef KHDAYS_MOBILE
            /* A picture made wider than the presentation is now (the phone turned upright, or unfolded,
             * while the game stands still -- the settings menu, the wait for a gamepad -- and sends no
             * frame of the new width): shown whole at the size that fits, not with its sides (the HUD's)
             * cut off, in the middle both ways up. The game's next frame has the new width. */
            const float k = made > columns ? (float)columns / (float)made : 1.0f;
            const SDL_FRect at = {((float)columns - (float)made * k) / 2, ((float)H - (float)H * k) / 2,
                                  (float)made * k, (float)H * k};
            picture_at = at;
            place_embedded_lower(at, k);
            if (one_kind == KHDAYS_SCREENS_LOWER) {
                stylus_rect = (SDL_FRect){at.x + ((float)made - (float)W) / 2 * k, at.y, (float)W * k, (float)H * k};
            }
#else
            const float k = 1.0f;
            const SDL_FRect at = {((float)columns - (float)made) / 2, 0, (float)made, H};
#endif
            {
                /* the lower-screen view in this picture (ui/composition.h): where a finger is the stylus */
                float r[4];
                lower_view_shown = one_kind == KHDAYS_SCREENS_UPPER && khdays_composition_lower_view_rect(r);
                if (lower_view_shown) {
                    lower_view_at = (SDL_FRect){at.x + r[0] * k, at.y + r[1] * k, r[2] * k, r[3] * k};
#ifdef KHDAYS_MOBILE
                    stylus_rect = lower_view_at;
#endif
                }
            }
            one_at_x = at.x;
            one_at_w = at.w;
            one_at_y = at.y;
            one_at_h = at.h;
            SDL_SetTextureScaleMode(picture, mode_for(picture, at.w, at.h));
            SDL_RenderTexture(renderer, picture, NULL, &at);
#ifdef KHDAYS_MOBILE
            draw_lower_page(&at, made); /* (round 13: the page, at the size it is shown) */
#endif
            if (wipe.on) {
                draw_wipe(&at, k);
            }
#ifdef KHDAYS_MOBILE
            {
                /* (round 9: nothing goes below the picture; the composition holds the view over it) */
                SDL_FRect below;
                int wl = 0;
                SDL_Texture *lower = lower_view && one_kind == KHDAYS_SCREENS_UPPER && view_below(columns, &below)
                                         ? screen_texture(!port2d_upper, &wl)
                                         : NULL;
                if (lower != NULL) {
                    const SDL_FRect from = ds_columns(lower, wl);
                    SDL_SetTextureScaleMode(lower, video.smooth_scaling ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
                    SDL_RenderTexture(renderer, lower, &from, &below);
                    lower_view_shown = 1;
                    lower_view_at = below;
                    stylus_rect = below;
                    view_where = "below the picture";
                } else if (lower_view_shown) {
                    view_where = "over the picture";
                }
            }
#endif
        }
#ifdef KHDAYS_MOBILE
    } else if (port2d_drawn && video.one_screen && one_kind == KHDAYS_SCREENS_SIDE_BY_SIDE &&
               khdays_mobile_portrait(window)) {
        /* Fit mode, upright: still one screen (round 9) -- the upper whole, centred, the lower over it on
         * demand (no two-screen picture in single-screen play) */
        int wu = 0, wl = 0;
        SDL_Texture *upper = screen_texture(port2d_upper, &wu);
        SDL_Texture *lower = screen_texture(!port2d_upper, &wl);
        present_size(W, H);
        draw_way = upper != NULL ? "the upper screen alone, both screens' scene" : "nothing (a screen's texture is missing)";
        if (upper != NULL) {
            const SDL_FRect screen_from = ds_columns(upper, wu), screen_at = {0, 0, W, H};
            SDL_SetTextureScaleMode(upper, video.smooth_scaling ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
            SDL_RenderTexture(renderer, upper, &screen_from, &screen_at);
            /* (the lower screen is not in reach without the view; the menu itself is played by the pad) */
            if (lower_view && lower != NULL) {
                const SDL_FRect lower_from = ds_columns(lower, wl);
                SDL_SetTextureScaleMode(lower, video.smooth_scaling ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
                SDL_RenderTexture(renderer, lower, &lower_from, &screen_at);
                lower_view_shown = 1;
                lower_view_at = screen_at;
                stylus_rect = screen_at;
                view_where = "over the picture";
            }
        }
#endif
    } else if (port2d_drawn && video.one_screen && one_kind == KHDAYS_SCREENS_SIDE_BY_SIDE) {
        /* Both screens whole, side by side, each as the DS's 256 columns, touching: the upper on the left,
         * the lower at its right. Engine A drawn wider keeps only its middle 256 (its extra columns showed
         * as a band between the two). */
        int wu = 0, wl = 0;
        SDL_Texture *upper = screen_texture(port2d_upper, &wu);
        SDL_Texture *lower = screen_texture(!port2d_upper, &wl);
        present_size(2 * W, H);
        draw_way = upper != NULL && lower != NULL ? "two screens side by side" : "nothing (a screen's texture is missing)";
        if (upper != NULL && lower != NULL) {
            const SDL_ScaleMode mode = video.smooth_scaling ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST;
            const SDL_FRect upper_from = ds_columns(upper, wu), lower_from = ds_columns(lower, wl);
            const SDL_FRect upper_at = {0, 0, W, H}, lower_at = {W, 0, W, H};
#ifdef KHDAYS_MOBILE
            stylus_rect = lower_at;
#endif
            SDL_SetTextureScaleMode(upper, mode);
            SDL_SetTextureScaleMode(lower, mode);
            SDL_RenderTexture(renderer, upper, &upper_from, &upper_at);
            SDL_RenderTexture(renderer, lower, &lower_from, &lower_at);
        }
    } else if (port2d_drawn) {
        /* the two-screen picture, stacked or side by side (two_screens.h). Set each frame, as every picture
         * sets its own: an HD video left its size behind (seen: after hd818's 1280 x 720, the two screens
         * letterboxed into it at 0.4 of their size) */
        int cu = 0, cl = 0;
        SDL_Texture *upper = screen_texture(port2d_upper, &cu);
        SDL_Texture *lower = screen_texture(!port2d_upper, &cl);
        const KhdaysTwoScreensLayout two = khdays_two_screens_layout(beside, columns, (float)cu, (float)cl);
        const SDL_FRect upper_at = at_place(two.upper), lower_at = at_place(two.lower);
        present_size(two.width, two.height);
        lower_place = two.lower;
        draw_way = upper == NULL || lower == NULL ? "nothing (a screen's texture is missing)"
                   : beside                       ? "two screens side by side"
                                                  : "two screens stacked";
        if (upper != NULL && lower != NULL) {
            /* stacked: each as wide as it was drawn; side by side: its DS's 256 columns */
            const SDL_FRect upper_from = ds_columns(upper, beside ? cu : W),
                            lower_from = ds_columns(lower, beside ? cl : W);
#ifdef KHDAYS_MOBILE
            /* (the lower screen's DS columns: a finger there is the stylus) */
            stylus_rect = (SDL_FRect){lower_at.x + (lower_at.w - (float)W) / 2, lower_at.y, W, H};
#endif
            SDL_SetTextureScaleMode(upper, mode_for(upper, upper_at.w, H));
            SDL_SetTextureScaleMode(lower, mode_for(lower, lower_at.w, H));
            SDL_RenderTexture(renderer, upper, &upper_from, &upper_at);
            SDL_RenderTexture(renderer, lower, &lower_from, &lower_at);
        }
    } else if (screens != NULL) {
        /* the 1x screens, the DS's 256 columns of each */
        const KhdaysTwoScreensLayout two = khdays_two_screens_layout(beside, columns, W, W);
        const SDL_FRect upper = {0, 0, W, H}, lower = {0, H, W, H};
        const SDL_FRect upper_at = at_place(two.upper), lower_at = at_place(two.lower);
        present_size(two.width, two.height);
        lower_place = two.lower;
#ifdef KHDAYS_MOBILE
        stylus_rect = lower_at;
#endif
        draw_way = "the 1x screens";
        SDL_RenderTexture(renderer, screens, &upper, &upper_at);
        SDL_RenderTexture(renderer, screens, &lower, &lower_at);
    }
    if (hd != NULL) {
        /* engine A drawn again, as wide as its list was made, on its screen's place (side by side its DS's
         * 256 columns) */
        const KhdaysTwoScreensLayout two =
            khdays_two_screens_layout(beside, columns, (float)hd_columns, (float)hd_columns);
        const SDL_FRect place = at_place(hd_upper ? two.upper : two.lower);
        const SDL_FRect from = ds_columns(hd, beside ? hd_columns : W);
        SDL_RenderTexture(renderer, hd, &from, &place);
    }
    if (lower_place.w > 0.0f) {
        /* the game's own character select on the mods' characters' pages, over its lower screen's DS columns */
        khdays_ds_select_pages_draw(renderer, lower_place.x + (lower_place.w - (float)W) / 2.0f, lower_place.y, 1.0f,
                                    1.0f);
    }
    /* around a scene's videos the game goes down to black and comes up from it */
    darken(1.0f - khdays_movie_hd_game_level());
}

#ifdef KHDAYS_MOBILE
/* A rectangle of the picture being drawn (the logical presentation, with the safe-area fit), in the
 * window's pixels. */
static SDL_FRect to_pixels(SDL_FRect r)
{
    const float density = SDL_GetWindowPixelDensity(window);
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    if (r.w <= 0 || r.h <= 0 || !SDL_RenderCoordinatesToWindow(renderer, r.x, r.y, &x0, &y0) ||
        !SDL_RenderCoordinatesToWindow(renderer, r.x + r.w, r.y + r.h, &x1, &y1)) {
        return (SDL_FRect){0, 0, 0, 0};
    }
    return (SDL_FRect){x0 * density, y0 * density, (x1 - x0) * density, (y1 - y0) * density};
}

const char *khdays_present_layout_note(void)
{
    static char note[600];
    int pw = 0, ph = 0;
    SDL_Rect safe = {0, 0, 0, 0};
    if (window == NULL || renderer == NULL) {
        return "no window";
    }
    {
        /* the visible safe area in the window's pixels (the picture's own area is the whole window when it fills) */
        int ww = 0, wh = 0;
        SDL_GetWindowSizeInPixels(window, &pw, &ph);
        if (khdays_mobile_safe(window, &safe) && SDL_GetWindowSize(window, &ww, &wh) && ww > 0 && wh > 0) {
            pw = (int)((double)safe.w * pw / ww);
            ph = (int)((double)safe.h * ph / wh);
        }
    }
    SDL_snprintf(note, sizeof(note),
                 "%s (safe area %dx%d pixels), game picture %.0f,%.0f %.0fx%.0f, lower view %s %.0f,%.0f %.0fx%.0f, "
                 "stylus %.0f,%.0f %.0fx%.0f (window pixels); %s",
                 khdays_mobile_portrait(window) ? "portrait" : "landscape", pw, ph, (double)picture_px.x,
                 (double)picture_px.y, (double)picture_px.w, (double)picture_px.h, view_where, (double)view_px.x,
                 (double)view_px.y, (double)view_px.w, (double)view_px.h, (double)stylus_px.x, (double)stylus_px.y,
                 (double)stylus_px.w, (double)stylus_px.h, fill_note);
    return note;
}
#endif

void khdays_present_draw(void)
{
#ifdef KHDAYS_MOBILE
    drawing_mobile = true;
#endif
    draw_screens();
#ifdef KHDAYS_MOBILE
    drawing_mobile = false;
    khdays_mobile_stylus_rect(renderer, stylus_rect);
    khdays_mobile_stylus_page(renderer, embedded_at, embedded_round);
    picture_px = to_pixels(picture_at);
    view_px = lower_view_shown ? to_pixels(lower_view_at) : (SDL_FRect){0, 0, 0, 0};
    stylus_px = to_pixels(stylus_rect);
    SDL_SetRenderViewport(renderer, NULL);
    SDL_SetRenderScale(renderer, 1, 1);
#endif
}

SDL_Renderer *khdays_present_event(const SDL_Event *event, int *renewed)
{
    *renewed = 0;
    if (event->type == SDL_EVENT_RENDER_DEVICE_RESET) {
        /* the textures are gone: the picture is uploaded again (an HD video's
         * with its next picture) */
        if (screens != NULL) {
            SDL_DestroyTexture(screens);
        }
        if (hd_movie != NULL) {
            SDL_DestroyTexture(hd_movie);
            hd_movie = NULL;
        }
        make_texture();
        *renewed = 1;
    } else if (event->type == SDL_EVENT_RENDER_DEVICE_LOST) {
        /* a driver reset, or a laptop switching graphics cards: a new device (or SDL's own renderer), the
         * game carrying on. Lost twice at the same internal resolution above 1, that resolution is refused
         * for the session (said on the settings menu). */
        const int at = scale_now();
        const int lost = device_lost || !backend_change; /* SDL's event, or the port noticed it */
        fprintf(stderr, lost ? "host: the graphics device was lost; making the renderer again\n"
                             : "host: another graphics API chosen; making the renderer again\n");
        if (lost) {
            lost_times = at == lost_scale ? lost_times + 1 : 1;
            lost_scale = at;
        }
        backend_change = 0;
        if (lost && lost_times >= 2 && at > 1) {
            char text[480];
            SDL_snprintf(text, sizeof(text), khdays_text(TXT_SCALE_REFUSED), at,
                         "the graphics card stopped answering twice");
            if (notice != NULL) {
                notice(text);
            }
            khdays_log("graphics: internal resolution %d refused for the session (the card stopped answering twice)",
                       at);
            refused_scale = at;
        }
        device_lost = 0;
        destroy();
        if (!make_renderer()) {
            fprintf(stderr, "host: no renderer after the device was lost: %s\n", SDL_GetError());
        }
        *renewed = 1;
    }
    return renderer;
}
