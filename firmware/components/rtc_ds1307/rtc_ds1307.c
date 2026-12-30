/**
 * @file rtc_ds1307.c
 * @brief Reusable DS1307 I2C RTC driver implementation
 */

#include "esp_log.h"
#include "rtc_ds1307.h"

static const char *TAG = "rtc_ds1307";

static uint8_t bcd_to_dec(uint8_t val)
{
    return (uint8_t)((val >> 4) * 10U + (val & 0x0FU));
}

static uint8_t dec_to_bcd(uint8_t val)
{
    return (uint8_t)(((val / 10U) << 4) | (val % 10U));
}

esp_err_t rtc_ds1307_init(rtc_ds1307_t *rtc)
{
    if (!rtc || !rtc->bus) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t addr = (rtc->addr != 0) ? rtc->addr : RTC_DS1307_DEFAULT_ADDR;
    uint32_t scl_hz = (rtc->scl_speed_hz > 0) ? rtc->scl_speed_hz : 100000;

    esp_err_t ret = i2c_master_probe(rtc->bus, addr, 50);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "DS1307 (0x%02X) did not respond: %s", addr, esp_err_to_name(ret));
        return ret;
    }

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = scl_hz,
    };
    ret = i2c_master_bus_add_device(rtc->bus, &dev_cfg, &rtc->dev);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to add DS1307 device: %s", esp_err_to_name(ret));
        return ret;
    }

    rtc->addr = addr;
    rtc->scl_speed_hz = scl_hz;
    return ESP_OK;
}

esp_err_t rtc_ds1307_deinit(rtc_ds1307_t *rtc)
{
    if (!rtc) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!rtc->dev) {
        return ESP_OK;
    }
    esp_err_t ret = i2c_master_bus_rm_device(rtc->dev);
    rtc->dev = NULL;
    return ret;
}

esp_err_t rtc_ds1307_read(rtc_ds1307_t *rtc, rtc_ds1307_time_t *out)
{
    if (!rtc || !rtc->dev || !out) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t reg_addr = 0x00;
    uint8_t data[7] = { 0 };
    esp_err_t ret = i2c_master_transmit_receive(rtc->dev, &reg_addr, 1, data, sizeof(data), 100);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "DS1307 read failed: %s", esp_err_to_name(ret));
        return ret;
    }

    out->running = (data[0] & 0x80) == 0;
    out->sec = bcd_to_dec(data[0] & 0x7F);
    out->min = bcd_to_dec(data[1] & 0x7F);
    if (data[2] & 0x40) {
        uint8_t hour = bcd_to_dec(data[2] & 0x1F);
        if ((data[2] & 0x20) && hour < 12) hour += 12;
        if (!(data[2] & 0x20) && hour == 12) hour = 0;
        out->hour = hour;
    } else {
        out->hour = bcd_to_dec(data[2] & 0x3F);
    }
    out->dow = bcd_to_dec(data[3] & 0x07);
    out->day = bcd_to_dec(data[4] & 0x3F);
    out->month = bcd_to_dec(data[5] & 0x1F);
    out->year = (uint16_t)(2000U + bcd_to_dec(data[6]));

    return ESP_OK;
}

esp_err_t rtc_ds1307_write(rtc_ds1307_t *rtc, const rtc_ds1307_time_t *time)
{
    if (!rtc || !rtc->dev || !time) {
        return ESP_ERR_INVALID_ARG;
    }
    if (time->year < 2000 || time->year > 2099) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t buf[8] = {
        0x00,
        (uint8_t)(dec_to_bcd(time->sec) | (time->running ? 0x00U : 0x80U)),
        dec_to_bcd(time->min),
        dec_to_bcd(time->hour), // 24-hour format (bit 6 = 0)
        dec_to_bcd(time->dow),
        dec_to_bcd(time->day),
        dec_to_bcd(time->month),
        dec_to_bcd((uint8_t)(time->year - 2000U)),
    };
    esp_err_t ret = i2c_master_transmit(rtc->dev, buf, sizeof(buf), 100);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "DS1307 write failed: %s", esp_err_to_name(ret));
    }
    return ret;
}

void rtc_ds1307_log(const rtc_ds1307_time_t *time)
{
    if (!time) {
        return;
    }
    ESP_LOGI(TAG, "DS1307 time: %04u-%02u-%02u %02u:%02u:%02u (DOW=%u, osc=%s)",
             time->year, time->month, time->day,
             time->hour, time->min, time->sec,
             time->dow, time->running ? "RUNNING" : "HALTED (CH=1)");
}
