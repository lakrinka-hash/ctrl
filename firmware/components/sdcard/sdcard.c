/**
 * @file sdcard.c
 * @brief Reusable SD card over SDSPI + FATFS implementation
 */

#include <stdio.h>
#include "driver/sdspi_host.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "sdcard.h"

static const char *TAG = "sdcard";

esp_err_t sdcard_mount(sdcard_t *sd)
{
    if (!sd || !sd->mount_point || sd->cs_pin < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (sd->mounted) {
        return ESP_OK;
    }

    const char *label = sd->label ? sd->label : sd->mount_point;
    uint32_t freq_khz = (sd->max_freq_khz > 0) ? sd->max_freq_khz : 20000;
    uint16_t max_files = (sd->max_files > 0) ? sd->max_files : 4;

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
             label, sd->cs_pin, sd->mount_point, (unsigned)freq_khz);
    esp_err_t ret = esp_vfs_fat_sdspi_mount(sd->mount_point, &host, &slot_config,
                                            &mount_config, &sd->card);
    if (ret != ESP_OK) {
        sd->card = NULL;
        sd->mounted = false;
        ESP_LOGW(TAG, "%s mount failed: %s", label, esp_err_to_name(ret));
        return ret;
    }

    sd->mounted = true;
    ESP_LOGI(TAG, "%s mounted successfully", label);
    return ESP_OK;
}

esp_err_t sdcard_unmount(sdcard_t *sd)
{
    if (!sd) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!sd->mounted) {
        return ESP_OK;
    }

    const char *label = sd->label ? sd->label : sd->mount_point;
    esp_err_t ret = esp_vfs_fat_sdcard_unmount(sd->mount_point, sd->card);
    sd->card = NULL;
    sd->mounted = false;

    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "%s unmounted", label);
    } else {
        ESP_LOGW(TAG, "%s unmount failed: %s", label, esp_err_to_name(ret));
    }
    return ret;
}

void sdcard_print_info(const sdcard_t *sd)
{
    if (!sd || !sd->mounted || !sd->card) {
        return;
    }
    sdmmc_card_print_info(stdout, sd->card);
}
