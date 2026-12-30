/**
 * @file rtc_ds1307.h
 * @brief Reusable DS1307 I2C RTC driver
 */

#ifndef RTC_DS1307_H
#define RTC_DS1307_H

#include <stdbool.h>
#include <stdint.h>

#include "driver/i2c_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RTC_DS1307_DEFAULT_ADDR  0x68

typedef struct {
    uint16_t year;   ///< Full year (2000..2099)
    uint8_t month;   ///< 1..12
    uint8_t day;     ///< 1..31
    uint8_t hour;    ///< 0..23
    uint8_t min;     ///< 0..59
    uint8_t sec;     ///< 0..59
    uint8_t dow;     ///< Day of week (1..7)
    bool running;    ///< False if CH (Clock Halt) bit is set
} rtc_ds1307_time_t;

typedef struct {
    // Public configuration (filled before rtc_ds1307_init)
    i2c_master_bus_handle_t bus;
    uint8_t addr;           ///< 7-bit I2C address (0 = 0x68)
    uint32_t scl_speed_hz;  ///< I2C clock speed in Hz (0 = 100000)

    // Private state
    i2c_master_dev_handle_t dev;
} rtc_ds1307_t;

esp_err_t rtc_ds1307_init(rtc_ds1307_t *rtc);
esp_err_t rtc_ds1307_deinit(rtc_ds1307_t *rtc);
esp_err_t rtc_ds1307_read(rtc_ds1307_t *rtc, rtc_ds1307_time_t *out);
esp_err_t rtc_ds1307_write(rtc_ds1307_t *rtc, const rtc_ds1307_time_t *time);
void rtc_ds1307_log(const rtc_ds1307_time_t *time);

#ifdef __cplusplus
}
#endif

#endif // RTC_DS1307_H
