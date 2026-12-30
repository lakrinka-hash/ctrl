/**
 * @file fonts.h
 * @brief Hardware-agnostic bitmap font component (mono 1-bpp + proportional 1-bpp / 4-bpp)
 *
 * Pure C with zero platform or display dependencies.
 * Supports:
 *  - FONT_FMT_MONO_COL_1BPP: column-major fixed-width 1-bpp (compatible with legacy mono_fonts)
 *  - FONT_FMT_GLYPH_1BPP:    row-major byte-aligned 1-bpp proportional glyphs (MSB first)
 *  - FONT_FMT_GLYPH_4BPP:    row-major byte-aligned 4-bpp anti-aliased glyphs (0..15, high nibble first)
 *
 * Screen coordinate convention for proportional glyphs (y grows downward):
 *  - draw_x = cursor_x + glyph->x_offset
 *  - draw_y = baseline_y + glyph->y_offset  (negative y_offset sits above baseline)
 *  - cursor_x += glyph->x_advance
 */

#ifndef FONTS_H_
#define FONTS_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    FONT_FMT_MONO_COL_1BPP = 0, ///< Column-major fixed-width 1-bpp (e.g. SSD1306 / 5x7 / 8x8)
    FONT_FMT_GLYPH_1BPP    = 1, ///< Row-major proportional 1-bpp glyphs with offsets
    FONT_FMT_GLYPH_4BPP    = 2, ///< Row-major proportional 4-bpp anti-aliased glyphs (0..15)
} font_format_t;

/**
 * @struct font_mono_t
 * @brief Descriptor for fixed-width column-major 1-bpp font (legacy mono_fonts compatible)
 */
typedef struct {
    const uint8_t *data;    ///< Pointer to column-major bitmap data
    uint8_t width;          ///< Glyph cell width in pixels (columns per glyph)
    uint8_t height;         ///< Glyph cell height in pixels (bits per column, up to 8 per byte)
    uint8_t first_char;     ///< Minimum ASCII code in table
    uint8_t last_char;      ///< Maximum ASCII code in table
} font_mono_t;

/**
 * @struct font_glyph_t
 * @brief Metrics and bitmap offset for a single proportional glyph
 */
typedef struct {
    uint32_t bitmap_offset; ///< Byte offset in font_glyph_set_t::bitmap
    uint8_t  width;         ///< Tight bitmap width in pixels (0 for space)
    uint8_t  height;        ///< Tight bitmap height in pixels (0 for space)
    int8_t   x_offset;      ///< Horizontal offset from cursor x to bitmap left edge
    int8_t   y_offset;      ///< Vertical offset from baseline y (negative = above baseline)
    uint8_t  x_advance;     ///< Horizontal advance to next glyph in pixels
} font_glyph_t;

/**
 * @struct font_range_t
 * @brief Contiguous sorted range of Unicode codepoints mapped into glyphs[]
 */
typedef struct {
    uint32_t first_cp;      ///< First Unicode codepoint (inclusive)
    uint32_t last_cp;       ///< Last Unicode codepoint (inclusive)
    uint16_t glyph_index;   ///< Starting index inside font_glyph_set_t::glyphs
} font_range_t;

/**
 * @struct font_glyph_set_t
 * @brief Descriptor for proportional glyph font (1-bpp or 4-bpp)
 */
typedef struct {
    const uint8_t      *bitmap;       ///< Packed row-major bitmap buffer
    const font_glyph_t *glyphs;       ///< Flat glyph descriptor array
    const font_range_t *ranges;       ///< Sorted Unicode codepoint ranges
    uint16_t            range_count;  ///< Number of entries in ranges[]
    uint8_t             line_height;  ///< Recommended line step in pixels
    int8_t              ascent;       ///< Distance from top of line box to baseline (px)
    int8_t              descent;      ///< Distance from baseline to bottom of line box (px, positive)
} font_glyph_set_t;

/**
 * @struct font_t
 * @brief Unified font descriptor passed to any renderer
 */
typedef struct {
    font_format_t format;
    union {
        font_mono_t      mono;        ///< Valid when format == FONT_FMT_MONO_COL_1BPP
        font_glyph_set_t prop;        ///< Valid when format == FONT_FMT_GLYPH_1BPP / FONT_FMT_GLYPH_4BPP
    };
} font_t;

/* --- Built-in fonts --- */
extern const font_mono_t font_mono_8x8uk;        ///< Legacy descriptor (same data as font_8x8uk)
extern const font_t      font_5x7;               ///< 5x7 column-major 1-bpp ASCII
extern const font_t      font_8x8uk;             ///< 8x8 column-major 1-bpp ASCII
extern const font_t      font_dejavu_sans_16_4bpp;      ///< 16 px proportional 4-bpp (ASCII + Cyrillic + °±№)
extern const font_t      font_dejavu_sans_bold_24_4bpp; ///< 24 px bold proportional 4-bpp (ASCII + °±№)

/* --- Utilities --- */

/**
 * @brief Decode one UTF-8 codepoint from `*p` and advance `*p`.
 *        Returns 0 and writes 0 when `*p` points to NUL terminator.
 *        Invalid sequences advance by 1 byte and return '?'.
 */
size_t font_decode_utf8(const char **p, uint32_t *out_cp);

/**
 * @brief Find glyph descriptor for Unicode codepoint in a proportional font set.
 *        Returns NULL if codepoint is not present.
 */
const font_glyph_t *font_find_glyph(const font_glyph_set_t *set, uint32_t cp);

/**
 * @brief Return recommended vertical line height in pixels (scale=1).
 */
uint8_t font_get_line_height(const font_t *font);

/**
 * @brief Return distance from line top to baseline in pixels (scale=1).
 */
int16_t font_get_ascent(const font_t *font);

#ifdef __cplusplus
}
#endif

#endif /* FONTS_H_ */
