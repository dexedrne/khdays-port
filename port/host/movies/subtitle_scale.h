/* The cutscene subtitles' size and place when the phone held upright draws them larger (round 14):
 * the HD videos' lines (host/movies/movie_subtitles.c). The arithmetic apart from it, so a host test
 * can check it. */
#ifndef KHDAYS_SUBTITLE_SCALE_H
#define KHDAYS_SUBTITLE_SCALE_H

#ifdef __cplusplus
extern "C" {
#endif

/* How many times a text is drawn when its glyphs' ink must be at least `least_ink` pixels tall
 * (`ink_height` is the ink's height before growing, `ink_width` its width, `width` the room it must
 * fit in -- all in the same pixels): the larger of what the height asks for and 1, but no more than
 * the width allows. 1 when least_ink is 0 or less (the text as the file has it) or the ink is not
 * known. */
float khdays_subtitle_grow(float least_ink, float ink_height, float ink_width, float width);

/* The place `place` (x, y, w, h) of a line drawn `grow` times: centred on its own middle, grown up
 * from `block_bottom` (its cue's lowest row's bottom, the line itself's for one row), and kept inside
 * a picture `picture_w` x `picture_h`. The line's own place before it: x, y, w, h. */
void khdays_subtitle_place(float x, float y, float w, float h, float block_bottom, float picture_w, float picture_h,
                           float grow, float place[4]);

#ifdef __cplusplus
}
#endif

#endif
