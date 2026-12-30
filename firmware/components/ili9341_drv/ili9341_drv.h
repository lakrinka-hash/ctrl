/**
 * @file ili9341_drv.h
 * @brief ILI9341 display driver header file
 * @version 2.0
 * @date 2026-12-27
 */

#ifndef ILI9341_DRV_H
#define ILI9341_DRV_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "spi_bus.h"
#include "ili9341_def.h"

#define ILI9341_HEADER_TRANS_COUNT  5      ///< CASET cmd+args, PASET cmd+args, RAMWR cmd
#define ILI9341_MAX_DATA_CHUNKS     5      ///< Up to 5 chunks for 240x320x2 (153600 B / 30720 B)
#define ILI9341_MAX_HW_CHUNK_BYTES  30720  ///< 64-byte aligned and under ESP32-S3 18-bit DMA limit (32764 B)
#define ILI9341_TX_QUEUE_DEPTH      (ILI9341_HEADER_TRANS_COUNT + ILI9341_MAX_DATA_CHUNKS)

typedef enum {
    ILI9341_ROTATION_0,  ///< Портретная ориентация
    ILI9341_ROTATION_1,  ///< Альбомная ориентация
    ILI9341_ROTATION_2,  ///< Портретная ориентация (перевернутая)
    ILI9341_ROTATION_3   ///< Альбомная ориентация (перевернутая)
} lcd_rotation_t;

typedef struct {
    // Public driver configuration (filled before ili9341_init)
    //
    const char *name;      ///< Display name (for logging)
    int8_t dc_pin;         ///< Data/Command pin
    int8_t rst_pin;        ///< Reset pin (-1 if unused)
    int8_t cs_pin;         ///< Chip Select pin
    uint16_t init_width;   ///< Initial display width
    uint16_t init_height;  ///< Initial display height
    uint32_t spi_freq_hz;  ///< SPI clock frequency in Hz
    bool read_mode;        ///< Enable MISO read timing if true (disables SPI_DEVICE_NO_DUMMY)

    // Private driver data (for internal use)
    //
    uint16_t width;                                    ///< Current display width
    uint16_t height;                                   ///< Current display height
    uint8_t rotation;                                  ///< Current rotation (0-3)
    spi_bus_t *bus;                                    ///< Pointer to associated SPI bus
    spi_client_t *client;                              ///< Pointer to SPI client (device)
    spi_transaction_t tx_pool[ILI9341_TX_QUEUE_DEPTH]; ///< Static descriptors for async packet queue
    size_t pending_trans;                              ///< Number of in-flight queued transactions
    bool bus_acquired;                                 ///< True while async frame holds the SPI bus
} ili9341_t;

/**
 * @brief Initialize the ILI9341 display
 * @param lcd Pointer to ili9341_t structure
 * @return ESP_OK on success, error code otherwise
 */
esp_err_t ili9341_init(ili9341_t *lcd);

/**
 * @brief Re-attach the display on its SPI bus with a new frequency and read mode
 * @param lcd Pointer to ili9341_t structure
 * @param freq_hz SPI clock frequency in Hz
 * @param read_mode True to allow register reads (disables SPI_DEVICE_NO_DUMMY)
 * @return ESP_OK on success, error code otherwise
 */
esp_err_t ili9341_set_spi_freq(ili9341_t *lcd, uint32_t freq_hz, bool read_mode);

/**
 * @brief Write a command byte to the ILI9341 display
 * @param lcd Pointer to ili9341_t structure
 * @param cmd Command byte to send
 */
void ili9341_writeCommand(ili9341_t *lcd, uint8_t cmd);

/**
 * @brief Write a data byte to the ILI9341 display
 * @param lcd Pointer to ili9341_t structure
 * @param data Data byte to send
 */
void ili9341_writeData(ili9341_t *lcd, uint8_t data);

/**
 * @brief Write a command followed by parameter bytes under a single CS assertion
 * @param lcd Pointer to ili9341_t structure
 * @param cmd Command byte to send
 * @param data Pointer to parameter bytes (may be NULL if len == 0)
 * @param len Number of parameter bytes
 * @return ESP_OK on success, error code otherwise
 */
esp_err_t ili9341_writeCmdData(ili9341_t *lcd, uint8_t cmd, const uint8_t *data, size_t len);

/**
 * @brief Set the active drawing window on the display
 * @param lcd Pointer to ili9341_t structure
 * @param x0 Starting X coordinate of the window
 * @param y0 Starting Y coordinate of the window
 * @param x1 Ending X coordinate of the window
 * @param y1 Ending Y coordinate of the window
 */
void ili9341_setWindow(ili9341_t *lcd, uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1);

/**
 * @brief Set the display rotation
 * @param lcd Pointer to ili9341_t structure
 * @param rotation Rotation value (0-3)
 */
void ili9341_setRotation(ili9341_t *lcd, lcd_rotation_t rotation);

/**
 * @brief Send a frame buffer to the display synchronously in a single DMA transaction
 * @param lcd Pointer to ili9341_t structure
 * @param buf Pointer to pixel buffer (PSRAM or internal DMA SRAM)
 * @param len Number of RGB565 pixels in the frame
 * @return ESP_OK on success, error code otherwise
 */
esp_err_t ili9341_sendFrameSync(ili9341_t *lcd, const uint16_t *buf, size_t len);

/**
 * @brief Queue window setup (CASET/PASET/RAMWR) and pixel buffer as one async CS-locked packet
 * @param lcd Pointer to ili9341_t structure
 * @param x0 Starting X coordinate of the window
 * @param y0 Starting Y coordinate of the window
 * @param x1 Ending X coordinate of the window
 * @param y1 Ending Y coordinate of the window
 * @param buf Pointer to pixel buffer (PSRAM or internal DMA SRAM); must stay valid until ili9341_waitFrameDone()
 * @param len Number of RGB565 pixels to transfer
 * @return ESP_OK on success, error code otherwise
 */
esp_err_t ili9341_sendFrameAsync(ili9341_t *lcd,
                                 uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1,
                                 const uint16_t *buf, size_t len);

/**
 * @brief Wait for any in-flight async frame transmission to finish and release the SPI bus
 * @param lcd Pointer to ili9341_t structure
 * @return ESP_OK on success, error code otherwise
 */
esp_err_t ili9341_waitFrameDone(ili9341_t *lcd);

/**
 * @brief Read 1..4 bytes from an ILI9341 register (requires read_mode=true at low SPI freq)
 * @param lcd Pointer to ili9341_t structure
 * @param reg Register command byte
 * @param out Destination buffer (at least rx_bytes long)
 * @param rx_bytes Number of bytes to read (1..4)
 * @return ESP_OK on success, error code otherwise
 */
esp_err_t ili9341_read_reg(ili9341_t *lcd, uint8_t reg, uint8_t *out, size_t rx_bytes);

/**
 * @brief Read and log core ILI9341 diagnostic registers (RDDPM, RDDMADCTL, RDDCOLMOD, RDDSDR)
 * @param lcd Pointer to ili9341_t structure
 */
void ili9341_log_diag(ili9341_t *lcd);

#endif // ILI9341_DRV_H
