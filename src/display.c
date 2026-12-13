/*
 * FRANK OS
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * https://rh1.tech
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * Display layer — PicoCalc 320x320 SPI LCD.
 *
 * The rest of FRANK OS draws into a paletted framebuffer in SRAM exactly as
 * it did with HDMI.  Core 1 runs a refresh loop that walks the framebuffer,
 * skips rows whose contents have not changed since they were last sent,
 * converts the rest to RGB565 through the active palette and streams them
 * to the panel over SPI1.
 *
 *   Desktop mode     320x320, 4bpp (two pixels per byte, high nibble left)
 *   Fullscreen mode  320x240, 8bpp, shown on rows 40..279 with black bars
 */

#include "display.h"
#include "lcd.h"
#include "FreeRTOS.h"
#include "portable.h"
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "hardware/sync.h"
#include <string.h>
#include <stdio.h>

// Windows 95 16-color palette (RGB888)
static const uint32_t default_palette_rgb888[16] = {
    0x000000, // 0  Black
    0x000080, // 1  Blue (navy)
    0x008000, // 2  Green
    0x008080, // 3  Cyan (teal)
    0x800000, // 4  Red (maroon)
    0x800080, // 5  Magenta (purple)
    0x808000, // 6  Brown (olive)
    0xC0C0C0, // 7  Light Gray (silver)
    0x808080, // 8  Dark Gray
    0x0000FF, // 9  Light Blue
    0x00FF00, // 10 Light Green (lime)
    0x00FFFF, // 11 Light Cyan (aqua)
    0xFF0000, // 12 Light Red
    0xFF00FF, // 13 Light Magenta (fuchsia)
    0xFFFF00, // 14 Yellow
    0xFFFFFF, // 15 White
};

// 16-color palette in RGB565 (desktop mode)
static uint16_t cga_palette_rgb565[16];

// 256-color palette in RGB565 (320x240x256 mode)
static uint16_t palette_256_rgb565[256];

#include <stdalign.h>
static alignas(4) uint8_t framebuffer_a[FB_BYTES];

static uint8_t *draw_buffer = framebuffer_a;
uint8_t *display_show_buffer_ptr = framebuffer_a;

/* Public pointer for inline fast-path access (display.h) */
uint8_t *display_draw_buffer_ptr = framebuffer_a;

/* Runtime video mode state */
uint16_t display_width      = DISPLAY_WIDTH;
uint16_t display_height     = DISPLAY_HEIGHT;
uint16_t display_fb_stride  = FB_STRIDE;
uint8_t  display_bpp        = 4;
uint8_t  display_video_mode = VIDEO_MODE_640x480x16;
volatile uint8_t display_compositor_idle = 0;

/* ======================================================================
 * Core 1 refresh state
 * ====================================================================== */

#define PANEL_W        320
#define PANEL_H        320
#define FS_TOP         ((PANEL_H - 240) / 2)   /* first panel row of 320x240 */

static volatile uint32_t force_full = 1;   /* repaint every row next pass */
static volatile uint32_t frame_count = 0;  /* completed refresh passes    */
static volatile uint16_t current_row = 0;  /* panel row being sent        */
static uint32_t row_sig[PANEL_H];          /* last-sent signature per row */
static uint16_t line_buf[PANEL_W];

// Convert RGB888 to RGB565
static inline uint16_t rgb888_to_rgb565(uint32_t rgb888) {
    uint8_t r = (rgb888 >> 16) & 0xFF;
    uint8_t g = (rgb888 >> 8) & 0xFF;
    uint8_t b = rgb888 & 0xFF;
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | ((b & 0xF8) >> 3));
}

/* Initialize the default 256-color VGA palette.
 * Indices 0-15: CGA/EGA colors (same as 16-color mode).
 * Indices 16-231: 6x6x6 color cube.
 * Indices 232-255: grayscale ramp. */
static void init_default_256_palette(void) {
    // 0-15: standard CGA colors
    for (int i = 0; i < 16; i++)
        palette_256_rgb565[i] = rgb888_to_rgb565(default_palette_rgb888[i]);

    // 16-231: 6x6x6 color cube
    int idx = 16;
    for (int r = 0; r < 6; r++)
        for (int g = 0; g < 6; g++)
            for (int b = 0; b < 6; b++) {
                uint32_t rgb = ((r * 51) << 16) | ((g * 51) << 8) | (b * 51);
                palette_256_rgb565[idx++] = rgb888_to_rgb565(rgb);
            }

    // 232-255: grayscale ramp (8..238 in steps of 10)
    for (int i = 0; i < 24; i++) {
        uint8_t v = (uint8_t)(8 + i * 10);
        uint32_t rgb = ((uint32_t)v << 16) | ((uint32_t)v << 8) | v;
        palette_256_rgb565[idx++] = rgb888_to_rgb565(rgb);
    }
}

/* Cheap per-row signature (FNV-1a over 32-bit words).  A row is only sent
 * to the panel when its signature changes. */
static inline uint32_t __not_in_flash_func(row_signature)(const uint8_t *src, int bytes) {
    const uint32_t *w = (const uint32_t *)src;
    uint32_t h = 2166136261u;
    for (int i = 0; i < bytes / 4; i++) {
        h ^= w[i];
        h *= 16777619u;
    }
    return h;
}

static void __not_in_flash_func(convert_row_4bpp)(const uint8_t *src, uint16_t *dst) {
    const uint16_t *pal = cga_palette_rgb565;
    for (int i = 0; i < PANEL_W / 2; i++) {
        uint8_t b = src[i];
        dst[2 * i]     = pal[b >> 4];
        dst[2 * i + 1] = pal[b & 0x0F];
    }
}

static void __not_in_flash_func(convert_row_8bpp)(const uint8_t *src, uint16_t *dst) {
    const uint16_t *pal = palette_256_rgb565;
    for (int i = 0; i < PANEL_W; i++)
        dst[i] = pal[src[i]];
}

/* One refresh pass over the whole panel.  Consecutive changed rows are
 * sent in a single window to keep the command overhead low. */
static void __not_in_flash_func(refresh_pass)(void) {
    bool full = force_full != 0;
    if (full) force_full = 0;

    uint8_t bpp = display_bpp;
    int run_open = 0;

    for (int y = 0; y < PANEL_H; y++) {
        current_row = (uint16_t)y;
        const uint8_t *src = NULL;
        int bytes = 0;
        uint32_t sig;

        if (bpp == 8) {
            int sy = y - FS_TOP;
            if (sy >= 0 && sy < 240) {
                src = &framebuffer_a[sy * 320];
                bytes = 320;
                sig = row_signature(src, bytes) ^ 0x8B8B8B8Bu;
            } else {
                sig = 0x00B1AC00u;   /* black bar */
            }
        } else {
            src = &framebuffer_a[y * FB_STRIDE];
            bytes = FB_STRIDE;
            sig = row_signature(src, bytes);
        }

        if (!full && sig == row_sig[y]) {
            if (run_open) { lcd_end(); run_open = 0; }
            continue;
        }
        row_sig[y] = sig;

        if (bpp == 8) {
            if (src) convert_row_8bpp(src, line_buf);
            else     memset(line_buf, 0, sizeof(line_buf));
        } else {
            convert_row_4bpp(src, line_buf);
        }

        if (!run_open) {
            lcd_window(0, y, PANEL_W, PANEL_H - y);
            run_open = 1;
        }
        lcd_write_pixels(line_buf, PANEL_W);
    }
    if (run_open) lcd_end();
    current_row = PANEL_H;
    frame_count++;
}

static void __not_in_flash_func(core1_main)(void) {
    /* Let flash_block() pause this core during flash erase/program */
    multicore_lockout_victim_init();
    for (;;) {
        uint32_t start = time_us_32();
        refresh_pass();
        /* Cap at ~60 passes/s so idle frames do not hog the XIP/SRAM bus */
        uint32_t spent = time_us_32() - start;
        if (spent < 16000) busy_wait_us_32(16000 - spent);
    }
}

/* ======================================================================
 * Public API
 * ====================================================================== */

void display_init(void) {
    memset(framebuffer_a, 0, sizeof(framebuffer_a));
    display_draw_buffer_ptr = draw_buffer;

    for (int i = 0; i < 16; i++)
        cga_palette_rgb565[i] = rgb888_to_rgb565(default_palette_rgb888[i]);
    init_default_256_palette();

    display_width      = DISPLAY_WIDTH;
    display_height     = DISPLAY_HEIGHT;
    display_fb_stride  = FB_STRIDE;
    display_bpp        = 4;
    display_video_mode = VIDEO_MODE_640x480x16;

    lcd_init();
    lcd_fill(0, 0, PANEL_W, PANEL_H, 0x0000);
    force_full = 1;
}

static volatile bool core1_started;

/* Push the framebuffer to the LCD from the calling core.  Used by the
 * HardFault screen, which can fire before core 1 has been started. */
void display_refresh_sync(void) {
    if (core1_started) return;
    force_full = 1;
    refresh_pass();
}

void display_start_core1(void) {
    core1_started = true;
    multicore_reset_core1();
    multicore_launch_core1(core1_main);
}

void display_force_refresh(void) {
    force_full = 1;
}

/* Set the video_mode flag without actually switching hardware.
 * Used to make the compositor enter bypass BEFORE the real switch. */
void display_request_mode(uint8_t mode) {
    display_video_mode = mode;
}

int display_set_video_mode(uint8_t mode) {
    if (mode == display_video_mode) {
        /* If mode was pre-set by display_request_mode, force the switch */
        if (mode == VIDEO_MODE_320x240x256 && display_bpp != 8)
            goto do_switch;
        if (mode == VIDEO_MODE_640x480x16 && display_bpp != 4)
            goto do_switch;
        return 0;
    }
do_switch:

    switch (mode) {
    case VIDEO_MODE_640x480x16:
        memset(framebuffer_a, 0, sizeof(framebuffer_a));
        display_width      = DISPLAY_WIDTH;
        display_height     = DISPLAY_HEIGHT;
        display_fb_stride  = FB_STRIDE;
        display_bpp        = 4;
        display_video_mode = VIDEO_MODE_640x480x16;
        force_full = 1;
        return 0;

    case VIDEO_MODE_320x240x256:
        memset(framebuffer_a, 0, sizeof(framebuffer_a));
        display_width      = 320;
        display_height     = 240;
        display_fb_stride  = 320;
        display_bpp        = 8;
        display_video_mode = VIDEO_MODE_320x240x256;
        force_full = 1;
        return 0;

    default:
        return -1;
    }
}

uint8_t display_get_video_mode(void) {
    return display_video_mode;
}

void display_set_palette_entry(uint8_t index, uint32_t rgb888) {
    uint16_t c = rgb888_to_rgb565(rgb888);
    if (palette_256_rgb565[index] != c) {
        palette_256_rgb565[index] = c;
        if (display_bpp == 8) force_full = 1;
    }
}

// Set pixel in the draw buffer — mode-aware
void display_set_pixel(int x, int y, uint8_t color) {
    if (display_bpp == 8) {
        // 8bpp: 1 byte per pixel
        if ((unsigned)x >= display_width || (unsigned)y >= display_height) return;
        draw_buffer[y * display_fb_stride + x] = color;
    } else {
        // 4bpp: 2 pixels per byte (pair-encoded)
        if ((unsigned)x >= DISPLAY_WIDTH || (unsigned)y >= FB_HEIGHT) return;
        color &= 0x0F;
        uint8_t *p = &draw_buffer[y * FB_STRIDE + (x >> 1)];
        if (x & 1)
            *p = (*p & 0xF0) | color;         // right pixel = low nibble
        else
            *p = (*p & 0x0F) | (color << 4);  // left pixel = high nibble
    }
}

void display_clear(uint8_t color) {
    if (display_bpp == 8) {
        memset(draw_buffer, color, display_fb_stride * display_height);
    } else {
        uint8_t fill = (color << 4) | (color & 0x0F);
        memset(draw_buffer, fill, FB_STRIDE * FB_HEIGHT);
    }
}

void display_swap_buffers(void) {
    /* No-op: single-buffer mode — kept for sys_table backward compat */
}

/* "VSync" is the end of an LCD refresh pass on Core 1. */
void display_wait_vsync(void) {
    uint32_t f = frame_count;
    uint32_t start = time_us_32();
    while (frame_count == f && (time_us_32() - start) < 100000)
        __dmb();
}

uint16_t display_get_scanline(void) {
    return current_row;
}

void display_wait_scanline(int16_t y) {
    uint32_t start = time_us_32();
    while ((int16_t)current_row <= y && (time_us_32() - start) < 100000)
        __dmb();
}

void display_draw_test_pattern(void) {
    if (display_bpp == 8) {
        // 256-color bars (32 bars of 10 pixels each)
        for (int y = 0; y < (int)display_height; y++) {
            uint8_t *row = &draw_buffer[y * display_fb_stride];
            for (int x = 0; x < (int)display_width; x++) {
                row[x] = (uint8_t)(x * 256 / display_width);
            }
        }
    } else {
        // 16 vertical color bars, each 10 bytes wide (20 pixels)
        for (int y = 0; y < FB_HEIGHT; y++) {
            uint8_t *row = &draw_buffer[y * FB_STRIDE];
            for (int bar = 0; bar < 16; bar++) {
                uint8_t fill = (bar << 4) | bar;
                memset(&row[bar * 10], fill, 10);
            }
        }
    }
}

/*==========================================================================
 * Fast horizontal span fill (no bounds check — caller must clip)
 *=========================================================================*/
void display_hline_fast(int x0, int y, int w, uint8_t color) {
    if (w <= 0) return;

    if (display_bpp == 8) {
        /* 8bpp: one byte per pixel — simple memset */
        memset(&draw_buffer[y * display_fb_stride + x0], color, w);
        return;
    }

    /* 4bpp: pair-encoded nibbles */
    uint8_t *row = &draw_buffer[y * FB_STRIDE];
    int x_end = x0 + w;
    uint8_t fill = (color << 4) | color;

    if (x0 & 1) {
        uint8_t *p = &row[x0 >> 1];
        *p = (*p & 0xF0) | color;
        x0++;
    }

    if (x_end & 1) {
        x_end--;
        uint8_t *p = &row[x_end >> 1];
        *p = (*p & 0x0F) | (color << 4);
    }

    int byte0 = x0 >> 1;
    int byte1 = x_end >> 1;
    if (byte1 > byte0)
        memset(&row[byte0], fill, byte1 - byte0);
}

/*==========================================================================
 * Bounds-checked horizontal span — clips to screen, mode-aware
 *=========================================================================*/
void display_hline_safe(int x0, int y, int w, uint8_t color) {
    if (w <= 0) return;

    if (display_bpp == 8) {
        if (y < 0 || y >= (int)display_height) return;
        int x1 = x0 + w;
        if (x0 < 0) x0 = 0;
        if (x1 > (int)display_width) x1 = (int)display_width;
        if (x0 >= x1) return;
        memset(&draw_buffer[y * display_fb_stride + x0], color, x1 - x0);
    } else {
        if (y < 0 || y >= FB_HEIGHT) return;
        int x1 = x0 + w;
        if (x0 < 0) x0 = 0;
        if (x1 > DISPLAY_WIDTH) x1 = DISPLAY_WIDTH;
        if (x0 >= x1) return;
        display_hline_fast(x0, y, x1 - x0, color & 0x0F);
    }
}

/*==========================================================================
 * Fast 8-wide glyph blitter (4bpp mode only)
 *
 * Requires x to be even (true for any 8px font grid).  Writes 4 bytes
 * per font row using a 4-entry lookup table that maps each pair of font
 * bits to a framebuffer byte.
 *
 * Font bit ordering: bit 0 = leftmost pixel (matches gfx_char's
 * "bits & (1 << col)" convention).
 *
 * Pixel packing: high nibble = even-x (left), low nibble = odd-x (right).
 * So for a pair of pixels at positions (2k, 2k+1):
 *   byte = (left_color << 4) | right_color
 *
 * Bit pair (bit 2k, bit 2k+1) from the font byte:
 *   bit 2k   → left pixel  (even x) → high nibble
 *   bit 2k+1 → right pixel (odd x)  → low nibble
 *=========================================================================*/
void display_blit_glyph_8wide(int x, int y, const uint8_t *glyph,
                               int h, uint8_t fg, uint8_t bg) {
    if (display_bpp == 8) {
        /* 8bpp: write 8 bytes per font row, one byte per pixel */
        for (int r = 0; r < h; r++) {
            int py = y + r;
            if ((unsigned)py >= (unsigned)display_height) continue;
            uint8_t bits = glyph[r];
            uint8_t *dst = &draw_buffer[py * display_fb_stride + x];
            for (int col = 0; col < 8; col++)
                dst[col] = (bits & (1 << col)) ? fg : bg;
        }
        return;
    }

    /* 4bpp: pair-encoded LUT path */
    uint8_t lut[4];
    lut[0] = (bg << 4) | bg;
    lut[1] = (fg << 4) | bg;
    lut[2] = (bg << 4) | fg;
    lut[3] = (fg << 4) | fg;

    int byte_x = x >> 1;

    for (int r = 0; r < h; r++) {
        int py = y + r;
        if ((unsigned)py >= (unsigned)display_height) continue;
        uint8_t bits = glyph[r];
        uint8_t *dst = &draw_buffer[py * FB_STRIDE + byte_x];
        dst[0] = lut[(bits >> 0) & 3];
        dst[1] = lut[(bits >> 2) & 3];
        dst[2] = lut[(bits >> 4) & 3];
        dst[3] = lut[(bits >> 6) & 3];
    }
}
