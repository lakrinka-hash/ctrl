/**
 * @file board.h
 * @brief Hardware board configuration and bus initialization for ESP32-S3 ctrl_project
 */

#ifndef BOARD_H
#define BOARD_H

#include <stdbool.h>
#include <stdint.h>

#include "driver/i2c_master.h"
#include "esp_err.h"
#include "ili9341_drv.h"
#include "sdcard.h"
#include "spi_bus.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BOARD_LCD_WIDTH         240
#define BOARD_LCD_HEIGHT        320
#define BOARD_LCD_INIT_FREQ_HZ  (4 * 1000 * 1000)
#define BOARD_LCD_WORK_FREQ_HZ  (40 * 1000 * 1000)

typedef struct {
    spi_bus_t *sdcard_bus;
    spi_bus_t *lcd_bus;
    i2c_master_bus_handle_t i2c_bus;
} board_t;

/**
 * @brief Initialize board-level buses (SPI2, SPI3, I2C), deselect all CS lines, and configure backlight GPIO
 */
esp_err_t board_init(board_t *board);

/**
 * @brief Turn the LCD backlight on or off
 */
void board_lcd_set_backlight(bool on);

/**
 * @brief Populate an ili9341_t config struct with board pins and init SPI frequency
 */
void board_fill_lcd_cfg(const board_t *board, ili9341_t *lcd);

/**
 * @brief Populate an sdcard_t config struct for slot 1 or 2
 */
esp_err_t board_fill_sd_cfg(const board_t *board, uint8_t slot, sdcard_t *sd);

/**
 * @brief Scan and log devices responding on the I2C bus (0x03..0x77)
 * @param bus Initialized I2C master bus handle
 * @param addrs Optional array to store found 7-bit addresses
 * @param max_addrs Capacity of addrs array (0 if addrs is NULL)
 * @return Number of devices found
 */
int board_i2c_scan(i2c_master_bus_handle_t bus, uint8_t *addrs, size_t max_addrs);

#ifdef __cplusplus
}
#endif

#endif // BOARD_H
