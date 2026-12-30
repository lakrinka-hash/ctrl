/**
 * @file gfx_console.c
 * @brief Lightweight scrolling text console implementation on top of gfx_t
 */

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "gfx_console.h"
#include "fonts.h"

#define CONSOLE_LINE_BUF_SZ 128

static esp_err_t console_scroll_up(gfx_console_t *con, uint16_t *buf)
{
    gfx_t *gfx = con->gfx;
    size_t row_bytes = (size_t)gfx->width * sizeof(uint16_t);
    size_t shift_rows = con->cell_h;
    size_t keep_rows = (size_t)con->rows * con->cell_h - shift_rows;

    memmove(buf,
            buf + shift_rows * gfx->width,
            keep_rows * row_bytes);

    gfx_fill_rect(gfx, buf, 0, (int)keep_rows, gfx->width, (int)(gfx->height - keep_rows), con->bg);
    return ESP_OK;
}

static esp_err_t console_draw_wrapped_line(gfx_console_t *con, uint16_t color, const char *text)
{
    gfx_t *gfx = con->gfx;
    esp_err_t err = gfx_wait_done(gfx);
    if (err != ESP_OK) {
        return err;
    }

    uint16_t *buf = gfx_get_draw_buf(gfx);
    size_t len = strlen(text);
    size_t pos = 0;
    bool scrolled = false;

    do {
        if (con->cur_row >= con->rows) {
            console_scroll_up(con, buf);
            con->cur_row = (uint16_t)(con->rows - 1);
            scrolled = true;
        }

        uint16_t y = (uint16_t)(con->cur_row * con->cell_h);
        gfx_fill_rect(gfx, buf, 0, y, gfx->width, con->cell_h, con->bg);

        uint16_t col = 0;
        while (pos < len && col < con->cols) {
            char ch = text[pos++];
            if (ch == '\n') {
                break;
            }
            if (ch == '\r') {
                continue;
            }
            gfx_draw_char(gfx, buf, col * con->cell_w, y + 1, ch, color, con->bg, con->scale);
            col++;
        }

        if (!scrolled) {
            err = gfx_flush_rows(gfx, buf, y, con->cell_h);
            if (err == ESP_OK) {
                err = gfx_wait_done(gfx);
            }
        }
        con->cur_row++;
    } while (pos < len && err == ESP_OK);

    if (scrolled && err == ESP_OK) {
        err = gfx_flush_rows(gfx, buf, 0, gfx->height);
        if (err == ESP_OK) {
            err = gfx_wait_done(gfx);
        }
    }

    return err;
}

esp_err_t gfx_console_init(gfx_console_t *con, gfx_t *gfx, uint16_t fg, uint16_t bg, uint8_t scale)
{
    if (!con || !gfx || scale == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    con->gfx = gfx;
    con->fg = fg;
    con->bg = bg;
    con->scale = scale;
    con->cell_w = (uint16_t)((font_5x7.mono.width + 1U) * scale);
    // Keep cell_h even (10 px at scale=1) so every row strip stays 64-byte aligned at 240 px width
    con->cell_h = (uint16_t)((font_5x7.mono.height + 3U) * scale);
    con->cols = (uint16_t)(gfx->width / con->cell_w);
    con->rows = (uint16_t)(gfx->height / con->cell_h);
    con->cur_row = 0;

    return gfx_console_clear(con);
}

esp_err_t gfx_console_clear(gfx_console_t *con)
{
    if (!con || !con->gfx) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t err = gfx_wait_done(con->gfx);
    if (err != ESP_OK) {
        return err;
    }

    uint16_t *buf = gfx_get_draw_buf(con->gfx);
    gfx_fill_buf(con->gfx, buf, con->bg);
    con->cur_row = 0;

    err = gfx_flush_rows(con->gfx, buf, 0, con->gfx->height);
    if (err == ESP_OK) {
        err = gfx_wait_done(con->gfx);
    }
    return err;
}

esp_err_t gfx_console_write_line(gfx_console_t *con, uint16_t color, const char *fmt, ...)
{
    if (!con || !con->gfx || !fmt) {
        return ESP_ERR_INVALID_ARG;
    }

    char line[CONSOLE_LINE_BUF_SZ];
    va_list args;
    va_start(args, fmt);
    vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);

    return console_draw_wrapped_line(con, color, line);
}

esp_err_t gfx_console_printf(gfx_console_t *con, const char *fmt, ...)
{
    if (!con || !con->gfx || !fmt) {
        return ESP_ERR_INVALID_ARG;
    }

    char line[CONSOLE_LINE_BUF_SZ];
    va_list args;
    va_start(args, fmt);
    vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);

    return console_draw_wrapped_line(con, con->fg, line);
}
