/* The one-screen picture's compositions: for each situation, which screens it shows, whose
 * brightness it takes, and the shapes that place pieces of the screens in it; read from a mod's
 * layouts/compositions.txt, else the port's own (compositions/port_days.txt). The file's format
 * and the animated pictures': docs/COMPOSITIONS.md. */
#ifndef KHDAYS_UI_COMPOSITION_H
#define KHDAYS_UI_COMPOSITION_H

#include "situation.h"
#include "../gfx/onescreen.h"

#include <stdint.h>

enum {
    KHDAYS_SCREENS_UPPER,       /* C x 192: the 3D and the shapes */
    KHDAYS_SCREENS_LOWER,       /* C x 192: the lower screen's backdrop and the shapes */
    KHDAYS_SCREENS_STACKED,     /* the two-screen picture */
    KHDAYS_SCREENS_SIDE_BY_SIDE /* both whole, the upper on the left */
};

/* A shape in the one picture, built for this frame: its record for the pass
 * (gfx/onescreen.h, KO_WORDS words) and its colours made transparent. */
typedef struct KhdaysShape {
    uint32_t words[KO_WORDS];
} KhdaysShape;

/* A 3D shape: the HUD's screen-space polygons wholly inside a rectangle of
 * the DS's screen (DS dots), placed in the picture (its top-left at x, y,
 * DS dots of the picture, scaled) or hidden; or, group "all",
 * every polygon whose box's middle is inside the rectangle (a model in a
 * menu's frame, which the port draws larger elsewhere). */
enum { KHDAYS_SHAPE3D_HUD, KHDAYS_SHAPE3D_ALL };
typedef struct KhdaysShape3d {
    int group; /* KHDAYS_SHAPE3D_* */
    int hide;
    float x, y, scale;
    float src_x, src_y, src_w, src_h;
    int whole; /* group "all": every polygon placed, not only those with their middle inside, where
                * the screen over the picture cuts the rest at its frame (the camp's model window) */
    int world; /* group "all": the world's polygons alone, the HUD's left where the HUD's shapes put them */
} KhdaysShape3d;

/* A piece of an animated picture as this frame has it, as the one-screen pass reads it
 * (KHDAYS_PIECE_WORDS words): its rectangle in the picture's texels, its texels in the atlas (a
 * negative width or height turns them over), its corners' colours (RGBA, 1 = the texel's own:
 * left top, right top, left bottom, right bottom), how it goes on what is under it. */
enum { KHDAYS_PIECE_OVER, KHDAYS_PIECE_ADD, KHDAYS_PIECE_TAKE };
#define KHDAYS_PIECE_WORDS 32
typedef struct KhdaysPiece {
    float rect[4];
    float texels[4];
    float corners[16];
    uint32_t blend;
    uint32_t unused[7];
} KhdaysPiece;

/* A rectangle of an animated picture the mouse clicks (`button`): its action and where it is, in
 * the picture's texels. */
typedef struct KhdaysButton {
    const char *action;
    float rect[4];
} KhdaysButton;

/* This frame's composition: the arrays are the module's, valid until the
 * next call. */
typedef struct KhdaysComposition {
    int screens;    /* KHDAYS_SCREENS_* */
    int brightness; /* KOB_* (gfx/onescreen.h) */
    const KhdaysShape *shapes;
    int shape_count;
    const uint32_t *keys; /* BGR555 colours made transparent (KO_KEYS) */
    int key_count;
    const KhdaysShape3d *shapes3d;
    int shape3d_count;
    /* the picture behind everything (`backdrop`): RGBA, red first, kept until the file is read
     * again; NULL when none. It covers the picture, its aspect kept, held at (backdrop_ax,
     * backdrop_ay): 0 its left or top edge on the picture's, 1 its right or bottom one. */
    const uint8_t *backdrop;
    int backdrop_w, backdrop_h;
    float backdrop_ax, backdrop_ay;
    int backdrop_fit; /* 1: inside the picture, its aspect kept, instead of covering it (`backdrop ...
                       * fit`; a screen of the port's laid out over it: host/screens/camp_screen.c) */
    int hide3d_all;   /* `hide3d all`: the 3D not drawn */
    /* `lower-below <share>` (upright on the phone: the world selector's mission panel, round 12): the window draws
     * the picture across its width at the top and the lower screen whole below it, `share` of the width
     * (host/render/gpu_present.c draw_split); 0 when the section does not ask for it */
    float lower_below;
    int lower_whole;  /* the lower screen shown by the shapes whole, its 3D in it: engine A, when it is the lower
                       * screen, composed with its 3D (not apart from it) -- the 3D then not moved by any 3D shape */
    /* the Moogle Shop's screens composed apart (host/render/gfx_render.h khdays_gfx_render_shop), and the camp's
     * (the Files page's upper screen, the Panels page's): by screen (0 the upper, 1 the lower) which
     * (KHDAYS_SHOP_WANT_* bits), the layers the cut leaves out (a bit each), whether the normal one keeps the DS's
     * fade (the lower's list coming and going) and its 3D, how many dots it is slid back (the Panels page's layers
     * scrolled and sprites moved by its slide, put back); their texels a DS dot */
    unsigned shop_screens[2], shop_cut_layers[2];
    int shop_fade[2], shop_with3d[2], shop_slide[2];
    int shop_scale;
    /* an animated picture's: its size (the one that covers the picture; a picture's own size
     * otherwise), its ground (8-bit RGB, red in the low byte) and this frame's pieces, drawn in
     * order on it from the atlas `backdrop` is then; none for a picture */
    int animated; /* 1: `backdrop` is an animated picture's atlas */
    int picture_w, picture_h;
    uint32_t ground;
    const KhdaysPiece *pieces;
    int piece_count;
    const KhdaysButton *buttons; /* an animated picture's */
    int button_count;
} KhdaysComposition;

/* The file, read once (and again when the screens become one). */
void khdays_composition_load(void);

/* The player's HUD size ([video] hud_size: 1 to 8, 4 the default). */
void khdays_composition_set_hud_size(int size);
void khdays_composition_set_hud_options(unsigned options);
/* The game's mission panel (`at mission-panel`): its place in play and in the pause, 1 to 9 (top left to bottom
 * right, a row at a time), and whether it shows in the pause alone. */
void khdays_composition_set_mission_panel(int field_anchor, int pause_anchor, int pause_only);
/* The HUD's factor its size gives (1 at the default size 4). */
float khdays_composition_hud_factor(void);
int khdays_composition_columns(void);

/* The inputs the player has for `action` on the device played, as icons are named (`icon`), in
 * the order to try; none (count 0) when the keyboard is played: the pieces' own texels. Copied. */
void khdays_composition_set_prompt(const char *action, const char *const *inputs, int count);

/* The lower-screen view (the player's button, host/app/profile.h KHDAYS_ACT_LOWER_VIEW): while `on`,
 * every picture of the upper screen also shows the lower screen whole, over everything -- `inset` 0:
 * in the middle at the picture's full height (the DS's 256 x 192); 1: smaller, at the right, the game
 * seen beside it. A picture that already shows the lower screen whole is left as it is. */
void khdays_composition_set_lower_view(int on, int inset);
/* `apart` 1: the window draws the view itself, beside the picture (the phone held upright: below it,
 * host/render/gpu_present.c), so no picture carries it; the view still counts as on. 0 at the start. */
void khdays_composition_set_lower_view_apart(int apart);
int khdays_composition_lower_view(void);
/* Where the last composition made put the view, in the picture's DS dots (x, y, w, h); 0 when it
 * put none. */
int khdays_composition_lower_view_rect(float rect[4]);
/* The last composition's shapes were put aside (a screen of the port's takes the picture): no view in it. */
void khdays_composition_lower_view_drop(void);
/* The phone's single screen over the whole display (FILL, host/render/gpu_present.c): `picture` 1 makes the
 * section condition `phone` hold, the common rule's screen whole and a backdrop's `fit` cover the picture
 * instead of sitting in it at the DS's size; `movies` 1 does the same for the game's own movies (the situation
 * `movie`). Both 0 at the start and on a PC. */
void khdays_composition_set_fill(int picture, int movies);
/* The phone held upright on one screen: `upright` 1 makes the section condition `upright` hold (a section may then
 * put the lower screen below the picture: `lower-below`). 0 at the start and on a PC. */
void khdays_composition_set_upright(int upright);
/* Whether the phone is held upright (khdays_composition_set_upright): the field's dialogue lines are drawn
 * centred in their box then (ui/text.c, round 15). */
int khdays_composition_upright(void);
int khdays_composition_fill(void);
/* The HUD's frame on the phone's filled display: the part of a picture `columns` DS dots wide (192 high) the
 * window shows inside its visible safe area (host/app/mobile_touch.h khdays_mobile_visible), x0, y0, x1, y1 in
 * the picture's DS dots; NULL: none (the whole picture, as on a PC). Every shape not covering the picture is
 * laid out in it instead of the whole picture -- its corners the frame's, one larger than it made smaller to
 * fit -- and in a frame smaller than 256 x 192 the HUD's factor shrinks with it. Set before each composition
 * (host/render/gpu_present.c); a composition for another width ignores it. */
void khdays_composition_set_hud_frame(int columns, const float box[4]);
/* The frame for the last composition's width (the whole picture without one): for the pieces placed by the
 * host (host/render/onescreen_images.c). */
void khdays_composition_hud_frame(float box[4]);

/* The composition for a situation in a picture C DS dots wide. */
void khdays_composition_for(const KhdaysSituation *situation, int columns, KhdaysComposition *out);

#endif
