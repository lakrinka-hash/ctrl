/**
 * @file gfx_console.h
 * @brief Lightweight scrolling text console on top of gfx_t (for boot & status logs)
 */

#ifndef GFX_CONSOLE_H
#define GFX_CONSOLE_H

#include <stdint.h>

#include "esp_err.h"
#include "gfx.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    gfx_t *gfx;
    uint16_t fg;
    uint16_t bg;
    uint8_t scale;
    uint16_t cell_w;
    uint16_t cell_h;
    uint16_t cols;
    uint16_t rows;
    uint16_t cur_row;
} gfx_console_t;

/**
 * @brief Initialize console using gfx->fb[gfx->active_fb] and clear screen to bg
 */
esp_err_t gfx_console_init(gfx_console_t *con, gfx_t *gfx, uint16_t fg, uint16_t bg, uint8_t scale);

/**
 * @brief Clear console screen and reset cursor to top row
 */
esp_err_t gfx_console_clear(gfx_console_t *con);

/**
 * @brief Print a formatted line in the given RGB565 color, wrapping and scrolling as needed
 */
esp_err_t gfx_console_write_line(gfx_console_t *con, uint16_t color, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

/**
 * @brief Print a formatted line in the console's default foreground color
 */
esp_err_t gfx_console_printf(gfx_console_t *con, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

#ifdef __cplusplus
}
#endif

#endif // GFX_CONSOLE_H
