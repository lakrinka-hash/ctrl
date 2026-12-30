/**
 * @file spi_bus.h
 * @brief SPI bus configuration for the ESP32-S3 application
 * @version 1.0
 * @date 2025-12-08
 */

#ifndef SPI_BUS_H
#define SPI_BUS_H

#include <stddef.h>
#include "driver/spi_master.h"
#include "esp_err.h"

/**
 * @brief Forward declaration of SPI bus structure.
 */
struct spi_bus_t;

/**
 * @brief Forward declaration of SPI client structure.
 */
struct spi_client_t;

/**
 * @brief SPI bus structure.
 */
typedef struct spi_bus_t spi_bus_t;

/**
 * @brief SPI client structure.
 */
typedef struct spi_client_t spi_client_t;

/**
 * @brief Structure representing an SPI bus configuration.
 */
struct spi_bus_t {
    int8_t spi_miso_pin;      ///< MISO GPIO pin number.
    int8_t spi_mosi_pin;      ///< MOSI GPIO pin number.
    int8_t spi_sclk_pin;      ///< SCLK GPIO pin number.
    spi_host_device_t host;   ///< SPI host device (e.g. SPI2_HOST, SPI3_HOST).
    size_t max_transfer_sz;   ///< Max DMA transfer size in bytes (0 = default 4096).
};

/**
 * @brief Structure representing an SPI client (device) attached to a bus.
 */
struct spi_client_t {
    spi_device_handle_t handle;   ///< SPI device handle.
    const char *name;             ///< Device name.
    int8_t cs_pin;                ///< Chip Select GPIO pin number.
    spi_bus_t *bus;               ///< Pointer to associated SPI bus.
};

/**
 * @brief Initialize an SPI bus.
 * @param[in] bus Pointer to the SPI bus configuration structure.
 * @return ESP_OK on success, or an error code on failure.
 */
esp_err_t spi_bus_init(spi_bus_t *bus);

/**
 * @brief Attach a new SPI clirent (device) to a bus.
 * Allocates memory for a new client, adds the device to the specified bus,
 * and returns a pointer to the created client structure.
 * @param[in] bus Pointer to the SPI bus to attach the device to.
 * @param[in] dev_config Pointer to the device interface configuration.
 * @param[in] name Name of the SPI device.
 * @param[out] client Pointer to a location where the created client structure will be stored.
 * @return ESP_OK on success, or an error code on failure.
 */
esp_err_t spi_bus_attach(spi_bus_t *bus, const spi_device_interface_config_t* dev_config, \
                         const char *name, spi_client_t **client);

/**
 * @brief Detach an SPI client (device) from its bus.
 * Removes the device from the SPI bus and frees the associated client structure.
 * @note If spi_bus_detach fails, the client structure is not freed.
 *       The caller must decide how to handle the client in this case.
 * @param[in] client Pointer to the SPI client structure to detach.
 * @return ESP_OK on success, or an error code on failure.
 */
esp_err_t spi_bus_detach(spi_client_t *client);

#endif // SPI_BUS_H
