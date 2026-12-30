/**
 * @file sdcard.h
 * @brief Reusable SD card over SDSPI + FATFS component
 */

#ifndef SDCARD_H
#define SDCARD_H

#include <stdbool.h>
#include <stdint.h>

#include "driver/spi_common.h"
#include "esp_err.h"
#include "sdmmc_cmd.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    // Public configuration (filled before sdcard_mount)
    const char *label;         ///< Friendly label for logs (e.g. "SD1")
    spi_host_device_t host;    ///< Initialized SPI host (e.g. SPI2_HOST)
    int8_t cs_pin;             ///< Chip Select GPIO pin
    const char *mount_point;   ///< VFS mount point (e.g. "/sd1")
    uint32_t max_freq_khz;     ///< Max SPI clock in kHz (0 = 20000 kHz)
    uint16_t max_files;        ///< Max open FAT files (0 = 4)

    // Private state
    sdmmc_card_t *card;
    bool mounted;
} sdcard_t;

esp_err_t sdcard_mount(sdcard_t *sd);
esp_err_t sdcard_unmount(sdcard_t *sd);
void sdcard_print_info(const sdcard_t *sd);

#ifdef __cplusplus
}
#endif

#endif // SDCARD_H
