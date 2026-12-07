/* The HD videos' subtitles (movie_subtitles.h): a video's file of lines (picture, rate, atlas, each
 * line's frames, place and texels), written by tools/hd/theater_movies.py; the format and how frames
 * are counted: docs/HD_SCREENS.md, "The HD videos' subtitles". */
#include "movie_subtitles.h"
#include "subtitle_scale.h"

#include <SDL3/SDL.h>

#include "../render/png_io.h"
#include "../../runtime/core/rom.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../host/app/sync.h"

typedef struct Line {
    int first, end, x, y, u, v, w, h;
    int fade_in, fade_out; /* frames it takes to come and to go (the theater's animated lines'), 0 none */
    int ink;               /* the glyphs' ink height in the picture: its bright rows (the outline left out) */
    int block_bottom;      /* its cue's lowest row's bottom (a round 14 line grows up from there) */
} Line;

typedef struct Subtitles {
    int picture_w, picture_h, rate;
    Line *lines;
    int count;
    uint8_t *pixels; /* the atlas's, until the host's thread makes its texture */
    int atlas_w, atlas_h;
    int ink;    /* the lines' tallest ink, in the picture's pixels (round 14) */
    int widest; /* the widest line, in the picture's pixels (round 14) */
} Subtitles;

static SRWLOCK lock = SRWLOCK_INIT;
static Subtitles loaded; /* the video's, given to the host's thread */
static int fresh;        /* loaded holds what the texture does not show yet */
static Subtitles shown;  /* the host's thread's */
static SDL_Texture *texture;

static void drop(Subtitles *s)
{
    free(s->lines);
    if (s->pixels != NULL) {
        khdays_png_free(s->pixels);
    }
    memset(s, 0, sizeof(*s));
}

/* Reads a video's file; 1 when it has lines. */
static int read_file(const char *path, Subtitles *s)
{
    char line[512], atlas[256] = "", folder[1024];
    FILE *f = fopen(path, "r");
    int capacity = 0;
    const char *error = NULL;
    const char *slash;
    if (f == NULL) {
        return 0;
    }
    memset(s, 0, sizeof(*s));
    s->picture_w = 1920;
    s->picture_h = 1080;
    s->rate = 30;
    while (fgets(line, sizeof(line), f) != NULL) {
        Line l;
        int read;
        if (sscanf(line, "picture %d %d", &s->picture_w, &s->picture_h) == 2 ||
            sscanf(line, "rate %d", &s->rate) == 1 || sscanf(line, "atlas %255s", atlas) == 1) {
            continue;
        }
        l.fade_in = l.fade_out = 0;
        read = sscanf(line, "line %d %d %d %d %d %d %d %d %d %d", &l.first, &l.end, &l.x, &l.y, &l.u, &l.v, &l.w, &l.h,
                      &l.fade_in, &l.fade_out);
        if (read == 8 || read == 10) {
            if (s->count == capacity) {
                const int grown = capacity ? capacity * 2 : 64;
                Line *more = realloc(s->lines, (size_t)grown * sizeof(Line));
                if (more == NULL) {
                    break;
                }
                s->lines = more;
                capacity = grown;
            }
            s->lines[s->count++] = l;
        }
    }
    fclose(f);
    slash = strrchr(path, '/');
    if (strrchr(path, '\\') > slash) {
        slash = strrchr(path, '\\');
    }
    snprintf(folder, sizeof(folder), "%.*s%s", slash != NULL ? (int)(slash - path) : 0, path, slash != NULL ? "/" : "");
    if (s->count > 0 && atlas[0] != '\0' && s->picture_w > 0 && s->picture_h > 0 && s->rate > 0) {
        char file[1300];
        snprintf(file, sizeof(file), "%s%s", folder, atlas);
        s->pixels = khdays_png_read(file, &s->atlas_w, &s->atlas_h, &error);
        if (s->pixels == NULL) {
            fprintf(stderr, "movies: subtitles %s: %s: %s\n", path, file, error != NULL ? error : "not read");
        }
    }
    if (s->pixels == NULL) {
        drop(s);
        return 0;
    }
    /* Round 14: each line's ink height, measured on the atlas -- its glyphs' bright rows, the outline
     * around them left out (the size a reader sees; the theater's font is white with a dark edge) --
     * and its cue's bottom (the lines of one cue -- the same frames and fades -- are rows of a block,
     * which grows up from its lowest row as one, its rows 51 apart, when the phone's portrait enlarges
     * them). A line whose glyphs are not bright (not the theater's own) counts every row with a texel. */
    for (int i = 0; i < s->count; ++i) {
        Line *l = &s->lines[i];
        const int x0 = l->u < 0 ? 0 : l->u;
        const int y0 = l->v < 0 ? 0 : l->v;
        const int x1 = l->u + l->w > s->atlas_w ? s->atlas_w : l->u + l->w;
        const int y1 = l->v + l->h > s->atlas_h ? s->atlas_h : l->v + l->h;
        int top = -1, bottom = -1, bright_top = -1, bright_bottom = -1;
        for (int y = y0; y < y1; ++y) {
            int any = 0, bright = 0;
            for (int x = x0; x < x1; ++x) {
                const uint8_t *p = &s->pixels[4 * ((size_t)y * (size_t)s->atlas_w + (size_t)x)];
                if (p[3] != 0) {
                    any = 1;
                    if ((int)p[0] + (int)p[1] + (int)p[2] > 480) {
                        bright = 1;
                    }
                }
            }
            if (any) {
                if (top < 0) {
                    top = y;
                }
                bottom = y;
            }
            if (bright) {
                if (bright_top < 0) {
                    bright_top = y;
                }
                bright_bottom = y;
            }
        }
        if (bright_top >= 0) {
            top = bright_top;
            bottom = bright_bottom;
        }
        l->ink = top < 0 ? 0 : bottom - top + 1;
        l->block_bottom = l->y + l->h;
        for (int j = 0; j < s->count; ++j) {
            const Line *o = &s->lines[j];
            if (o->first == l->first && o->end == l->end && o->fade_in == l->fade_in && o->fade_out == l->fade_out &&
                o->y + o->h > l->block_bottom) {
                l->block_bottom = o->y + o->h;
            }
        }
        if (l->ink > s->ink) {
            s->ink = l->ink;
        }
        if (l->w > s->widest) {
            s->widest = l->w;
        }
    }
    return 1;
}

void khdays_movie_subtitles_load(const char *movie, int language)
{
    static const char *const codes[] = {"", "en", "fr", "de", "it", "es"};
    char relative[128], path[1024];
    Subtitles s;
    int found;
    memset(&s, 0, sizeof(s));
    if (language >= 1 && language <= 5) {
        snprintf(relative, sizeof(relative), "movies/subtitles/%s/hd%s.txt", codes[language], movie);
        if (!khdays_mods_find(relative, path, (int)sizeof(path))) {
            snprintf(path, sizeof(path), "data/cutscenes/cinematics/subtitles/%s/hd%s.txt", codes[language], movie);
        }
        found = read_file(path, &s);
        if (found) {
            fprintf(stderr, "movies: %s: %d subtitle lines from %s\n", movie, s.count, path);
        }
    }
    AcquireSRWLockExclusive(&lock);
    drop(&loaded);
    loaded = s;
    fresh = 1;
    ReleaseSRWLockExclusive(&lock);
}

void khdays_movie_subtitles_release(void)
{
    if (texture != NULL) {
        SDL_DestroyTexture(texture);
        texture = NULL;
    }
    drop(&shown);
    AcquireSRWLockExclusive(&lock);
    fresh = loaded.count > 0; /* a renderer made again makes it again */
    ReleaseSRWLockExclusive(&lock);
}

void khdays_movie_subtitles_draw(SDL_Renderer *renderer, double time, double fps, int width, int height,
                                 float least_ink)
{
    int frame;
    float kx, ky;
    AcquireSRWLockExclusive(&lock);
    if (fresh) {
        fresh = 0;
        if (texture != NULL) {
            SDL_DestroyTexture(texture);
            texture = NULL;
        }
        drop(&shown);
        shown = loaded;
        if (loaded.lines != NULL) {
            /* a copy: loaded keeps its own for a renderer made again */
            shown.lines = malloc((size_t)loaded.count * sizeof(Line));
            if (shown.lines != NULL) {
                memcpy(shown.lines, loaded.lines, (size_t)loaded.count * sizeof(Line));
            } else {
                shown.count = 0;
            }
        }
        shown.pixels = NULL;
        if (loaded.pixels != NULL && shown.count > 0) {
            texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, loaded.atlas_w,
                                        loaded.atlas_h);
            if (texture != NULL) {
                SDL_UpdateTexture(texture, NULL, loaded.pixels, loaded.atlas_w * 4);
                SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
                SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_LINEAR);
            }
        }
    }
    ReleaseSRWLockExclusive(&lock);
    if (texture == NULL || shown.count == 0) {
        return;
    }
    if (fps > 0.0 && (SDL_fabs(fps - shown.rate) < 0.01 || SDL_fabs(fps - shown.rate * 1000.0 / 1001.0) < 0.01)) {
        frame = (int)SDL_floor(time * fps + 0.5);
    } else {
        frame = (int)SDL_floor(time * shown.rate + 0.5);
    }
    kx = (float)width / (float)shown.picture_w;
    ky = (float)height / (float)shown.picture_h;
    /* Round 14: on the phone held upright (least_ink > 0) the lines are drawn so their glyphs' ink is
     * least_ink pixels tall -- the size the phone's other text has -- as far as the picture's width lets
     * them, each line centred where it was and its cue growing up from its own bottom; and their places
     * kept inside the picture. 1 (the file's own size: the desktop, the landscape) otherwise. */
    const float grow = khdays_subtitle_grow(least_ink, (float)shown.ink * ky, (float)shown.widest * kx, (float)width);
    if (grow > 1.0f) {
        static int told;
        if (!told) {
            told = 1;
            fprintf(stderr,
                    "movies: the subtitles drawn at %.2fx: the lines' ink %d pixels of the picture (%.1f drawn), "
                    "the widest line %d (* %.2f = %d of %d)\n",
                    (double)grow, shown.ink, (double)((float)shown.ink * ky * grow), shown.widest, (double)kx,
                    (int)((float)shown.widest * kx), width);
        }
    }
    for (int i = 0; i < shown.count; ++i) {
        const Line *l = &shown.lines[i];
        if (frame >= l->first && frame < l->end) {
            const SDL_FRect from = {(float)l->u, (float)l->v, (float)l->w, (float)l->h};
            float place[4];
            SDL_FRect at;
            khdays_subtitle_place((float)l->x, (float)l->y, (float)l->w, (float)l->h, (float)l->block_bottom,
                                  (float)shown.picture_w, (float)shown.picture_h, grow, place);
            at = (SDL_FRect){place[0] * kx, place[1] * ky, place[2] * kx, place[3] * ky};
            float alpha = 1.0f;
            if (l->fade_in > 0 && frame - l->first < l->fade_in) {
                alpha = (float)(frame - l->first + 1) / (float)(l->fade_in + 1);
            }
            if (l->fade_out > 0 && l->end - frame <= l->fade_out) {
                alpha = SDL_min(alpha, (float)(l->end - frame) / (float)(l->fade_out + 1));
            }
            SDL_SetTextureAlphaModFloat(texture, alpha);
            SDL_RenderTexture(renderer, texture, &from, &at);
        }
    }
    SDL_SetTextureAlphaModFloat(texture, 1.0f);
}
