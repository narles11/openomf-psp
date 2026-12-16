/**
 * @file psp_renderer.c
 * @brief Renderer for the Sony PSP.
 *
 * The PSP graphics chip (the GE) has no shaders, so sprites are composited on the CPU by soft_compositor,
 * exactly as the OpenGL3 renderer's shaders would do it. Each frame the result is converted to colours in a
 * 320x200 texture in main memory, and the GE scales that texture to the 480x272 screen.
 */
#include "video/renderers/psp/psp_renderer.h"

// The PSP SDK headers do not build cleanly with -pedantic.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#include <pspdisplay.h>
#include <pspge.h>
#include <pspgu.h>
#include <psppower.h>
#include <pspthreadman.h>
#include <psputils.h>
#pragma GCC diagnostic pop
#include <string.h>

#include "utils/allocator.h"
#include "utils/log.h"
#include "video/enums.h"
#include "video/renderers/psp/soft_compositor.h"
#include "video/renderers/renderer.h"
#include "video/vga_state.h"

#define SCREEN_W 480
#define SCREEN_H 272
#define FRAME_STRIDE 512 // Framebuffer row length in pixels; the GE wants a power of two.
#define FRAME_BYTES (FRAME_STRIDE * SCREEN_H * 4)

#define TEX_STRIDE 512 // Texture row length in pixels; must be a power of two.
#define TEX_W 512
#define TEX_H 256

#define STRIP_W 64 // Draw the screen in vertical strips; narrow strips use the GE texture cache well.
#define DISPLAY_LIST_SIZE (64 * 1024)
#define STATS_FRAMES 300 // Log frame timings every 300 frames (5 seconds at 60 frames per second).

typedef struct psp_vertex {
    unsigned short u, v;
    short x, y, z;
} psp_vertex;

typedef struct psp_context {
    soft_compositor compositor;
    video_mode mode;
    unsigned framebuffer_options;
    int target_move_x;
    int target_move_y;
    irect area; ///< Area given to render_area_prepare
    video_screenshot_signal screenshot_cb;

    // Frame timing, in microseconds, summed over STATS_FRAMES frames.
    unsigned stats_frames;
    unsigned stats_draw_us;    ///< Compositing sprites (draw_surface)
    unsigned stats_resolve_us; ///< Converting the composited frame to colours
    unsigned stats_gpu_us;     ///< Scaling to the screen on the GE
    unsigned stats_wait_us;    ///< Waiting for the screen refresh
    // Sprites by code path, summed over STATS_FRAMES frames.
    unsigned stats_path_draws[SOFT_DRAW_PATH_COUNT];
    unsigned stats_path_pixels[SOFT_DRAW_PATH_COUNT];
    unsigned stats_path_us[SOFT_DRAW_PATH_COUNT];
    unsigned stats_fx_rows; ///< Rows with effects when the frame was converted
} psp_context;

// The GE reads these by address: keep them out of the heap and aligned.
static unsigned int __attribute__((aligned(16))) display_list[DISPLAY_LIST_SIZE / sizeof(unsigned int)];
// Normally each frame goes to the GE as palette indexes (one byte per pixel) plus a 256-colour palette, and
// the GE looks up the colours. Frames that use colours beyond the first 256 go as full colours instead.
static uint8_t __attribute__((aligned(64))) frame_indexes[TEX_STRIDE * TEX_H];
static uint32_t __attribute__((aligned(64))) frame_colors[TEX_STRIDE * TEX_H];
static uint32_t __attribute__((aligned(64))) frame_palette[256];

static renderer_availability get_availability(void) {
    return RENDERER_HEALTHY;
}

static const char *get_description(void) {
    return "PSP renderer (software compositing, GE scaling)";
}

static const char *get_name(void) {
    return "PSP";
}

/**
 * Time a fixed loop, as a check of the real processor speed: custom firmware can set the clock
 * without the clock functions knowing. About 20 ms at 333 MHz.
 */
static void log_clock_check(void) {
    volatile unsigned counter = 0;
    const unsigned start = sceKernelGetSystemTimeLow();
    for(unsigned i = 0; i < 1000000; i++) {
        counter++;
    }
    log_info("PSP clock check: 1000000 loop steps took %u us", sceKernelGetSystemTimeLow() - start);
}

static bool setup_context(void *userdata, const video_mode *mode) {
    psp_context *ctx = userdata;
    ctx->mode = *mode;
    ctx->framebuffer_options = 0;
    ctx->target_move_x = 0;
    ctx->target_move_y = 0;
    ctx->screenshot_cb = NULL;
    soft_compositor_init(&ctx->compositor);

    // PSP programs start with the processor at 222 MHz. 333 MHz is the fastest official setting.
    const int clock_before = scePowerGetCpuClockFrequencyInt();
    scePowerSetClockFrequency(333, 333, 166);
    log_info("PSP processor clock: %d MHz before, %d MHz now (bus %d MHz)", clock_before,
             scePowerGetCpuClockFrequencyInt(), scePowerGetBusClockFrequencyInt());
    log_clock_check();
    memset(frame_indexes, 0, sizeof(frame_indexes));
    memset(frame_colors, 0, sizeof(frame_colors));

    // VRAM layout (offsets from the start of VRAM): draw buffer, display buffer.
    void *draw_buffer = (void *)0;
    void *disp_buffer = (void *)FRAME_BYTES;

    sceGuInit();
    sceGuStart(GU_DIRECT, display_list);
    sceGuDrawBuffer(GU_PSM_8888, draw_buffer, FRAME_STRIDE);
    sceGuDispBuffer(SCREEN_W, SCREEN_H, disp_buffer, FRAME_STRIDE);
    sceGuOffset(2048 - (SCREEN_W / 2), 2048 - (SCREEN_H / 2));
    sceGuViewport(2048, 2048, SCREEN_W, SCREEN_H);
    sceGuScissor(0, 0, SCREEN_W, SCREEN_H);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDisable(GU_BLEND);
    sceGuEnable(GU_TEXTURE_2D);
    sceGuClearColor(0xFF000000);
    sceGuClear(GU_COLOR_BUFFER_BIT);
    sceGuFinish();
    sceGuSync(GU_SYNC_FINISH, GU_SYNC_WHAT_DONE);
    sceDisplayWaitVblankStart();
    sceGuDisplay(GU_TRUE);

    vga_state_mark_dirty();
    log_info("PSP renderer initialized!");
    return true;
}

static bool reset_context_with(void *userdata, const video_mode *mode) {
    psp_context *ctx = userdata;
    ctx->mode = *mode;
    log_info("PSP renderer reset.");
    return true;
}

static void close_context(void *userdata) {
    psp_context *ctx = userdata;
    soft_compositor_close(&ctx->compositor);
    sceGuDisplay(GU_FALSE);
    sceGuTerm();
    log_info("PSP renderer closed.");
}

static void flush_remaps(psp_context *ctx) {
    vga_remap_tables *tables;
    if(vga_state_is_remap_dirty(&tables)) {
        soft_compositor_set_remaps(&ctx->compositor, tables);
        vga_state_mark_remaps_flushed();
    }
}

static void flush_palette(psp_context *ctx) {
    vga_index first, last;
    vga_palette *pal;
    if(vga_state_is_palette_dirty(&pal, &first, &last)) {
        soft_compositor_set_palette(&ctx->compositor, pal, first, last);
        vga_state_mark_palette_flushed();
    }
}

static void draw_surface(void *userdata, const surface *src_surface, irect *dst, int remap_offset, int remap_rounds,
                         int palette_offset, int palette_limit, int opacity, unsigned int flip_mode,
                         unsigned int options) {
    psp_context *ctx = userdata;
    const unsigned start = sceKernelGetSystemTimeLow();
    if(options & SPRITE_REMAP) {
        flush_remaps(ctx);
    }
    int pixels;
    const soft_draw_path path =
        soft_compositor_draw(&ctx->compositor, src_surface, dst, remap_offset, remap_rounds, palette_offset,
                             palette_limit, opacity, flip_mode, options, &pixels);
    const unsigned elapsed = sceKernelGetSystemTimeLow() - start;
    ctx->stats_draw_us += elapsed;
    ctx->stats_path_draws[path]++;
    ctx->stats_path_pixels[path] += pixels;
    ctx->stats_path_us[path] += elapsed;
}

static void move_target(void *userdata, int x, int y) {
    psp_context *ctx = userdata;
    ctx->target_move_x = x;
    ctx->target_move_y = y;
}

static void render_prepare(void *userdata, unsigned framebuffer_options) {
    psp_context *ctx = userdata;
    ctx->framebuffer_options = framebuffer_options;
    flush_remaps(ctx);
}

/**
 * Where the 320x200 picture goes on the 480x272 screen.
 * aspect 0 keeps the original 4:3 shape (as on a VGA monitor), aspect 1 stretches to the full screen.
 */
static irect get_output_rect(const psp_context *ctx) {
    irect out;
    if(ctx->mode.aspect == 1) {
        out = irect_create(0, 0, SCREEN_W, SCREEN_H);
    } else {
        const int w = (SCREEN_H * 4) / 3; // 362
        out = irect_create((SCREEN_W - w) / 2, 0, w, SCREEN_H);
    }
    // Screen shakes move the picture by native pixels.
    out.x += (ctx->target_move_x * out.w) / NATIVE_W;
    out.y += (ctx->target_move_y * out.h) / NATIVE_H;
    return out;
}

static void take_screenshot(psp_context *ctx) {
    const irect r = irect_create(0, 0, NATIVE_W, NATIVE_H);
    uint32_t *colors = omf_malloc(NATIVE_W * NATIVE_H * sizeof(uint32_t));
    unsigned char *buffer = omf_malloc(NATIVE_W * NATIVE_H * 3);
    soft_compositor_resolve(&ctx->compositor, colors, NATIVE_W, ctx->framebuffer_options);
    for(int i = 0; i < NATIVE_W * NATIVE_H; i++) {
        buffer[i * 3 + 0] = colors[i] & 0xFF;
        buffer[i * 3 + 1] = (colors[i] >> 8) & 0xFF;
        buffer[i * 3 + 2] = (colors[i] >> 16) & 0xFF;
    }
    ctx->screenshot_cb(&r, buffer, false);
    omf_free(buffer);
    omf_free(colors);
}

static void log_stats(psp_context *ctx) {
    if(++ctx->stats_frames < STATS_FRAMES) {
        return;
    }
    const unsigned n = ctx->stats_frames;
    log_info("PSP renderer, average per frame: sprites %u us, colours %u us, GE %u us, waiting for screen %u us",
             ctx->stats_draw_us / n, ctx->stats_resolve_us / n, ctx->stats_gpu_us / n, ctx->stats_wait_us / n);
    log_info("PSP renderer, sprites per frame: fast %u (%u px, %u us), effects %u (%u px, %u us), "
             "shadow %u (%u px, %u us), skipped %u; rows with effects %u",
             ctx->stats_path_draws[SOFT_DRAW_FAST] / n, ctx->stats_path_pixels[SOFT_DRAW_FAST] / n,
             ctx->stats_path_us[SOFT_DRAW_FAST] / n, ctx->stats_path_draws[SOFT_DRAW_EFFECTS] / n,
             ctx->stats_path_pixels[SOFT_DRAW_EFFECTS] / n, ctx->stats_path_us[SOFT_DRAW_EFFECTS] / n,
             ctx->stats_path_draws[SOFT_DRAW_SHADOW] / n, ctx->stats_path_pixels[SOFT_DRAW_SHADOW] / n,
             ctx->stats_path_us[SOFT_DRAW_SHADOW] / n, ctx->stats_path_draws[SOFT_DRAW_SKIPPED] / n,
             ctx->stats_fx_rows / n);
    ctx->stats_frames = 0;
    ctx->stats_draw_us = 0;
    ctx->stats_resolve_us = 0;
    ctx->stats_gpu_us = 0;
    ctx->stats_wait_us = 0;
    memset(ctx->stats_path_draws, 0, sizeof(ctx->stats_path_draws));
    memset(ctx->stats_path_pixels, 0, sizeof(ctx->stats_path_pixels));
    memset(ctx->stats_path_us, 0, sizeof(ctx->stats_path_us));
    ctx->stats_fx_rows = 0;
}

static void render_finish(void *userdata) {
    psp_context *ctx = userdata;
    const unsigned t0 = sceKernelGetSystemTimeLow();
    flush_palette(ctx);
    flush_remaps(ctx);

    // The previous frame's GE work finished in sceGuSync below, so the buffers are free to overwrite.
    // The GE reads main memory directly, not through the CPU cache, so each buffer is written out after.
    for(int y = 0; y < NATIVE_H; y++) {
        ctx->stats_fx_rows += ctx->compositor.row_fx[y];
    }
    const bool indexed =
        soft_compositor_resolve_indexed(&ctx->compositor, frame_indexes, TEX_STRIDE, ctx->framebuffer_options);
    if(indexed) {
        memcpy(frame_palette, ctx->compositor.colors, sizeof(frame_palette));
        sceKernelDcacheWritebackRange(frame_indexes, TEX_STRIDE * NATIVE_H);
        sceKernelDcacheWritebackRange(frame_palette, sizeof(frame_palette));
    } else {
        soft_compositor_resolve(&ctx->compositor, frame_colors, TEX_STRIDE, ctx->framebuffer_options);
        sceKernelDcacheWritebackRange(frame_colors, TEX_STRIDE * NATIVE_H * sizeof(uint32_t));
    }
    if(ctx->screenshot_cb) {
        take_screenshot(ctx);
        ctx->screenshot_cb = NULL;
    }
    const unsigned t1 = sceKernelGetSystemTimeLow();

    const irect out = get_output_rect(ctx);
    const int filter = (ctx->mode.scaling_mode == 1) ? GU_LINEAR : GU_NEAREST;

    sceGuStart(GU_DIRECT, display_list);
    sceGuClearColor(0xFF000000);
    sceGuClear(GU_COLOR_BUFFER_BIT);
    if(indexed) {
        sceGuClutMode(GU_PSM_8888, 0, 0xFF, 0);
        sceGuClutLoad(256 / 8, frame_palette);
        sceGuTexMode(GU_PSM_T8, 0, 0, 0);
        sceGuTexImage(0, TEX_W, TEX_H, TEX_STRIDE, frame_indexes);
    } else {
        sceGuTexMode(GU_PSM_8888, 0, 0, 0);
        sceGuTexImage(0, TEX_W, TEX_H, TEX_STRIDE, frame_colors);
    }
    sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGB);
    sceGuTexFilter(filter, filter);
    sceGuTexWrap(GU_CLAMP, GU_CLAMP);
    sceGuTexFlush();

    for(int sx = 0; sx < NATIVE_W; sx += STRIP_W) {
        const int sx1 = (sx + STRIP_W < NATIVE_W) ? sx + STRIP_W : NATIVE_W;
        psp_vertex *v = sceGuGetMemory(2 * sizeof(psp_vertex));
        v[0].u = sx;
        v[0].v = 0;
        v[0].x = out.x + (sx * out.w) / NATIVE_W;
        v[0].y = out.y;
        v[0].z = 0;
        v[1].u = sx1;
        v[1].v = NATIVE_H;
        v[1].x = out.x + (sx1 * out.w) / NATIVE_W;
        v[1].y = out.y + out.h;
        v[1].z = 0;
        sceGuDrawArray(GU_SPRITES, GU_TEXTURE_16BIT | GU_VERTEX_16BIT | GU_TRANSFORM_2D, 2, NULL, v);
    }

    sceGuFinish();
    sceGuSync(GU_SYNC_FINISH, GU_SYNC_WHAT_DONE);
    const unsigned t2 = sceKernelGetSystemTimeLow();
    // The PSP screen runs at 60 Hz; show each frame at the next refresh to avoid tearing.
    sceDisplayWaitVblankStart();
    sceGuSwapBuffers();
    const unsigned t3 = sceKernelGetSystemTimeLow();

    ctx->stats_resolve_us += t1 - t0;
    ctx->stats_gpu_us += t2 - t1;
    ctx->stats_wait_us += t3 - t2;
    log_stats(ctx);
}

static void render_area_prepare(void *userdata, const irect *area) {
    psp_context *ctx = userdata;
    ctx->area = *area;
    flush_remaps(ctx);
}

static void render_area_finish(void *userdata, surface *dst) {
    psp_context *ctx = userdata;
    // Sprites were composited as they arrived, so the area is ready to read.
    soft_compositor_read_area(&ctx->compositor, &ctx->area, dst);
}

static void capture_screen(void *userdata, video_screenshot_signal screenshot_cb) {
    psp_context *ctx = userdata;
    ctx->screenshot_cb = screenshot_cb;
}

static void signal_scene_change(void *userdata) {
}

static void signal_draw_atlas(void *userdata, bool toggle) {
}

static void renderer_create(renderer *psp_renderer) {
    psp_renderer->ctx = omf_calloc(1, sizeof(psp_context));
}

static void renderer_destroy(renderer *psp_renderer) {
    omf_free(psp_renderer->ctx);
}

void psp_renderer_set_callbacks(renderer *psp_renderer) {
    psp_renderer->get_availability = get_availability;
    psp_renderer->get_description = get_description;
    psp_renderer->get_name = get_name;

    psp_renderer->create = renderer_create;
    psp_renderer->destroy = renderer_destroy;

    psp_renderer->setup_context = setup_context;
    psp_renderer->reset_context_with = reset_context_with;
    psp_renderer->close_context = close_context;

    psp_renderer->draw_surface = draw_surface;
    psp_renderer->move_target = move_target;
    psp_renderer->render_prepare = render_prepare;
    psp_renderer->render_finish = render_finish;
    psp_renderer->render_area_prepare = render_area_prepare;
    psp_renderer->render_area_finish = render_area_finish;

    psp_renderer->capture_screen = capture_screen;
    psp_renderer->signal_scene_change = signal_scene_change;
    psp_renderer->signal_draw_atlas = signal_draw_atlas;
}
