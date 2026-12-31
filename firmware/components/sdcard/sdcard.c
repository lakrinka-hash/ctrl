/**
 * @file sdcard.c
 * @brief Reusable single SD card driver over SDSPI + VFS FATFS (plus raw block mode for USB MSC)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/sdspi_host.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "sdcard.h"

#define SDCARD_DEFAULT_FREQ_KHZ  20000U
#define SDCARD_DEFAULT_MAX_FILES 5U

static const char *TAG = "sdcard";

esp_err_t sdcard_init(sdcard_t *sd,
                      const char *label,
                      spi_host_device_t host,
                      int8_t cs_pin,
                      const char *mount_point,
                      uint32_t max_freq_khz,
                      uint16_t max_files)
{
    if (!sd || !mount_point || mount_point[0] == '\0' || cs_pin < 0) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(sd, 0, sizeof(*sd));
    sd->host = host;
    sd->cs_pin = cs_pin;
    sd->max_freq_khz = (max_freq_khz > 0) ? max_freq_khz : SDCARD_DEFAULT_FREQ_KHZ;
    sd->max_files = (max_files > 0) ? max_files : SDCARD_DEFAULT_MAX_FILES;
    sd->raw_handle = -1;
    strlcpy(sd->mount_point, mount_point, sizeof(sd->mount_point));
    strlcpy(sd->label, (label && label[0] != '\0') ? label : mount_point, sizeof(sd->label));
    return ESP_OK;
}

esp_err_t sdcard_mount(sdcard_t *sd)
{
    if (!sd || sd->mount_point[0] == '\0' || sd->cs_pin < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (sd->raw_attached) {
        ESP_LOGE(TAG, "%s cannot mount VFS while attached in raw mode", sd->label);
        return ESP_ERR_INVALID_STATE;
    }
    if (sd->mounted) {
        return ESP_OK;
    }

    uint32_t freq_khz = (sd->max_freq_khz > 0) ? sd->max_freq_khz : SDCARD_DEFAULT_FREQ_KHZ;
    uint16_t max_files = (sd->max_files > 0) ? sd->max_files : SDCARD_DEFAULT_MAX_FILES;

    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = sd->host;
    host.max_freq_khz = (int)freq_khz;

    sdspi_device_config_t slot_config = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot_config.gpio_cs = sd->cs_pin;
    slot_config.host_id = sd->host;

    esp_vfs_fat_sdmmc_mount_config_t mount_config = {
        .format_if_mount_failed = false,
        .max_files = max_files,
        .allocation_unit_size = 16 * 1024,
    };

    ESP_LOGI(TAG, "Mounting %s (CS=%d, mount=%s, max=%u kHz)...",
             sd->label, sd->cs_pin, sd->mount_point, (unsigned)freq_khz);
    esp_err_t ret = esp_vfs_fat_sdspi_mount(sd->mount_point, &host, &slot_config,
                                            &mount_config, &sd->card);
    if (ret != ESP_OK) {
        sd->card = NULL;
        sd->mounted = false;
        ESP_LOGW(TAG, "%s mount failed: %s", sd->label, esp_err_to_name(ret));
        return ret;
    }

    sd->mounted = true;
    ESP_LOGI(TAG, "%s mounted successfully", sd->label);
    return ESP_OK;
}

esp_err_t sdcard_unmount(sdcard_t *sd)
{
    if (!sd) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!sd->mounted || !sd->card) {
        if (!sd->raw_attached) {
            sd->card = NULL;
        }
        sd->mounted = false;
        return ESP_OK;
    }

    esp_err_t ret = esp_vfs_fat_sdcard_unmount(sd->mount_point, sd->card);
    sd->card = NULL;
    sd->mounted = false;

    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "%s unmounted", sd->label);
    } else {
        ESP_LOGW(TAG, "%s unmount failed: %s (state cleared)", sd->label, esp_err_to_name(ret));
    }
    return ret;
}

esp_err_t sdcard_attach_raw(sdcard_t *sd)
{
    if (!sd || sd->cs_pin < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (sd->mounted) {
        ESP_LOGE(TAG, "%s must be unmounted from VFS before raw attach", sd->label);
        return ESP_ERR_INVALID_STATE;
    }
    if (sd->raw_attached) {
        return ESP_OK;
    }

    uint32_t freq_khz = (sd->max_freq_khz > 0) ? sd->max_freq_khz : SDCARD_DEFAULT_FREQ_KHZ;
    sdmmc_card_t *card = calloc(1, sizeof(sdmmc_card_t));
    if (!card) {
        return ESP_ERR_NO_MEM;
    }

    sdspi_device_config_t slot_config = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot_config.gpio_cs = sd->cs_pin;
    slot_config.host_id = sd->host;

    sdspi_dev_handle_t dev_handle = -1;
    esp_err_t ret = sdspi_host_init_device(&slot_config, &dev_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "%s raw init_device failed: %s", sd->label, esp_err_to_name(ret));
        free(card);
        return ret;
    }

    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = dev_handle;
    host.max_freq_khz = (int)freq_khz;

    ret = sdmmc_card_init(&host, card);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "%s raw card_init failed: %s", sd->label, esp_err_to_name(ret));
        (void)sdspi_host_remove_device(dev_handle);
        free(card);
        return ret;
    }

    sd->card = card;
    sd->raw_handle = dev_handle;
    sd->raw_attached = true;
    ESP_LOGI(TAG, "%s attached in raw block mode (CS=%d, max=%u kHz)",
             sd->label, sd->cs_pin, (unsigned)freq_khz);
    return ESP_OK;
}

esp_err_t sdcard_detach_raw(sdcard_t *sd)
{
    if (!sd) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!sd->raw_attached) {
        return ESP_OK;
    }

    esp_err_t ret = sdspi_host_remove_device(sd->raw_handle);
    if (sd->card) {
        free(sd->card);
        sd->card = NULL;
    }
    sd->raw_handle = -1;
    sd->raw_attached = false;

    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "%s detached from raw mode", sd->label);
    } else {
        ESP_LOGW(TAG, "%s raw detach returned: %s (state cleared)", sd->label, esp_err_to_name(ret));
    }
    return ret;
}

bool sdcard_is_mounted(const sdcard_t *sd)
{
    return (sd != NULL) && sd->mounted && (sd->card != NULL);
}

bool sdcard_is_raw_attached(const sdcard_t *sd)
{
    return (sd != NULL) && sd->raw_attached && (sd->card != NULL);
}

esp_err_t sdcard_get_space(const sdcard_t *sd, uint32_t *total_mb, uint32_t *free_mb)
{
    if (!sd || !total_mb || !free_mb) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!sdcard_is_mounted(sd)) {
        return ESP_ERR_INVALID_STATE;
    }

    uint64_t total_bytes = 0;
    uint64_t free_bytes = 0;
    esp_err_t ret = esp_vfs_fat_info(sd->mount_point, &total_bytes, &free_bytes);
    if (ret != ESP_OK) {
        return ret;
    }

    *total_mb = (uint32_t)(total_bytes / (1024ULL * 1024ULL));
    *free_mb = (uint32_t)(free_bytes / (1024ULL * 1024ULL));
    return ESP_OK;
}

void sdcard_print_info(const sdcard_t *sd)
{
    if (!sd || (!sd->mounted && !sd->raw_attached) || !sd->card) {
        return;
    }
    sdmmc_card_print_info(stdout, sd->card);

    if (sd->mounted) {
        uint32_t total_mb = 0;
        uint32_t free_mb = 0;
        if (sdcard_get_space(sd, &total_mb, &free_mb) == ESP_OK) {
            ESP_LOGI(TAG, "%s FATFS free/total: %u / %u MB",
                     sd->label, (unsigned)free_mb, (unsigned)total_mb);
        }
    }
}
