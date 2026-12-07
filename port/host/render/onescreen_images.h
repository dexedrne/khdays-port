/* Place independent images beside their source shapes, preserving the composition's order. */
#ifndef KHDAYS_ONESCREEN_IMAGES_H
#define KHDAYS_ONESCREEN_IMAGES_H

#include "../../ui/composition.h"

typedef struct KhdaysFramePackage KhdaysFramePackage;
/* Nonzero disables native banner crops/timing; native HUD visibility and placement stay the game's. */
int khdays_onescreen_information(const KhdaysFramePackage *package, KhdaysSituation *situation);

/* The resulting shapes stay valid until the next call; input is a fresh composition. */
void khdays_onescreen_images(const KhdaysFramePackage *package, const KhdaysSituation *situation,
                             KhdaysComposition *composition);

/* Round 13 (from sonofskywalker3's khdays-358-android beta 13, "the lower screen shown whole is drawn at the
 * scale it shows at"): the scale a shape showing most of the lower screen undimmed (a tutorial's page, the load
 * menu, a world list) is shown at, the picture's own dots `shown` window pixels each (gpu_present.c
 * shown_scale): `shown` times the shape's scale, rounded up; 0 when no shape shows that much of it -- the
 * field's crops of it and dimmed backdrops keep the 2D's setting. */
int khdays_onescreen_lower_scale(const uint32_t *shapes, int count, float shown);
/* That page's rectangle: its source in the lower screen and its destination in the picture, DS dots
 * (x0, y0, x1, y1 each). 1 only when one shape shows most of the lower screen undimmed and no other shape reads
 * the lower screen: the picture can leave it out and the window draw the screen itself, at its size. */
int khdays_onescreen_lower_page(const uint32_t *shapes, int count, float src[4], float dst[4]);

#endif
