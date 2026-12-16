#include "video/renderers/psp/soft_compositor.h"

#include <math.h>
#include <string.h>

#include "utils/miscmath.h"
#include "video/enums.h"

// Limits of the OpenGL3 renderer's framebuffer channels; values are clamped like normalized texture writes.
#define INDEX_MAX 1023
#define REMAP_MAX 255

static inline int clamp_int(int value, int low, int high) {
    if(value < low) {
        return low;
    }
    if(value > high) {
        return high;
    }
    return value;
}

void soft_compositor_init(soft_compositor *c) {
    memset(c, 0, sizeof(soft_compositor));

    // Mirror noise() in shaders/palette.frag:
    //   fract(tan(10 * PHI * frag.y) + (0x6b * frag.x) / 256.0)
    // gl_FragCoord is at the pixel centre, and its Y axis points up.
    const float phi = 1.61803398874989484820459f;
    for(int y = 0; y < NATIVE_H; y++) {
        const float frag_y = (float)(NATIVE_H - 1 - y) + 0.5f;
        const float t = tanf(10.0f * phi * frag_y);
        const float frac = t - floorf(t);
        c->noise_row[y] = (uint32_t)(frac * 65536.0f) & 0xFFFF;
    }
    for(int x = 0; x < NATIVE_W; x++) {
        // 0x6b * (x + 0.5) / 256, as a 16.16 fraction.
        c->noise_col[x] = (uint32_t)(0x6b * (2 * x + 1) * 128) & 0xFFFF;
    }

    // shaders/rgba.frag decodes the remap channel with int(texel.g * 255.0), which truncates. GPUs turn the
    // stored 16-bit value into a float by multiplying with 1/65535, so a few values (the powers of two) come
    // back one lower than written. Reproduce that so the output matches the OpenGL3 renderer.
    for(int i = 0; i < 256; i++) {
        volatile float stored = (float)(i * 257) * (1.0f / 65535.0f);
        volatile float scaled = stored * 255.0f;
        c->remap_decode[i] = (uint8_t)(int)scaled;
    }

    // Opaque black palette until the game sets one.
    for(int i = 0; i < VGA_PALETTE_SIZE; i++) {
        c->colors[i] = 0xFF000000u;
    }
    vga_remaps_init(&c->remaps);
}

void soft_compositor_set_palette(soft_compositor *c, const vga_palette *pal, int first, int last) {
    first = clamp_int(first, 0, VGA_PALETTE_SIZE - 1);
    last = clamp_int(last, 0, VGA_PALETTE_SIZE - 1);
    for(int i = first; i <= last; i++) {
        const vga_color *col = &pal->colors[i];
        c->colors[i] = 0xFF000000u | ((uint32_t)col->b << 16) | ((uint32_t)col->g << 8) | (uint32_t)col->r;
        c->brightness[i] = (uint8_t)((col->r + col->g + col->b) / 3);
    }
}

void soft_compositor_set_remaps(soft_compositor *c, const vga_remap_tables *remaps) {
    memcpy(&c->remaps, remaps, sizeof(vga_remap_tables));
}

static inline bool is_decimated(const soft_compositor *c, int x, int y, uint32_t limit) {
    const uint32_t noise = (c->noise_row[y] + c->noise_col[x]) & 0xFFFF;
    return noise * 255u > limit;
}

static inline int remap_lookup(const soft_compositor *c, int table, int index) {
    if(table < 0 || table >= VGA_REMAP_COUNT || index < 0 || index >= VGA_PALETTE_SIZE) {
        return 0; // Out of range texel fetches read zero in the OpenGL3 renderer.
    }
    return c->remaps.tables[table].data[index];
}

typedef enum
{
    BLEND_SET,
    BLEND_ADD,
    BLEND_REMAP,
    BLEND_SHADOW,
    BLEND_TRANSLUCENT,
} blend_mode;

// Same priority as object_array.c add_item().
static blend_mode select_blend_mode(int remap_rounds, unsigned int options) {
    if(options & SPRITE_TRANSLUCENT) {
        return BLEND_TRANSLUCENT;
    }
    if(options & SPRITE_SHADOW) {
        return BLEND_SHADOW;
    }
    if(remap_rounds > 0) {
        return BLEND_REMAP;
    }
    if(options & SPRITE_INDEX_ADD) {
        return BLEND_ADD;
    }
    return BLEND_SET;
}

// Channel values of handle() in shaders/palette.frag.
typedef struct texel_out {
    int index;
    int remap;
    int transl;
    int add;
} texel_out;

static inline texel_out handle(int index, int remap_offset, int remap_rounds, unsigned int options) {
    texel_out out = {0, 0, 0, 0};
    if(options & SPRITE_TRANSLUCENT) {
        // In arenas, only indexes < 0x80 are brightness ramps (16 colors per ramp)
        if(index < 0x80) {
            index = (index & 0xF0) + ((index & 0x0F) >> 1);
        }
        out.transl = clamp_int(index + 1, 0, INDEX_MAX);
        return out;
    }
    if(remap_rounds > 0) {
        out.remap = clamp_int(remap_offset + remap_rounds * 19 + index, 0, REMAP_MAX);
        return out;
    }
    if(options & SPRITE_INDEX_ADD) {
        out.add = clamp_int(index * 60, 0, INDEX_MAX);
        return out;
    }
    out.index = clamp_int(index, 0, INDEX_MAX);
    return out;
}

static inline void write_pixel(soft_compositor *c, int offset, blend_mode mode, const texel_out *v) {
    switch(mode) {
        case BLEND_SET:
            c->index[offset] = (uint16_t)v->index;
            c->remap[offset] = (uint8_t)v->remap;
            c->transl[offset] = (uint16_t)v->transl;
            c->add[offset] = (uint16_t)v->add;
            break;
        case BLEND_ADD:
            c->add[offset] = (uint16_t)v->add;
            break;
        case BLEND_REMAP:
            c->remap[offset] = (uint8_t)v->remap;
            break;
        case BLEND_SHADOW:
            if(v->remap > c->remap[offset]) {
                c->remap[offset] = (uint8_t)v->remap;
            }
            break;
        case BLEND_TRANSLUCENT:
            c->remap[offset] = (uint8_t)v->remap;
            c->transl[offset] = (uint16_t)v->transl;
            c->add[offset] = (uint16_t)v->add;
            break;
    }
}

static inline bool is_transparent_texel(const surface *src, int x, int y) {
    if(y < 0 || y >= src->h) {
        return true;
    }
    return (int)src->data[y * src->w + x] == src->transparent;
}

void soft_compositor_draw(soft_compositor *c, const surface *src, const irect *dst, int remap_offset, int remap_rounds,
                          int palette_offset, int palette_limit, int opacity, unsigned int flip_mode,
                          unsigned int options) {
    if(src == NULL || src->data == NULL || src->w <= 0 || src->h <= 0 || dst->w <= 0 || dst->h <= 0) {
        return;
    }
    if(opacity <= 0) {
        return;
    }

    const int x0 = max2(dst->x, 0);
    const int y0 = max2(dst->y, 0);
    const int x1 = min2(dst->x + dst->w, NATIVE_W);
    const int y1 = min2(dst->y + dst->h, NATIVE_H);
    if(x0 >= x1 || y0 >= y1) {
        return;
    }

    const blend_mode mode = select_blend_mode(remap_rounds, options);
    const bool decimate = opacity < 255;
    const uint32_t decimate_limit = (uint32_t)opacity * 65536u;
    const bool flip_h = (flip_mode & FLIP_HORIZONTAL) != 0;
    const bool flip_v = (flip_mode & FLIP_VERTICAL) != 0;
    const int src_w = src->w;
    const int src_h = src->h;

    // Nearest texel at the pixel centre: floor((x - dst.x + 0.5) * src_w / dst.w), worked out once per column
    // because integer division is slow on the PSP.
    int sx_map[NATIVE_W];
    for(int x = x0; x < x1; x++) {
        int sx = (dst->w == src_w) ? (x - dst->x) : ((2 * (x - dst->x) + 1) * src_w) / (2 * dst->w);
        sx_map[x] = flip_h ? src_w - 1 - sx : sx;
    }

    for(int y = y0; y < y1; y++) {
        int sy = (dst->h == src_h) ? (y - dst->y) : ((2 * (y - dst->y) + 1) * src_h) / (2 * dst->h);
        if(flip_v) {
            sy = src_h - 1 - sy;
        }
        const vga_pixel *src_row = src->data + sy * src_w;
        const int row_offset = y * NATIVE_W;

        for(int x = x0; x < x1; x++) {
            if(decimate && is_decimated(c, x, y, decimate_limit)) {
                continue;
            }
            const int sx = sx_map[x];

            texel_out out;
            if(options & SPRITE_SHADOW) {
                // Four samples of the mask, one texel above to two below, give the coverage.
                int coverage = 0;
                for(int k = -1; k <= 2; k++) {
                    coverage += !is_transparent_texel(src, sx, sy + k);
                }
                if(coverage == 0) {
                    continue;
                }
                out = handle(coverage, remap_offset, remap_rounds, options);
            } else {
                int index = src_row[sx];
                if(index == src->transparent) {
                    continue;
                }
                // Palette offset and limit (for e.g. fonts)
                if(index <= palette_limit) {
                    index = clamp_int(index + palette_offset, 0, palette_limit);
                }
                if(options & SPRITE_REMAP) {
                    index = remap_lookup(c, remap_offset, index);
                }
                out = handle(index, remap_offset, remap_rounds, options);
            }
            write_pixel(c, row_offset + x, mode, &out);
        }
    }
}

static inline uint32_t palette_color(const soft_compositor *c, int index) {
    if(index < 0 || index >= VGA_PALETTE_SIZE) {
        return 0;
    }
    return c->colors[index];
}

static inline int palette_brightness(const soft_compositor *c, int index) {
    if(index < 0 || index >= VGA_PALETTE_SIZE) {
        return 0;
    }
    return c->brightness[index];
}

// Mirrors main() in shaders/rgba.frag.
void soft_compositor_resolve(const soft_compositor *c, uint32_t *out, int stride, unsigned framebuffer_options) {
    const bool credits = (framebuffer_options & FBUFOPT_CREDITS) != 0;
    for(int y = 0; y < NATIVE_H; y++) {
        uint32_t *out_row = out + y * stride;
        const int row_offset = y * NATIVE_W;
        for(int x = 0; x < NATIVE_W; x++) {
            const int o = row_offset + x;
            int idx = c->index[o];
            const int remap_enc = c->remap_decode[c->remap[o]];
            int translucent = c->transl[o];
            const int idx_add = c->add[o];

            if(remap_enc == 0 && translucent == 0 && idx_add == 0) {
                out_row[x] = palette_color(c, idx);
                continue;
            }
            if(credits) {
                out_row[x] = palette_color(c, idx + idx_add);
                continue;
            }

            const int remap_row = remap_enc % 19;
            const int remap_rounds = remap_enc / 19;
            idx += idx_add;
            if(translucent > 0) {
                translucent -= 1;
                if(translucent < 0x80) {
                    // Brightness only applies within a brightness ramp (indexes < 0x80 in arenas)
                    idx = translucent + (palette_brightness(c, idx) >> 5);
                } else {
                    idx = translucent;
                }
            }
            for(int i = 0; i < remap_rounds; i++) {
                idx = remap_lookup(c, remap_row, idx);
            }
            out_row[x] = palette_color(c, idx);
        }
    }
}

void soft_compositor_read_area(const soft_compositor *c, const irect *area, surface *dst) {
    // Like the OpenGL3 renderer (glReadPixels), the area's Y axis starts at the bottom of the screen.
    const int x0 = clamp_int(area->x, 0, NATIVE_W);
    const int y0 = clamp_int(area->y, 0, NATIVE_H);
    const int x1 = clamp_int(area->x + area->w, 0, NATIVE_W);
    const int y1 = clamp_int(area->y + area->h, 0, NATIVE_H);
    const int w = x1 - x0;
    const int h = y1 - y0;
    const int top = NATIVE_H - y1;
    surface_create(dst, w, h);
    for(int y = 0; y < h; y++) {
        const uint16_t *src_row = c->index + (top + y) * NATIVE_W + x0;
        vga_pixel *dst_row = dst->data + y * w;
        for(int x = 0; x < w; x++) {
            dst_row[x] = (vga_pixel)src_row[x];
        }
    }
    dst->transparent = -1;
}
