/**
 * @file gfx.c
 * @brief Display-agnostic double-buffered RGB565 graphics layer implementation
 */

#include <stdbool.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"

#include "gfx.h"

#define GFX_DMA_ALIGNMENT 64

static const char *TAG = "gfx";

static uint16_t *gfx_alloc_psram(size_t buffer_size)
{
    void *ptr = heap_caps_aligned_alloc(GFX_DMA_ALIGNMENT, buffer_size,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
    if (!ptr) {
        // Fallback when PSRAM heap pool does not carry the MALLOC_CAP_DMA attribute
        ptr = heap_caps_aligned_alloc(GFX_DMA_ALIGNMENT, buffer_size,
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    return (uint16_t *)ptr;
}

esp_err_t gfx_init(gfx_t *gfx)
{
    if (!gfx || gfx->width == 0 || gfx->height == 0 || !gfx->flush_cb) {
        ESP_LOGE(TAG, "Invalid gfx configuration");
        return ESP_ERR_INVALID_ARG;
    }

    size_t buffer_size = (size_t)gfx->width * (size_t)gfx->height * sizeof(uint16_t);
    gfx->active_fb = 0;

    gfx->fb[0] = gfx_alloc_psram(buffer_size);
    if (!gfx->fb[0]) {
        ESP_LOGE(TAG, "Failed to allocate fb[0] (%u B in PSRAM)", (unsigned)buffer_size);
        return ESP_ERR_NO_MEM;
    }

    gfx->fb[1] = gfx_alloc_psram(buffer_size);
    if (!gfx->fb[1]) {
        ESP_LOGE(TAG, "Failed to allocate fb[1] (%u B in PSRAM)", (unsigned)buffer_size);
        heap_caps_free(gfx->fb[0]);
        gfx->fb[0] = NULL;
        return ESP_ERR_NO_MEM;
    }

    memset(gfx->fb[0], 0, buffer_size);
    memset(gfx->fb[1], 0, buffer_size);

    ESP_LOGI(TAG, "fb[0]=%p, fb[1]=%p (%ux%u, %u B each, align=%d)",
             gfx->fb[0], gfx->fb[1],
             gfx->width, gfx->height,
             (unsigned)buffer_size, GFX_DMA_ALIGNMENT);
    return ESP_OK;
}

void gfx_deinit(gfx_t *gfx)
{
    if (!gfx) {
        return;
    }
    gfx_wait_done(gfx);
    for (int i = 0; i < 2; ++i) {
        if (gfx->fb[i]) {
            heap_caps_free(gfx->fb[i]);
            gfx->fb[i] = NULL;
        }
    }
    gfx->active_fb = 0;
}

uint16_t *gfx_get_draw_buf(gfx_t *gfx)
{
    if (!gfx) {
        return NULL;
    }
    return gfx->fb[gfx->active_fb];
}

void gfx_draw_pixel(const gfx_t *gfx, uint16_t *buf, int x, int y, uint16_t color)
{
    if (!gfx || !buf || x < 0 || y < 0 || x >= gfx->width || y >= gfx->height) {
        return;
    }
    buf[(size_t)y * gfx->width + (size_t)x] = __builtin_bswap16(color);
}

void gfx_fill_rect(const gfx_t *gfx, uint16_t *buf, int x, int y, int w, int h, uint16_t color)
{
    if (!gfx || !buf || w <= 0 || h <= 0) {
        return;
    }

    int x0 = (x < 0) ? 0 : x;
    int y0 = (y < 0) ? 0 : y;
    int x1 = (x + w > gfx->width) ? gfx->width : x + w;
    int y1 = (y + h > gfx->height) ? gfx->height : y + h;
    if (x0 >= x1 || y0 >= y1) {
        return;
    }

    uint16_t be_color = __builtin_bswap16(color);
    for (int row = y0; row < y1; ++row) {
        uint16_t *dst = buf + (size_t)row * gfx->width + (size_t)x0;
        for (int col = x0; col < x1; ++col) {
            *dst++ = be_color;
        }
    }
}

void gfx_fill_buf(const gfx_t *gfx, uint16_t *buf, uint16_t color)
{
    if (!gfx || !buf) {
        return;
    }
    uint16_t be_color = __builtin_bswap16(color);
    size_t pixel_count = (size_t)gfx->width * (size_t)gfx->height;
    if ((pixel_count & 1U) == 0 && (((uintptr_t)buf & 3U) == 0)) {
        uint32_t pair = ((uint32_t)be_color << 16) | (uint32_t)be_color;
        uint32_t *p32 = (uint32_t *)buf;
        size_t count32 = pixel_count / 2;
        for (size_t i = 0; i < count32; ++i) {
            p32[i] = pair;
        }
    } else {
        for (size_t i = 0; i < pixel_count; ++i) {
            buf[i] = be_color;
        }
    }
}

void gfx_fill_color(gfx_t *gfx, uint16_t color)
{
    if (!gfx) {
        return;
    }
    gfx_fill_buf(gfx, gfx->fb[gfx->active_fb], color);
}

static inline uint16_t gfx_blend_rgb565_4bpp(uint16_t bg_le, uint16_t fg_le, uint8_t alpha4)
{
    uint32_t a = alpha4;
    uint32_t inv = 15U - a;

    uint32_t fg_r = (fg_le >> 11) & 0x1FU;
    uint32_t fg_g = (fg_le >> 5)  & 0x3FU;
    uint32_t fg_b =  fg_le        & 0x1FU;

    uint32_t bg_r = (bg_le >> 11) & 0x1FU;
    uint32_t bg_g = (bg_le >> 5)  & 0x3FU;
    uint32_t bg_b =  bg_le        & 0x1FU;

    uint32_t r = (fg_r * a + bg_r * inv + 7U) / 15U;
    uint32_t g = (fg_g * a + bg_g * inv + 7U) / 15U;
    uint32_t b = (fg_b * a + bg_b * inv + 7U) / 15U;

    return (uint16_t)((r << 11) | (g << 5) | b);
}

static inline void gfx_put_scaled_be(const gfx_t *gfx, uint16_t *buf,
                                     int px, int py, uint8_t scale, uint16_t be_color)
{
    if (scale == 1) {
        if (px >= 0 && py >= 0 && px < gfx->width && py < gfx->height) {
            buf[(size_t)py * gfx->width + (size_t)px] = be_color;
        }
        return;
    }

    int y0 = (py < 0) ? 0 : py;
    int x0 = (px < 0) ? 0 : px;
    int y1 = (py + scale > gfx->height) ? gfx->height : py + scale;
    int x1 = (px + scale > gfx->width) ? gfx->width : px + scale;
    for (int ry = y0; ry < y1; ++ry) {
        uint16_t *line = buf + (size_t)ry * gfx->width;
        for (int rx = x0; rx < x1; ++rx) {
            line[rx] = be_color;
        }
    }
}

static inline void gfx_blend_scaled_4bpp(const gfx_t *gfx, uint16_t *buf,
                                         int px, int py, uint8_t scale,
                                         uint16_t fg_le, uint16_t be_fg,
                                         uint16_t bg_le, uint16_t be_bg,
                                         bool opaque, uint8_t alpha4)
{
    if (alpha4 == 0) {
        if (opaque) {
            gfx_put_scaled_be(gfx, buf, px, py, scale, be_bg);
        }
        return;
    }
    if (alpha4 >= 15U) {
        gfx_put_scaled_be(gfx, buf, px, py, scale, be_fg);
        return;
    }

    if (opaque) {
        uint16_t blended = gfx_blend_rgb565_4bpp(bg_le, fg_le, alpha4);
        gfx_put_scaled_be(gfx, buf, px, py, scale, __builtin_bswap16(blended));
        return;
    }

    // Transparent mode: blend directly over existing framebuffer pixels
    int y0 = (py < 0) ? 0 : py;
    int x0 = (px < 0) ? 0 : px;
    int y1 = (py + scale > gfx->height) ? gfx->height : py + scale;
    int x1 = (px + scale > gfx->width) ? gfx->width : px + scale;
    for (int ry = y0; ry < y1; ++ry) {
        uint16_t *line = buf + (size_t)ry * gfx->width;
        for (int rx = x0; rx < x1; ++rx) {
            uint16_t dst_le = __builtin_bswap16(line[rx]);
            uint16_t blended = gfx_blend_rgb565_4bpp(dst_le, fg_le, alpha4);
            line[rx] = __builtin_bswap16(blended);
        }
    }
}

static int gfx_mono_step_x(const font_mono_t *mono)
{
    // 8x8 fonts carry built-in 1 px padding column; narrower fonts like 5x7 need +1 gap
    return (mono->width >= 8) ? (int)mono->width : (int)(mono->width + 1U);
}

int gfx_measure_text(const font_t *font, const char *text, uint8_t scale)
{
    if (!font || !text || scale == 0) {
        return 0;
    }

    int max_w = 0;
    int cur_w = 0;
    const char *p = text;
    uint32_t cp = 0;

    while (font_decode_utf8(&p, &cp) > 0) {
        if (cp == '\n') {
            if (cur_w > max_w) {
                max_w = cur_w;
            }
            cur_w = 0;
            continue;
        }
        if (cp == '\r') {
            continue;
        }
        if (font->format == FONT_FMT_MONO_COL_1BPP) {
            cur_w += gfx_mono_step_x(&font->mono) * scale;
        } else {
            const font_glyph_t *g = font_find_glyph(&font->prop, cp);
            if (!g) {
                g = font_find_glyph(&font->prop, '?');
            }
            if (g) {
                cur_w += (int)g->x_advance * scale;
            }
        }
    }

    return (cur_w > max_w) ? cur_w : max_w;
}

int gfx_draw_glyph(const gfx_t *gfx, uint16_t *buf,
                   const font_t *font,
                   int x, int baseline_y, uint32_t cp,
                   uint16_t fg, uint16_t bg, uint8_t scale)
{
    if (!gfx || !buf || !font || scale == 0) {
        return 0;
    }

    bool opaque = (bg != fg);
    uint16_t be_fg = __builtin_bswap16(fg);
    uint16_t be_bg = __builtin_bswap16(bg);

    if (font->format == FONT_FMT_MONO_COL_1BPP) {
        const font_mono_t *m = &font->mono;
        uint32_t ch = cp;
        if (ch < m->first_char || ch > m->last_char) {
            ch = '?';
        }
        if (ch < m->first_char || ch > m->last_char) {
            return gfx_mono_step_x(m) * scale;
        }

        size_t bytes_per_col = (size_t)((m->height + 7U) / 8U);
        const uint8_t *glyph = m->data + (size_t)(ch - m->first_char) * m->width * bytes_per_col;
        int top_y = baseline_y - (int)m->height * scale;

        for (int col = 0; col < m->width; ++col) {
            const uint8_t *col_data = glyph + (size_t)col * bytes_per_col;
            for (int row = 0; row < m->height; ++row) {
                uint8_t bits = col_data[row >> 3];
                bool set = (bits & (1U << (row & 7))) != 0;
                if (!set && !opaque) {
                    continue;
                }
                gfx_put_scaled_be(gfx, buf,
                                  x + col * scale,
                                  top_y + row * scale,
                                  scale,
                                  set ? be_fg : be_bg);
            }
        }
        return gfx_mono_step_x(m) * scale;
    }

    const font_glyph_set_t *set = &font->prop;
    const font_glyph_t *g = font_find_glyph(set, cp);
    if (!g) {
        g = font_find_glyph(set, '?');
        if (!g) {
            return 0;
        }
    }

    int draw_x = x + (int)g->x_offset * scale;
    int draw_y = baseline_y + (int)g->y_offset * scale;

    if (g->width == 0 || g->height == 0) {
        return (int)g->x_advance * scale;
    }

    const uint8_t *bm = set->bitmap + g->bitmap_offset;

    if (font->format == FONT_FMT_GLYPH_1BPP) {
        size_t stride = (size_t)((g->width + 7U) / 8U);
        for (int row = 0; row < g->height; ++row) {
            const uint8_t *row_ptr = bm + (size_t)row * stride;
            int py = draw_y + row * scale;
            for (int col = 0; col < g->width; ++col) {
                bool set_px = (row_ptr[col >> 3] & (0x80U >> (col & 7))) != 0;
                if (!set_px && !opaque) {
                    continue;
                }
                gfx_put_scaled_be(gfx, buf,
                                  draw_x + col * scale, py,
                                  scale,
                                  set_px ? be_fg : be_bg);
            }
        }
    } else if (font->format == FONT_FMT_GLYPH_4BPP) {
        size_t stride = (size_t)((g->width + 1U) / 2U);
        for (int row = 0; row < g->height; ++row) {
            const uint8_t *row_ptr = bm + (size_t)row * stride;
            int py = draw_y + row * scale;
            for (int col = 0; col < g->width; ++col) {
                uint8_t packed = row_ptr[col >> 1];
                uint8_t alpha4 = ((col & 1) == 0) ? (uint8_t)(packed >> 4) : (uint8_t)(packed & 0x0FU);
                gfx_blend_scaled_4bpp(gfx, buf,
                                      draw_x + col * scale, py,
                                      scale,
                                      fg, be_fg, bg, be_bg,
                                      opaque, alpha4);
            }
        }
    }

    return (int)g->x_advance * scale;
}

int gfx_draw_text_baseline(const gfx_t *gfx, uint16_t *buf,
                           const font_t *font,
                           int x, int baseline_y, const char *text,
                           uint16_t fg, uint16_t bg, uint8_t scale)
{
    if (!gfx || !buf || !font || !text || scale == 0) {
        return x;
    }

    int line_step = (int)font_get_line_height(font) * scale;
    int cx = x;
    int cy = baseline_y;
    const char *p = text;
    uint32_t cp = 0;

    while (font_decode_utf8(&p, &cp) > 0) {
        if (cp == '\n') {
            cx = x;
            cy += line_step;
        } else if (cp == '\r') {
            continue;
        } else {
            cx += gfx_draw_glyph(gfx, buf, font, cx, cy, cp, fg, bg, scale);
        }
    }
    return cx;
}

int gfx_draw_text_font(const gfx_t *gfx, uint16_t *buf,
                       const font_t *font,
                       int x, int y, const char *text,
                       uint16_t fg, uint16_t bg, uint8_t scale)
{
    if (!font) {
        return x;
    }
    int baseline_y = y + (int)font_get_ascent(font) * scale;
    return gfx_draw_text_baseline(gfx, buf, font, x, baseline_y, text, fg, bg, scale);
}

void gfx_draw_char(const gfx_t *gfx, uint16_t *buf,
                   int x, int y, char c,
                   uint16_t fg, uint16_t bg, uint8_t scale)
{
    if (!gfx || !buf || scale == 0) {
        return;
    }
    int baseline_y = y + (int)font_5x7.mono.height * scale;
    (void)gfx_draw_glyph(gfx, buf, &font_5x7, x, baseline_y, (uint8_t)c, fg, bg, scale);
}

void gfx_draw_text(const gfx_t *gfx, uint16_t *buf,
                   int x, int y, const char *text,
                   uint16_t fg, uint16_t bg, uint8_t scale)
{
    (void)gfx_draw_text_font(gfx, buf, &font_5x7, x, y, text, fg, bg, scale);
}

esp_err_t gfx_present(gfx_t *gfx)
{
    if (!gfx || !gfx->flush_cb || !gfx->fb[gfx->active_fb]) {
        return ESP_ERR_INVALID_ARG;
    }

    size_t pixel_count = (size_t)gfx->width * (size_t)gfx->height;
    esp_err_t err = gfx->flush_cb(gfx->user_ctx,
                                  0, 0,
                                  (uint16_t)(gfx->width - 1),
                                  (uint16_t)(gfx->height - 1),
                                  gfx->fb[gfx->active_fb],
                                  pixel_count);
    if (err == ESP_OK) {
        gfx->active_fb ^= 1U;
    }
    return err;
}

esp_err_t gfx_flush_rows(gfx_t *gfx, const uint16_t *buf, uint16_t y0, uint16_t row_count)
{
    if (!gfx || !gfx->flush_cb || !buf || row_count == 0 || y0 >= gfx->height) {
        return ESP_ERR_INVALID_ARG;
    }

    uint16_t actual_rows = row_count;
    if ((uint32_t)y0 + actual_rows > gfx->height) {
        actual_rows = (uint16_t)(gfx->height - y0);
    }

    const uint16_t *start = buf + (size_t)y0 * gfx->width;
    size_t pixel_count = (size_t)actual_rows * gfx->width;
    size_t byte_len = pixel_count * sizeof(uint16_t);

    // Fallback to full-frame flush if sub-strip pointer/size is not 64-byte cache-line aligned
    if ((((uintptr_t)start & (GFX_DMA_ALIGNMENT - 1U)) != 0) ||
        ((byte_len & (GFX_DMA_ALIGNMENT - 1U)) != 0)) {
        return gfx->flush_cb(gfx->user_ctx,
                             0, 0,
                             (uint16_t)(gfx->width - 1),
                             (uint16_t)(gfx->height - 1),
                             buf,
                             (size_t)gfx->width * gfx->height);
    }

    return gfx->flush_cb(gfx->user_ctx,
                         0, y0,
                         (uint16_t)(gfx->width - 1),
                         (uint16_t)(y0 + actual_rows - 1),
                         start,
                         pixel_count);
}

esp_err_t gfx_wait_done(gfx_t *gfx)
{
    if (!gfx || !gfx->wait_cb) {
        return ESP_OK;
    }
    return gfx->wait_cb(gfx->user_ctx);
}
