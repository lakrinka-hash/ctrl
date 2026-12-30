/**
 * @file gfx.h
 * @brief Display-agnostic double-buffered RGB565 graphics layer
 */

#ifndef GFX_H
#define GFX_H

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "fonts.h"
#include "rgb565.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Callback invoked to push a pixel window to the display driver
 * @param ctx Opaque display driver pointer (gfx_t::user_ctx)
 * @param x0,y0,x1,y1 Inclusive destination window coordinates
 * @param pixels Big-endian RGB565 pixel array (contiguous for the window)
 * @param pixel_count Number of pixels in array
 * @return ESP_OK on success, error code otherwise
 */
typedef esp_err_t (*gfx_flush_cb_t)(void *ctx,
                                    uint16_t x0, uint16_t y0,
                                    uint16_t x1, uint16_t y1,
                                    const uint16_t *pixels,
                                    size_t pixel_count);

/**
 * @brief Optional callback to wait for an in-flight async flush to finish
 */
typedef esp_err_t (*gfx_wait_cb_t)(void *ctx);

typedef struct {
    // Public configuration (filled before gfx_init)
    uint16_t width;
    uint16_t height;
    gfx_flush_cb_t flush_cb;  ///< Required: display output callback
    gfx_wait_cb_t wait_cb;    ///< Optional: wait for previous async flush
    void *user_ctx;           ///< Passed unchanged to flush_cb / wait_cb

    // Private state
    uint16_t *fb[2];          ///< Cache-aligned PSRAM double framebuffers
    uint8_t active_fb;        ///< Index (0 or 1) of the current draw buffer
} gfx_t;

esp_err_t gfx_init(gfx_t *gfx);
void gfx_deinit(gfx_t *gfx);

/**
 * @brief Return the current writable framebuffer (big-endian RGB565)
 */
uint16_t *gfx_get_draw_buf(gfx_t *gfx);

/* --- Drawing primitives (operate on big-endian RGB565 framebuffer) --- */
void gfx_draw_pixel(const gfx_t *gfx, uint16_t *buf, int x, int y, uint16_t color);
void gfx_fill_rect(const gfx_t *gfx, uint16_t *buf, int x, int y, int w, int h, uint16_t color);
void gfx_fill_buf(const gfx_t *gfx, uint16_t *buf, uint16_t color);
void gfx_fill_color(gfx_t *gfx, uint16_t color);

/* --- Unified font rendering (supports 1-bpp mono, 1-bpp/4-bpp proportional, UTF-8) --- */

/**
 * @brief Measure single-line horizontal advance width of a UTF-8 string in pixels.
 */
int gfx_measure_text(const font_t *font, const char *text, uint8_t scale);

/**
 * @brief Draw a single Unicode codepoint relative to `baseline_y`.
 *        If `bg == fg`, background is transparent (4-bpp blends over existing framebuffer pixels).
 * @return Horizontal cursor advance in pixels.
 */
int gfx_draw_glyph(const gfx_t *gfx, uint16_t *buf,
                   const font_t *font,
                   int x, int baseline_y, uint32_t cp,
                   uint16_t fg, uint16_t bg, uint8_t scale);

/**
 * @brief Draw a UTF-8 string anchored at `baseline_y` (ideal for mixing font sizes on one line).
 *        Supports '\n' line breaks using font line_height.
 * @return Final cursor x position.
 */
int gfx_draw_text_baseline(const gfx_t *gfx, uint16_t *buf,
                           const font_t *font,
                           int x, int baseline_y, const char *text,
                           uint16_t fg, uint16_t bg, uint8_t scale);

/**
 * @brief Draw a UTF-8 string with `y` as the top edge of the line box.
 * @return Final cursor x position.
 */
int gfx_draw_text_font(const gfx_t *gfx, uint16_t *buf,
                       const font_t *font,
                       int x, int y, const char *text,
                       uint16_t fg, uint16_t bg, uint8_t scale);

/* --- Legacy 5x7 convenience helpers (delegate to &font_5x7) --- */
void gfx_draw_char(const gfx_t *gfx, uint16_t *buf,
                   int x, int y, char c,
                   uint16_t fg, uint16_t bg, uint8_t scale);

void gfx_draw_text(const gfx_t *gfx, uint16_t *buf,
                   int x, int y, const char *text,
                   uint16_t fg, uint16_t bg, uint8_t scale);

/* --- Presentation / flush --- */
esp_err_t gfx_present(gfx_t *gfx);
esp_err_t gfx_flush_rows(gfx_t *gfx, const uint16_t *buf, uint16_t y0, uint16_t row_count);
esp_err_t gfx_wait_done(gfx_t *gfx);

#ifdef __cplusplus
}
#endif

#endif // GFX_H
