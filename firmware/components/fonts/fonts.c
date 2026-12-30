/**
 * @file fonts.c
 * @brief UTF-8 decoder and glyph lookup utilities for hardware-agnostic fonts component
 */

#include "fonts.h"

size_t font_decode_utf8(const char **p, uint32_t *out_cp)
{
    if (!p || !*p || **p == '\0') {
        if (out_cp) {
            *out_cp = 0;
        }
        return 0;
    }

    const uint8_t *s = (const uint8_t *)(*p);
    uint32_t cp = '?';
    size_t consumed = 1;

    if (s[0] < 0x80U) {
        cp = s[0];
        consumed = 1;
    } else if ((s[0] & 0xE0U) == 0xC0U && (s[1] & 0xC0U) == 0x80U) {
        uint32_t v = ((uint32_t)(s[0] & 0x1FU) << 6) | (uint32_t)(s[1] & 0x3FU);
        if (v >= 0x80U) {
            cp = v;
            consumed = 2;
        }
    } else if ((s[0] & 0xF0U) == 0xE0U &&
               (s[1] & 0xC0U) == 0x80U &&
               (s[2] & 0xC0U) == 0x80U) {
        uint32_t v = ((uint32_t)(s[0] & 0x0FU) << 12) |
                     ((uint32_t)(s[1] & 0x3FU) << 6) |
                     (uint32_t)(s[2] & 0x3FU);
        if (v >= 0x800U) {
            cp = v;
            consumed = 3;
        }
    } else if ((s[0] & 0xF8U) == 0xF0U &&
               (s[1] & 0xC0U) == 0x80U &&
               (s[2] & 0xC0U) == 0x80U &&
               (s[3] & 0xC0U) == 0x80U) {
        uint32_t v = ((uint32_t)(s[0] & 0x07U) << 18) |
                     ((uint32_t)(s[1] & 0x3FU) << 12) |
                     ((uint32_t)(s[2] & 0x3FU) << 6) |
                     (uint32_t)(s[3] & 0x3FU);
        if (v >= 0x10000U && v <= 0x10FFFFU) {
            cp = v;
            consumed = 4;
        }
    }

    *p += consumed;
    if (out_cp) {
        *out_cp = cp;
    }
    return consumed;
}

const font_glyph_t *font_find_glyph(const font_glyph_set_t *set, uint32_t cp)
{
    if (!set || !set->ranges || !set->glyphs || set->range_count == 0) {
        return NULL;
    }

    int lo = 0;
    int hi = (int)set->range_count - 1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        const font_range_t *r = &set->ranges[mid];
        if (cp < r->first_cp) {
            hi = mid - 1;
        } else if (cp > r->last_cp) {
            lo = mid + 1;
        } else {
            return &set->glyphs[r->glyph_index + (uint16_t)(cp - r->first_cp)];
        }
    }
    return NULL;
}

uint8_t font_get_line_height(const font_t *font)
{
    if (!font) {
        return 0;
    }
    if (font->format == FONT_FMT_MONO_COL_1BPP) {
        return (uint8_t)(font->mono.height + 2U);
    }
    return font->prop.line_height;
}

int16_t font_get_ascent(const font_t *font)
{
    if (!font) {
        return 0;
    }
    if (font->format == FONT_FMT_MONO_COL_1BPP) {
        return (int16_t)font->mono.height;
    }
    return (int16_t)font->prop.ascent;
}
