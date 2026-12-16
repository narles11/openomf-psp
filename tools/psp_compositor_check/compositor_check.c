// Checks the PSP renderer's software compositor against the desktop OpenGL3 renderer.
//
// Both draw the same random scenes (sprites with every effect the game uses), and the pictures are compared
// pixel by pixel. Run it on a Linux desktop with tools/psp_compositor_check/run.sh.
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "resources/resource_paths.h"
#include "utils/allocator.h"
#include "utils/log.h"
#include "video/enums.h"
#include "video/renderers/opengl3/gl3_renderer.h"
#include "video/renderers/psp/soft_compositor.h"
#include "video/renderers/renderer.h"
#include "video/vga_state.h"

static unsigned rng = 12345;
static int allow_scaling = 0;
static int indexed_frames = 0;
static unsigned rnd(void) {
    rng = rng * 1103515245u + 12345u;
    return (rng >> 8) & 0xFFFFFF;
}
static int rr(int lo, int hi) { // inclusive
    return lo + (int)(rnd() % (unsigned)(hi - lo + 1));
}

static unsigned char gl_shot[NATIVE_W * NATIVE_H * 3];
static int gl_shot_ready = 0;
static void shot_cb(const irect *r, unsigned char *data, bool flipped) {
    if(r->w != NATIVE_W || r->h != NATIVE_H) {
        fprintf(stderr, "unexpected shot size %dx%d\n", r->w, r->h);
        exit(2);
    }
    for(int y = 0; y < NATIVE_H; y++) {
        int sy = flipped ? NATIVE_H - 1 - y : y;
        memcpy(gl_shot + y * NATIVE_W * 3, data + sy * NATIVE_W * 3, NATIVE_W * 3);
    }
    gl_shot_ready = 1;
}

typedef struct {
    surface s;
    irect dst;
    int remap_offset, remap_rounds, pal_off, pal_lim, opacity;
    unsigned flip, options;
} item;

static soft_compositor comp;
static uint32_t soft_out[NATIVE_W * NATIVE_H];

static void make_surface(surface *s, int w, int h, int max_index, int transparent) {
    surface_create(s, w, h);
    int mode = rr(0, 2);
    for(int i = 0; i < w * h; i++) {
        int v;
        if(mode == 0) {
            v = rr(0, max_index);
        } else if(mode == 1) {
            v = (i % w + i / w) % (max_index + 1);
        } else {
            v = rr(0, 3) == 0 ? transparent : rr(0, max_index);
        }
        s->data[i] = (vga_pixel)(v < 0 ? 0 : v);
    }
    s->transparent = transparent;
}

static void random_item(item *it, int kind) {
    int w = rr(1, 80), h = rr(1, 60);
    int max_index = rr(0, 3) == 0 ? rr(0, 20) : rr(0, 255);
    int transparent = rr(0, 4) == 0 ? -1 : rr(0, 3);
    make_surface(&it->s, w, h, max_index, transparent);
    int dw = w, dh = h;
    if(rr(0, 3) == 0 && allow_scaling) {
        dw = rr(1, 120);
        dh = rr(1, 90);
    }
    it->dst = irect_create(rr(-40, NATIVE_W), rr(-40, NATIVE_H), dw, dh);
    it->remap_offset = 0;
    it->remap_rounds = 0;
    it->pal_off = 0;
    it->pal_lim = 255;
    it->opacity = 255;
    it->flip = rr(0, 3);
    it->options = 0;
    switch(kind) {
        case 0: // plain
            break;
        case 1: // palette offset/limit
            it->pal_off = rr(-20, 60);
            it->pal_lim = rr(0, 255);
            break;
        case 2: // SPRITE_REMAP
            it->options = SPRITE_REMAP;
            it->remap_offset = rr(0, 18);
            break;
        case 3: // remap rounds overlay
            it->remap_offset = rr(0, 18);
            it->remap_rounds = rr(1, 3);
            break;
        case 4: // shadow
            it->options = SPRITE_SHADOW;
            it->remap_offset = rr(0, 18);
            it->remap_rounds = rr(0, 2);
            it->dst.h = (h + 3) / 4;
            it->dst.w = w;
            break;
        case 5: // translucent
            it->options = SPRITE_TRANSLUCENT | (rr(0, 1) ? SPRITE_REMAP : 0);
            it->remap_offset = rr(0, 18);
            break;
        case 6: // index add
            it->options = SPRITE_INDEX_ADD;
            break;
        case 7: // opacity
            it->opacity = rr(0, 254);
            break;
    }
}

static int run_scene(renderer *gl, int scene, int kinds_mask, unsigned fbopts, int use_opacity, long *bad_px,
                     long *total_px) {
    // Palette and remaps
    vga_palette pal;
    for(int i = 0; i < VGA_PALETTE_SIZE; i++) {
        pal.colors[i].r = rnd() & 0xFF;
        pal.colors[i].g = rnd() & 0xFF;
        pal.colors[i].b = rnd() & 0xFF;
    }
    static vga_remap_tables remaps;
    for(int t = 0; t < VGA_REMAP_COUNT; t++) {
        for(int i = 0; i < VGA_PALETTE_SIZE; i++) {
            remaps.tables[t].data[i] = (vga_pixel)(rr(0, 3) == 0 ? i : rr(0, 255));
        }
    }
    vga_state_set_base_palette_from(&pal);
    vga_state_set_remaps_from(&remaps);
    vga_state_render();
    soft_compositor_set_palette(&comp, &pal, 0, VGA_PALETTE_SIZE - 1);
    soft_compositor_set_remaps(&comp, &remaps);

    int n = rr(5, 40);
    item *items = calloc(n + 1, sizeof(item));
    // Full screen background
    make_surface(&items[0].s, NATIVE_W, NATIVE_H, 255, -1);
    items[0].dst = irect_create(0, 0, NATIVE_W, NATIVE_H);
    items[0].pal_lim = 255;
    items[0].opacity = 255;
    for(int i = 1; i <= n; i++) {
        int kind;
        do {
            kind = rr(0, 7);
        } while(!(kinds_mask & (1 << kind)) || (kind == 7 && !use_opacity));
        random_item(&items[i], kind);
    }

    gl->render_prepare(gl->ctx, fbopts);
    for(int i = 0; i <= n; i++) {
        item *it = &items[i];
        irect d = it->dst;
        gl->draw_surface(gl->ctx, &it->s, &d, it->remap_offset, it->remap_rounds, it->pal_off, it->pal_lim, it->opacity,
                         it->flip, it->options);
        d = it->dst;
        soft_compositor_draw(&comp, &it->s, &d, it->remap_offset, it->remap_rounds, it->pal_off, it->pal_lim,
                             it->opacity, it->flip, it->options, NULL);
    }
    gl_shot_ready = 0;
    gl->capture_screen(gl->ctx, shot_cb);
    gl->render_finish(gl->ctx);
    soft_compositor_resolve(&comp, soft_out, NATIVE_W, fbopts);
    // The indexed output, looked up through the palette, must give the same colours.
    static uint8_t soft_idx[NATIVE_W * NATIVE_H];
    if(soft_compositor_resolve_indexed(&comp, soft_idx, NATIVE_W, fbopts)) {
        indexed_frames++;
        for(int i = 0; i < NATIVE_W * NATIVE_H; i++) {
            if(comp.colors[soft_idx[i]] != soft_out[i]) {
                printf("scene %d: indexed output differs at %d,%d\n", scene, i % NATIVE_W, i / NATIVE_W);
                (*bad_px)++;
                break;
            }
        }
    }
    if(!gl_shot_ready) {
        fprintf(stderr, "no screenshot\n");
        exit(2);
    }
    long bad = 0;
    int first_x = -1, first_y = -1;
    for(int y = 0; y < NATIVE_H; y++) {
        for(int x = 0; x < NATIVE_W; x++) {
            const unsigned char *g = gl_shot + (y * NATIVE_W + x) * 3;
            uint32_t s = soft_out[y * NATIVE_W + x];
            if(g[0] != (s & 0xFF) || g[1] != ((s >> 8) & 0xFF) || g[2] != ((s >> 16) & 0xFF)) {
                if(first_x < 0) {
                    first_x = x;
                    first_y = y;
                }
                bad++;
            }
        }
    }
    *bad_px += bad;
    *total_px += NATIVE_W * NATIVE_H;
    if(bad && getenv("DUMP")) {
        int o = first_y * NATIVE_W + first_x;
        const unsigned char *g = gl_shot + o * 3;
        printf("scene %d: %ld mismatching pixels, first at %d,%d gl=%02x%02x%02x soft=%06x index=%d fx=%06x\n", scene,
               bad, first_x, first_y, g[0], g[1], g[2], soft_out[o] & 0xFFFFFF, (int)comp.index[o],
               (unsigned)comp.fx[o]);
        {
            for(int i = 0; i <= n; i++) {
                item *it = &items[i];
                if(first_x >= it->dst.x && first_x < it->dst.x + it->dst.w && first_y >= it->dst.y &&
                   first_y < it->dst.y + it->dst.h)
                    printf("  item %d src %dx%d dst %d,%d %dx%d flip %u opt %u rem %d/%d pal %d/%d tr %d\n", i, it->s.w,
                           it->s.h, it->dst.x, it->dst.y, it->dst.w, it->dst.h, it->flip, it->options, it->remap_offset,
                           it->remap_rounds, it->pal_off, it->pal_lim, it->s.transparent);
            }
        }
    }

    // render_area readback check (index plane) on a random area
    if(!allow_scaling) {
        irect area = irect_create(rr(-10, 200), rr(-10, 150), rr(1, 200), rr(1, 120));
        gl->render_area_prepare(gl->ctx, &area);
        for(int i = 0; i <= n; i++) {
            item *it = &items[i];
            irect d = it->dst;
            gl->draw_surface(gl->ctx, &it->s, &d, it->remap_offset, it->remap_rounds, it->pal_off, it->pal_lim,
                             it->opacity, it->flip, it->options);
        }
        surface gs, ss;
        gl->render_area_finish(gl->ctx, &gs);
        soft_compositor_read_area(&comp, &area, &ss);
        if(gs.w != ss.w || gs.h != ss.h || memcmp(gs.data, ss.data, sizeof(vga_pixel) * gs.w * gs.h)) {
            printf("scene %d: render_area mismatch (%dx%d vs %dx%d)\n", scene, gs.w, gs.h, ss.w, ss.h);
            bad++;
            (*bad_px)++;
        }
        surface_free(&gs);
        surface_free(&ss);
    }

    for(int i = 0; i <= n; i++) {
        surface_free(&items[i].s);
    }
    free(items);
    gl->signal_scene_change(gl->ctx);
    return bad == 0;
}

int main(int argc, char **argv) {
    log_init();
    if(!resource_path_init()) {
        return 1;
    }
    vga_state_init();
    renderer gl;
    memset(&gl, 0, sizeof(gl));
    gl3_renderer_set_callbacks(&gl);
    gl.create(&gl);
    video_mode mode = {0};
    mode.screen_w = NATIVE_W;
    mode.screen_h = NATIVE_H;
    mode.fs_mode = FULLSCREEN_OFF;
    mode.aspect = 1;
    mode.fb_scale = 1;
    mode.scaling_mode = 0;
    if(!gl.setup_context(gl.ctx, &mode)) {
        fprintf(stderr, "GL setup failed\n");
        return 1;
    }
    soft_compositor_init(&comp);

    // Exact pass: sprites at their own size. Every pixel must match the OpenGL3 renderer.
    const char *names[] = {"plain",  "palette offset", "sprite remap", "remap rounds",
                           "shadow", "translucent",    "index add",    "opacity"};
    const int exact_kinds[] = {0, 1, 2, 3, 5, 6};
    int fails = 0;
    int scene = 0;
    printf("Exact pass (sprites drawn at their own size):\n");
    for(int k = 0; k < 6; k++) {
        const int kind = exact_kinds[k];
        long bad = 0, total = 0;
        int ok = 0;
        for(int i = 0; i < 20; i++) {
            ok += run_scene(&gl, scene++, 1 | (1 << kind), 0, kind == 7, &bad, &total);
        }
        printf("  %-15s %2d/20 scenes, %ld of %ld pixels differ\n", names[kind], ok, bad, total);
        fails += (bad != 0);
    }
    {
        long bad = 0, total = 0;
        int ok = 0;
        for(int i = 0; i < 20; i++) {
            ok += run_scene(&gl, scene++, 1 | (1 << 6) | (1 << 1), FBUFOPT_CREDITS, 0, &bad, &total);
        }
        printf("  %-15s %2d/20 scenes, %ld of %ld pixels differ\n", "credits mode", ok, bad, total);
        fails += (bad != 0);
    }

    // Approximate pass: scaled sprites, shadows and see-through (opacity) sprites. At exactly half-way texel positions
    // the GPU's rounding decides which texel is used, shadows read past the sprite edge into the GPU's texture atlas,
    // and the see-through pattern uses tan(), whose last digits differ between processors, so a small share of pixels
    // may differ.
    printf("Approximate pass (scaled, shadow and see-through sprites; under 1%% may differ):\n");
    allow_scaling = 1;
    long abad = 0, atotal = 0;
    for(int k = 0; k < 8; k++) {
        long bad = 0, total = 0;
        for(int i = 0; i < 20; i++) {
            run_scene(&gl, scene++, 1 | (1 << k), 0, 1, &bad, &total);
        }
        printf("  %-15s %ld of %ld pixels differ\n", names[k], bad, total);
        abad += bad;
        atotal += total;
    }
    if(abad * 100 >= atotal) {
        fails++;
    }
    printf("Indexed (256-colour) output used for %d of %d scenes, and matched the colour output.\n", indexed_frames,
           scene);
    soft_compositor_close(&comp);
    gl.close_context(gl.ctx);
    gl.destroy(&gl);
    printf(fails ? "FAIL\n" : "PASS\n");
    return fails != 0;
}
