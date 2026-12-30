/**
 * @file spi_bus.c
 * @brief SPI bus configuration for the ESP32-S3 application
 * @version 1.0
 * @date 2025-12-08
 */

#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "spi_bus.h"

static const char *TAG = "spi_bus";

static const char *spi_host_name(spi_host_device_t host) {
    switch (host) {
        case SPI1_HOST: return "SPI1_HOST";
        case SPI2_HOST: return "SPI2_HOST";
        case SPI3_HOST: return "SPI3_HOST";
        default:        return "Unknown";
    }
}

esp_err_t spi_bus_init(spi_bus_t *bus)
{
    if (!bus) {
        ESP_LOGE(TAG, "Invalid argument: bus pointer is NULL");
        return ESP_ERR_INVALID_ARG;
    }
    
    size_t max_sz = (bus->max_transfer_sz > 0) ? bus->max_transfer_sz : 4096;
    spi_bus_config_t bus_config = {
        .miso_io_num = bus->spi_miso_pin,
        .mosi_io_num = bus->spi_mosi_pin,
        .sclk_io_num = bus->spi_sclk_pin,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = (int)max_sz,
    };
    esp_err_t ret = spi_bus_initialize(bus->host, &bus_config, SPI_DMA_CH_AUTO);

    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "SPI bus init on host %s (ID=%d, max_transfer_sz=%u B)",
            spi_host_name(bus->host),
            bus->host,
            (unsigned)max_sz);
    } else {
        ESP_LOGE(TAG, "Failed to init SPI bus on host %s: %s",
            spi_host_name(bus->host),
            esp_err_to_name(ret));
    }
    return ret;
}

esp_err_t spi_bus_attach(spi_bus_t *bus, const spi_device_interface_config_t* dev_config, \
                         const char *name, spi_client_t **client)
{
    if (!bus || !dev_config || !client) {
        ESP_LOGE(TAG, "Invalid argument in spi_bus_attach");
        return ESP_ERR_INVALID_ARG;
    }
    ESP_LOGI(TAG, "Attaching new device \"%s\" to SPI bus on host %s (ID=%d)...", name, spi_host_name(bus->host), bus->host);
    esp_err_t ret;
    spi_client_t *new_client = malloc(sizeof(spi_client_t));
    if (!new_client) {
        ESP_LOGE(TAG, "Failed to allocate memory for SPI client");
        return ESP_ERR_NO_MEM;
    }
    memset(new_client, 0, sizeof(spi_client_t));

    spi_device_handle_t handle;
    ret = spi_bus_add_device(bus->host, dev_config, &handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to add device to SPI bus: %s", esp_err_to_name(ret));
        free(new_client);
        return ret;
    }
    new_client->handle = handle;
    new_client->name = name;
    new_client->bus = bus;
    *client = new_client;
    new_client->cs_pin = dev_config->spics_io_num;

    ESP_LOGI(TAG, "SPI client added: handle = %p, freq = %d Hz",
        (void*)handle,
        dev_config->clock_speed_hz
    );

    return ESP_OK;
}

esp_err_t spi_bus_detach(spi_client_t *client)
{
    if (!client || !client->bus) {
        ESP_LOGE(TAG, "Failed to detach SPI client: client or bus pointer is NULL");
        return ESP_ERR_INVALID_ARG;
    }
    ESP_LOGI(TAG, "Detaching SPI client '%s', handle = %p from bus %s...",
        client->name,
        (void*)client->handle,
        spi_host_name(client->bus->host));
    esp_err_t ret = spi_bus_remove_device(client->handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to detach SPI client: %s", esp_err_to_name(ret));
        return ret;
    }
    free(client);
    ESP_LOGI(TAG, "SPI client detached successfully");
    return ret;
}
