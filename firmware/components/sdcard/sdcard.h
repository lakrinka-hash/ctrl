/**
 * @file sdcard.h
 * @brief Reusable single SD card driver over SDSPI + VFS FATFS (with optional raw mode for USB MSC)
 */

#ifndef SDCARD_H
#define SDCARD_H

#include <stdbool.h>
#include <stdint.h>

#include "driver/sdspi_host.h"
#include "driver/spi_common.h"
#include "esp_err.h"
#include "sdmmc_cmd.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    // Configuration (filled via sdcard_init)
    char label[16];            ///< Friendly label for logs (e.g. "SD1")
    spi_host_device_t host;    ///< Already-initialized SPI host (e.g. SPI2_HOST)
    int8_t cs_pin;             ///< Chip Select GPIO pin
    char mount_point[32];      ///< VFS mount path (e.g. "/sd1")
    uint32_t max_freq_khz;     ///< Max SPI clock in kHz (0 = 20000 kHz)
    uint16_t max_files;        ///< Max open FAT files (0 = 5)

    // Runtime state
    sdmmc_card_t *card;
    bool mounted;              ///< True when mounted via VFS FATFS
    bool raw_attached;         ///< True when initialized in raw block mode (for USB MSC)
    sdspi_dev_handle_t raw_handle;
} sdcard_t;

/**
 * @brief Initialize an sdcard_t context structure (does not touch hardware).
 */
esp_err_t sdcard_init(sdcard_t *sd,
                      const char *label,
                      spi_host_device_t host,
                      int8_t cs_pin,
                      const char *mount_point,
                      uint32_t max_freq_khz,
                      uint16_t max_files);

/**
 * @brief Mount the SD card via SDSPI + VFS FATFS.
 *        Fails with ESP_ERR_INVALID_STATE if currently attached in raw mode.
 */
esp_err_t sdcard_mount(sdcard_t *sd);

/**
 * @brief Unmount the SD card VFS FATFS and clear runtime state (returns underlying error if any).
 */
esp_err_t sdcard_unmount(sdcard_t *sd);

/**
 * @brief Initialize the SD card in raw block mode (no VFS FATFS) for direct handoff to USB MSC.
 *        Caller may pass `sd->card` to tinyusb_msc_storage_init_sdmmc().
 *        Fails with ESP_ERR_INVALID_STATE if currently mounted via VFS FATFS.
 */
esp_err_t sdcard_attach_raw(sdcard_t *sd);

/**
 * @brief Detach a card previously initialized via sdcard_attach_raw() without tearing down the SPI bus.
 */
esp_err_t sdcard_detach_raw(sdcard_t *sd);

/**
 * @brief Return true if the SD card is currently mounted via VFS FATFS.
 */
bool sdcard_is_mounted(const sdcard_t *sd);

/**
 * @brief Return true if the SD card is currently attached in raw block mode.
 */
bool sdcard_is_raw_attached(const sdcard_t *sd);

/**
 * @brief Query total and free FATFS capacity in MiB (VFS-mounted mode only).
 */
esp_err_t sdcard_get_space(const sdcard_t *sd, uint32_t *total_mb, uint32_t *free_mb);

/**
 * @brief Log card hardware info (CID/CSD/freq) and FATFS free/total capacity.
 */
void sdcard_print_info(const sdcard_t *sd);

#ifdef __cplusplus
}
#endif

#endif // SDCARD_H
