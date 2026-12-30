/**
 * @file main.c
 * @brief System orchestrator — brings up display first, then logs peripheral boot to LCD and UART
 */

#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

#include "board.h"
#include "fonts.h"
#include "gfx.h"
#include "gfx_console.h"
#include "ili9341_drv.h"
#include "rtc_ds1307.h"
#include "sdcard.h"

static const char *TAG = "app_main";

static board_t s_board;
static sdcard_t s_sd1;
static rtc_ds1307_t s_rtc;
static ili9341_t s_lcd;
static gfx_t s_gfx;
static gfx_console_t s_con;
static bool s_con_ready = false;

/* Adapter callbacks binding display-agnostic gfx layer to ILI9341 driver */
static esp_err_t lcd_flush_cb(void *ctx,
                              uint16_t x0, uint16_t y0,
                              uint16_t x1, uint16_t y1,
                              const uint16_t *pixels,
                              size_t pixel_count)
{
    return ili9341_sendFrameAsync((ili9341_t *)ctx, x0, y0, x1, y1, pixels, pixel_count);
}

static esp_err_t lcd_wait_cb(void *ctx)
{
    return ili9341_waitFrameDone((ili9341_t *)ctx);
}

static esp_err_t init_display(void)
{
    if (!s_board.lcd_bus) {
        return ESP_ERR_INVALID_STATE;
    }

    board_lcd_set_backlight(true);
    board_fill_lcd_cfg(&s_board, &s_lcd);

    esp_err_t ret = ili9341_init(&s_lcd);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "LCD init failed: %s", esp_err_to_name(ret));
        return ret;
    }

    uint8_t rddpm = 0, rddmad = 0, rddcol = 0, rddsdr = 0;
    ili9341_read_reg(&s_lcd, ILI9341_READ_POWER_MODE,      &rddpm,  1);
    ili9341_read_reg(&s_lcd, ILI9341_READ_MADCTL,          &rddmad, 1);
    ili9341_read_reg(&s_lcd, ILI9341_READ_PIXEL_FORMAT,    &rddcol, 1);
    ili9341_read_reg(&s_lcd, ILI9341_READ_SELF_DIAGNOSTIC, &rddsdr, 1);
    ili9341_log_diag(&s_lcd);

    ret = ili9341_set_spi_freq(&s_lcd, BOARD_LCD_WORK_FREQ_HZ, false);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to switch LCD to %u Hz: %s",
                 (unsigned)BOARD_LCD_WORK_FREQ_HZ, esp_err_to_name(ret));
        return ret;
    }

    s_gfx = (gfx_t) {
        .width = s_lcd.width,
        .height = s_lcd.height,
        .flush_cb = lcd_flush_cb,
        .wait_cb = lcd_wait_cb,
        .user_ctx = &s_lcd,
    };
    ret = gfx_init(&s_gfx);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "GFX init failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ret = gfx_console_init(&s_con, &s_gfx, RGB565_SILVER, RGB565_BLACK, 1);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "GFX console init failed: %s", esp_err_to_name(ret));
        return ret;
    }
    s_con_ready = true;

    gfx_console_write_line(&s_con, RGB565_CYAN, "CTRL_PROJECT  ESP32-S3");
    gfx_console_write_line(&s_con, RGB565_GRAY, "----------------------------------------");
    gfx_console_write_line(&s_con,
                           (s_board.sdcard_bus && s_board.lcd_bus && s_board.i2c_bus)
                               ? RGB565_GREEN : RGB565_YELLOW,
                           "[%s] Buses: SPI2=%s SPI3=%s I2C=%s",
                           (s_board.sdcard_bus && s_board.lcd_bus && s_board.i2c_bus) ? "OK" : "!!",
                           s_board.sdcard_bus ? "OK" : "NO",
                           s_board.lcd_bus    ? "OK" : "NO",
                           s_board.i2c_bus    ? "OK" : "NO");
    gfx_console_write_line(&s_con, RGB565_GREEN,
                           "[OK] LCD ILI9341 %ux%u @ %u MHz",
                           s_lcd.width, s_lcd.height,
                           (unsigned)(BOARD_LCD_WORK_FREQ_HZ / 1000000U));
    gfx_console_write_line(&s_con, RGB565_GREEN,
                           "[OK] LCD diag: %02X/%02X/%02X/%02X",
                           rddpm, rddmad, rddcol, rddsdr);
    gfx_console_write_line(&s_con, RGB565_SILVER,
                           "[OK] DRAM=%uK  PSRAM=%uK",
                           (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024U),
                           (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024U));
    return ESP_OK;
}

static void init_storage(void)
{
    if (board_fill_sd_cfg(&s_board, 1, &s_sd1) == ESP_OK && sdcard_mount(&s_sd1) == ESP_OK) {
        if (s_con_ready && s_sd1.card) {
            unsigned mb = (unsigned)(((uint64_t)s_sd1.card->csd.capacity *
                                      s_sd1.card->csd.sector_size) / (1024U * 1024U));
            gfx_console_write_line(&s_con, RGB565_GREEN,
                                   "[OK] SD1: %s %uMB @ %uMHz",
                                   s_sd1.card->cid.name, mb,
                                   (unsigned)(s_sd1.card->real_freq_khz / 1000U));
        }
        sdcard_print_info(&s_sd1);
        sdcard_unmount(&s_sd1);
    } else if (s_con_ready) {
        gfx_console_write_line(&s_con, RGB565_RED, "[ER] SD1: mount failed");
    }

    if (s_con_ready) {
        gfx_console_write_line(&s_con, RGB565_GRAY, "[--] SD2: disabled (empty)");
    }
}

static void init_rtc(void)
{
    if (!s_board.i2c_bus) {
        if (s_con_ready) {
            gfx_console_write_line(&s_con, RGB565_RED, "[ER] I2C bus unavailable");
        }
        return;
    }

    uint8_t addrs[8] = { 0 };
    int found = board_i2c_scan(s_board.i2c_bus, addrs, sizeof(addrs));
    if (s_con_ready) {
        if (found > 0) {
            char list[48] = { 0 };
            size_t pos = 0;
            int show = (found > (int)sizeof(addrs)) ? (int)sizeof(addrs) : found;
            for (int i = 0; i < show && pos + 6 < sizeof(list); ++i) {
                pos += (size_t)snprintf(list + pos, sizeof(list) - pos,
                                        "%s0x%02X", (i == 0) ? "" : " ", addrs[i]);
            }
            gfx_console_write_line(&s_con, RGB565_GREEN, "[OK] I2C (%d): %s", found, list);
        } else {
            gfx_console_write_line(&s_con, RGB565_YELLOW, "[WN] I2C: no devices found");
        }
    }

    s_rtc = (rtc_ds1307_t) {
        .bus = s_board.i2c_bus,
        .addr = RTC_DS1307_DEFAULT_ADDR,
        .scl_speed_hz = 100000,
    };
    if (rtc_ds1307_init(&s_rtc) == ESP_OK) {
        rtc_ds1307_time_t now;
        if (rtc_ds1307_read(&s_rtc, &now) == ESP_OK) {
            rtc_ds1307_log(&now);
            if (s_con_ready) {
                gfx_console_write_line(&s_con,
                                       now.running ? RGB565_GREEN : RGB565_YELLOW,
                                       "[%s] RTC: %04u-%02u-%02u %02u:%02u:%02u%s",
                                       now.running ? "OK" : "WN",
                                       now.year, now.month, now.day,
                                       now.hour, now.min, now.sec,
                                       now.running ? "" : " HALT");
            }
        } else if (s_con_ready) {
            gfx_console_write_line(&s_con, RGB565_RED, "[ER] RTC DS1307: read failed");
        }
    } else if (s_con_ready) {
        gfx_console_write_line(&s_con, RGB565_YELLOW, "[WN] RTC DS1307: not found");
    }
}

static void draw_font_demo(void)
{
    if (!s_con_ready) {
        return;
    }

    const uint16_t demo_y = 128; // Even row -> 64-byte aligned on 240 px width
    const uint16_t demo_h = (uint16_t)(s_gfx.height - demo_y);
    const uint16_t panel_bg = 0x10A2; // Dark slate blue-gray to highlight 4-bpp edges

    esp_err_t err = gfx_wait_done(&s_gfx);
    if (err != ESP_OK) {
        return;
    }

    uint16_t *buf = gfx_get_draw_buf(&s_gfx);
    gfx_fill_rect(&s_gfx, buf, 4, demo_y + 2, s_gfx.width - 8, demo_h - 6, panel_bg);

    // 1. Legacy 1-bpp 8x8uk mono font
    gfx_draw_text_font(&s_gfx, buf, &font_5x7, 10, demo_y + 10, "1bpp 8x8uk:", RGB565_GRAY, panel_bg, 1);
    gfx_draw_text_font(&s_gfx, buf, &font_8x8uk, 10, demo_y + 22, "0123 ABC gjpq", RGB565_YELLOW, panel_bg, 1);

    // 2. Proportional 4-bpp font (ASCII + Cyrillic)
    const int base1 = demo_y + 66;
    gfx_draw_text_font(&s_gfx, buf, &font_5x7, 10, demo_y + 38, "4bpp 16px:", RGB565_GRAY, panel_bg, 1);
    gfx_draw_text_baseline(&s_gfx, buf, &font_dejavu_sans_16_4bpp,
                           10, base1, "Agjpqy°± Привет!", RGB565_WHITE, RGB565_WHITE, 1);

    // 3. Cyrillic descenders (Д, д, р, у)
    const int base2 = demo_y + 92;
    gfx_draw_text_baseline(&s_gfx, buf, &font_dejavu_sans_16_4bpp,
                           10, base2, "Дд ручф Щщ №7", RGB565_CYAN, RGB565_CYAN, 1);

    // 4. Mixed font sizes aligned to the exact same baseline (24px bold + 16px regular)
    const int base3 = demo_y + 130;
    gfx_draw_text_font(&s_gfx, buf, &font_5x7, 10, demo_y + 100, "Mixed 24+16:", RGB565_GRAY, panel_bg, 1);
    int next_x = gfx_draw_text_baseline(&s_gfx, buf, &font_dejavu_sans_bold_24_4bpp,
                                        10, base3, "23.5°C", RGB565_WHITE, RGB565_WHITE, 1);
    gfx_draw_text_baseline(&s_gfx, buf, &font_dejavu_sans_16_4bpp,
                           next_x + 6, base3, "±0.2 OK", RGB565_GREEN, RGB565_GREEN, 1);

    // 5. Transparent 4-bpp alpha blending over a colored bar
    gfx_fill_rect(&s_gfx, buf, 10, demo_y + 148, s_gfx.width - 20, 28, 0x028C);
    const char *label = "Сглаживание 4-bpp";
    int lw = gfx_measure_text(&font_dejavu_sans_16_4bpp, label, 1);
    int lx = (s_gfx.width - lw) / 2;
    gfx_draw_text_font(&s_gfx, buf, &font_dejavu_sans_16_4bpp,
                       lx, demo_y + 153, label, RGB565_YELLOW, RGB565_YELLOW, 1);

    err = gfx_flush_rows(&s_gfx, buf, demo_y, demo_h);
    if (err == ESP_OK) {
        (void)gfx_wait_done(&s_gfx);
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "Starting system initialization...");

    board_init(&s_board);
    init_display();
    init_storage();
    init_rtc();

    if (s_con_ready) {
        gfx_console_write_line(&s_con, RGB565_GRAY, "----------------------------------------");
        gfx_console_write_line(&s_con, RGB565_GREEN, "[OK] System ready.");
        draw_font_demo();
    }
    ESP_LOGI(TAG, "System initialization complete.");
}
