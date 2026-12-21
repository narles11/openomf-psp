#ifndef SOFT_COMPOSITOR_H
#define SOFT_COMPOSITOR_H

/**
 * @file soft_compositor.h
 * @brief CPU implementation of the paletted framebuffer used by the OpenGL3 renderer.
 *
 * The OpenGL3 renderer draws sprites into a four-channel "paletted" framebuffer with shaders
 * (shaders/palette.frag), then converts it to colours (shaders/rgba.frag). The PSP graphics chip
 * has no shaders, so this module does the same work on the CPU, pixel for pixel. Its framebuffer
 * holds the same four values per pixel:
 *
 *   index:   palette index (MODE_SET)
 *   remap:   remap_offset + remap_rounds * 19 [+ index] (MODE_REMAP, MODE_SPRITE_SHADOW)
 *   transl:  translucent sprite palette index + 1, 0 = none (MODE_TRANSLUCENT)
 *   add:     additive index * 60 (MODE_ADD)
 *
 * The last three ("effects") are rare, so they share one packed word per pixel, and a flag per row
 * says whether the row has any. Rows without effects are cheap to draw and to convert.
 *
 * The module has no platform dependencies, so it can be tested on a desktop.
 */

#include <stdbool.h>
#include <stdint.h>

#include "utils/rect.h"
#include "video/surface.h"
#include "video/vga_palette.h"
#include "video/vga_remap.h"
#include "video/video_mode.h"

#define SOFT_OPAQUE_CACHE_SIZE 8

/** Which rows of a surface have no transparent pixels, so they can be copied whole. */
typedef struct soft_opaque_rows {
    const vga_pixel *data;
    unsigned int guid;
    int w;
    int h;
    int transparent;
    uint8_t *opaque; ///< One flag per row
    unsigned last_use;
} soft_opaque_rows;

typedef struct soft_compositor {
    vga_pixel index[NATIVE_W * NATIVE_H]; ///< Palette index per pixel
    uint32_t fx[NATIVE_W * NATIVE_H];     ///< Packed remap, transl and add values, see soft_compositor.c
    bool row_fx[NATIVE_H];                ///< False if every fx value in the row is zero

    // Copies of the VGA state, refreshed by the renderer when they change.
    vga_remap_tables remaps;
    uint32_t colors[VGA_PALETTE_SIZE];    ///< Palette as 0xAABBGGRR (byte order R, G, B, A in memory)
    uint8_t brightness[VGA_PALETTE_SIZE]; ///< (r + g + b) / 3 for each palette entry

    // How shaders/rgba.frag decodes the remap channel, see soft_compositor_init().
    // The decoded value split into the remap table to use and how many times to apply it.
    uint8_t remap_row[256];
    uint8_t remap_rounds[256];

    soft_opaque_rows opaque_cache[SOFT_OPAQUE_CACHE_SIZE];
    unsigned opaque_clock;

    // Opacity decimation thresholds, 16.16 fixed point fractions.
    uint32_t noise_row[NATIVE_H];
    uint32_t noise_col[NATIVE_W];
} soft_compositor;

/** Which code path drew a sprite, for performance statistics. */
typedef enum
{
    SOFT_DRAW_SKIPPED, ///< Nothing visible
    SOFT_DRAW_FAST,    ///< Opaque sprite with no effects
    SOFT_DRAW_EFFECTS, ///< Palette offset, remap, translucency, additive or opacity
    SOFT_DRAW_SHADOW,  ///< Shadow
    SOFT_DRAW_PATH_COUNT,
} soft_draw_path;

void soft_compositor_init(soft_compositor *c);

void soft_compositor_close(soft_compositor *c);

void soft_compositor_set_palette(soft_compositor *c, const vga_palette *pal, int first, int last);

void soft_compositor_set_remaps(soft_compositor *c, const vga_remap_tables *remaps);

/**
 * Draw one surface into the paletted framebuffer, with the same arguments as renderer draw_surface.
 *
 * @param pixels If not NULL, receives the number of screen pixels the sprite covers.
 * @return The code path that drew it.
 */
soft_draw_path soft_compositor_draw(soft_compositor *c, const surface *src, const irect *dst, int remap_offset,
                                    int remap_rounds, int palette_offset, int palette_limit, int opacity,
                                    unsigned int flip_mode, unsigned int options, int *pixels);

/**
 * Convert the paletted framebuffer to final palette indexes, for display through a 256-colour palette.
 *
 * @param out Destination, NATIVE_W x NATIVE_H bytes.
 * @param stride Distance between output rows, in bytes.
 * @param framebuffer_options Options given to render_prepare (FBUFOPT_*).
 * Rows whose effects have all been drawn over get their row flag cleared.
 *
 * @return false if some pixel's colour is outside the first 256 palette entries (or outside the palette,
 *         which the OpenGL3 renderer shows as black). The output is then incomplete: use
 *         soft_compositor_resolve() for this frame instead.
 */
bool soft_compositor_resolve_indexed(soft_compositor *c, uint8_t *out, int stride, unsigned framebuffer_options);

/**
 * Convert the paletted framebuffer to colours.
 *
 * @param out Destination pixels as 0xAABBGGRR words, NATIVE_W x NATIVE_H.
 * @param stride Distance between output rows, in pixels.
 * @param framebuffer_options Options given to render_prepare (FBUFOPT_*).
 */
void soft_compositor_resolve(soft_compositor *c, uint32_t *out, int stride, unsigned framebuffer_options);

/**
 * Copy the palette indexes of an area into a new surface (for render_area_finish).
 * As in the OpenGL3 renderer, area->y counts from the bottom of the screen.
 */
void soft_compositor_read_area(const soft_compositor *c, const irect *area, surface *dst);

#endif // SOFT_COMPOSITOR_H
