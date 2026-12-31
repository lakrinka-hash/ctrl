/**
 * @file main.c
 * @brief System orchestrator — brings up display first, then logs peripheral boot to LCD and UART
 */

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

#include "board.h"
#include "gfx.h"
#include "gfx_console.h"
#include "ili9341_drv.h"
#include "rtc_ds1307.h"
#include "sd_mirror.h"
#include "sdcard.h"

static const char *TAG = "app_main";

static board_t s_board;
static sd_mirror_t s_mirror;
static rtc_ds1307_t s_rtc;
static ili9341_t s_lcd;
static gfx_t s_gfx;
static gfx_console_t s_con;
static bool s_con_ready = false;

static const char *mirror_slot_name(int8_t slot)
{
    return (slot == 0) ? "SD1" : (slot == 1) ? "SD2" : "SD?";
}

static void format_short_path(const char *path, char *out, size_t out_sz)
{
    if (!out || out_sz == 0) {
        return;
    }
    if (!path || path[0] == '\0') {
        out[0] = '\0';
        return;
    }
    size_t len = strlen(path);
    if (len < out_sz) {
        memcpy(out, path, len + 1);
        return;
    }
    if (out_sz <= 4) {
        out[0] = '\0';
        return;
    }
    size_t tail = out_sz - 4;
    out[0] = '.';
    out[1] = '.';
    out[2] = '.';
    memcpy(out + 3, path + (len - tail), tail);
    out[out_sz - 1] = '\0';
}

/* Lock-safe progress callback: never call sd_mirror_*() from inside here. */
static void mirror_progress_cb(const sd_mirror_event_t *evt, void *ctx)
{
    (void)ctx;
    if (!evt) {
        return;
    }

    char short_path[24];
    switch (evt->type) {
        case SD_MIRROR_EVT_MISMATCH:
            ESP_LOGW(TAG, "Mirror mismatch: %s (seq=%" PRIu64 ") != %s (seq=%" PRIu64 ")",
                     mirror_slot_name(evt->src_slot), evt->src_seq,
                     mirror_slot_name(evt->dst_slot), evt->dst_seq);
            if (s_con_ready) {
                gfx_console_write_line(&s_con, RGB565_YELLOW,
                                       "[WN] MISMATCH %s(%" PRIu64 ") != %s(%" PRIu64 ")",
                                       mirror_slot_name(evt->src_slot), evt->src_seq,
                                       mirror_slot_name(evt->dst_slot), evt->dst_seq);
            }
            break;

        case SD_MIRROR_EVT_SYNC_START:
            ESP_LOGI(TAG, "Syncing %s -> %s (%u file(s))...",
                     mirror_slot_name(evt->src_slot),
                     mirror_slot_name(evt->dst_slot),
                     (unsigned)evt->total);
            if (s_con_ready) {
                gfx_console_write_line(&s_con, RGB565_CYAN,
                                       "[..] Sync %s -> %s (%u files)...",
                                       mirror_slot_name(evt->src_slot),
                                       mirror_slot_name(evt->dst_slot),
                                       (unsigned)evt->total);
            }
            break;

        case SD_MIRROR_EVT_SYNC_FILE:
            format_short_path(evt->path, short_path, sizeof(short_path));
            ESP_LOGI(TAG, "  [%u/%u] %s",
                     (unsigned)evt->current, (unsigned)evt->total,
                     evt->path ? evt->path : "");
            if (s_con_ready) {
                gfx_console_write_line(&s_con, RGB565_SILVER,
                                       "[..] [%u/%u] %s",
                                       (unsigned)evt->current, (unsigned)evt->total,
                                       short_path);
            }
            break;

        case SD_MIRROR_EVT_SYNC_DONE:
            ESP_LOGI(TAG, "Mirror sync done (%u file(s), seq=%" PRIu64 ")",
                     (unsigned)evt->total, evt->src_seq);
            if (s_con_ready) {
                gfx_console_write_line(&s_con, RGB565_GREEN,
                                       "[OK] SYNCED (%u files, seq=%" PRIu64 ")",
                                       (unsigned)evt->total, evt->src_seq);
            }
            break;

        case SD_MIRROR_EVT_RESCAN_START:
            ESP_LOGI(TAG, "Rescanning %s...", mirror_slot_name(evt->src_slot));
            if (s_con_ready) {
                gfx_console_write_line(&s_con, RGB565_CYAN,
                                       "[..] Rescan %s...",
                                       mirror_slot_name(evt->src_slot));
            }
            break;

        case SD_MIRROR_EVT_RESCAN_DONE:
            ESP_LOGI(TAG, "Rescan %s done: %u file(s), seq=%" PRIu64,
                     mirror_slot_name(evt->src_slot),
                     (unsigned)evt->total, evt->src_seq);
            if (s_con_ready) {
                gfx_console_write_line(&s_con, RGB565_GREEN,
                                       "[OK] Rescan %s: %u (seq=%" PRIu64 ")",
                                       mirror_slot_name(evt->src_slot),
                                       (unsigned)evt->total, evt->src_seq);
            }
            break;

        default:
            break;
    }
}

static void mirror_status_cb(const sd_mirror_status_t *st, void *ctx)
{
    (void)ctx;
    if (!st) {
        return;
    }
    ESP_LOGW(TAG, "Storage mirror -> %s (SD1=%s[%s] SD2=%s[%s]): %s",
             sd_mirror_health_str(st->health),
             sd_mirror_slot_state_str(st->slots[0].state),
             sd_mirror_role_str(st->slots[0].role),
             sd_mirror_slot_state_str(st->slots[1].state),
             sd_mirror_role_str(st->slots[1].role),
             st->last_reason);
}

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

static sd_mirror_health_t init_storage(void)
{
    sdcard_t sd1, sd2;
    if (board_fill_sd_cfg(&s_board, 1, &sd1) != ESP_OK ||
        board_fill_sd_cfg(&s_board, 2, &sd2) != ESP_OK) {
        if (s_con_ready) {
            gfx_console_write_line(&s_con, RGB565_RED, "[ER] SD: bus unavailable");
        }
        return SD_MIRROR_CRITICAL;
    }

    sd_mirror_cfg_t mcfg = {
        .verify_after_write = true,
        .retry_interval_ms = 10000,
        .status_cb = mirror_status_cb,
        .progress_cb = mirror_progress_cb,
        .user_ctx = NULL,
    };
    if (sd_mirror_init(&s_mirror, &sd1, &sd2, &mcfg) != ESP_OK) {
        if (s_con_ready) {
            gfx_console_write_line(&s_con, RGB565_RED, "[ER] SD mirror init failed");
        }
        return SD_MIRROR_CRITICAL;
    }

    esp_err_t mret = sd_mirror_mount(&s_mirror);
    sd_mirror_health_t health = SD_MIRROR_CRITICAL;
    sd_mirror_status_t st;
    if (sd_mirror_get_status(&s_mirror, &st) == ESP_OK) {
        health = st.health;
        if (s_con_ready) {
            if (st.health == SD_MIRROR_OK && st.primary_slot >= 0) {
                const sd_slot_status_t *p = &st.slots[st.primary_slot];
                gfx_console_write_line(&s_con, RGB565_GREEN,
                                       "[OK] MIRROR: OK (seq=%" PRIu64 ", %u files)",
                                       p->seq, (unsigned)p->file_count);
            } else if (st.health == SD_MIRROR_DEGRADED) {
                gfx_console_write_line(&s_con, RGB565_YELLOW,
                                       "[WN] MIRROR: DEGRADED (SD1=%s SD2=%s)",
                                       sd_mirror_slot_state_str(st.slots[0].state),
                                       sd_mirror_slot_state_str(st.slots[1].state));
            } else {
                gfx_console_write_line(&s_con, RGB565_RED,
                                       "[ER] MIRROR: CRITICAL (no SD card)");
            }

            for (int i = 0; i < (int)SD_MIRROR_SLOTS; ++i) {
                const sd_slot_status_t *sl = &st.slots[i];
                if (sl->state == SD_SLOT_HEALTHY || sl->state == SD_SLOT_DEGRADED) {
                    gfx_console_write_line(&s_con, RGB565_SILVER,
                                           "  %s [%s]: %u/%uMB free",
                                           sl->label,
                                           sd_mirror_role_str(sl->role),
                                           (unsigned)sl->free_mb,
                                           (unsigned)sl->total_mb);
                } else if (sl->state == SD_SLOT_OFFLINE) {
                    gfx_console_write_line(&s_con, RGB565_GRAY,
                                           "  %s [OFFLINE]: missing",
                                           sl->label);
                } else {
                    gfx_console_write_line(&s_con, RGB565_RED,
                                           "  %s [FAULT]: %s",
                                           sl->label,
                                           esp_err_to_name(sl->last_err));
                }
            }
        }
    }

    if (mret == ESP_OK) {
        // Quick non-destructive write -> CRC verify -> read -> remove check
        static const char payload[] = "ctrl_project mirror check";
        char rbuf[64] = { 0 };
        size_t rlen = 0;
        if (sd_mirror_write_file(&s_mirror, "_self_test.tmp", payload, sizeof(payload)) == ESP_OK &&
            sd_mirror_read_file(&s_mirror, "_self_test.tmp", rbuf, sizeof(rbuf), &rlen) == ESP_OK &&
            rlen == sizeof(payload) &&
            memcmp(rbuf, payload, sizeof(payload)) == 0) {
            ESP_LOGI(TAG, "Mirror self-test OK (CRC32 verified)");
            if (s_con_ready) {
                gfx_console_write_line(&s_con, RGB565_GREEN, "[OK] SD R/W + CRC32 verified");
            }
        } else {
            ESP_LOGE(TAG, "Mirror self-test FAILED");
            if (s_con_ready) {
                gfx_console_write_line(&s_con, RGB565_RED, "[ER] SD R/W self-test failed");
            }
        }
        (void)sd_mirror_remove_file(&s_mirror, "_self_test.tmp");
        if (sd_mirror_get_status(&s_mirror, &st) == ESP_OK) {
            health = st.health;
        }
    }

    return health;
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

void app_main(void)
{
    ESP_LOGI(TAG, "Starting system initialization...");

    board_init(&s_board);
    init_display();
    sd_mirror_health_t mirror_health = init_storage();
    init_rtc();

    if (s_con_ready) {
        gfx_console_write_line(&s_con, RGB565_GRAY, "----------------------------------------");
        if (mirror_health == SD_MIRROR_OK) {
            gfx_console_write_line(&s_con, RGB565_GREEN, "[OK] System ready.");
        } else if (mirror_health == SD_MIRROR_DEGRADED) {
            gfx_console_write_line(&s_con, RGB565_YELLOW, "[WN] System ready (mirror degraded).");
        } else {
            gfx_console_write_line(&s_con, RGB565_RED, "[ER] System ready (no SD card).");
        }
    }
    ESP_LOGI(TAG, "System initialization complete (mirror=%s).",
             sd_mirror_health_str(mirror_health));
}
