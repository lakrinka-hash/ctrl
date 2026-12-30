/**
 * @file ili9341_drv.c
 * @brief ILI9341 display driver implementation (zero-copy GDMA + PSRAM & async packet queue)
 * @version 2.0
 * @date 2026-12-27
 */

#include <inttypes.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "ili9341_drv.h"

#define ILI9341_MADCOLOR  ILI9341_MADCTL_BGR

// Pack DC pin (bits 0..7), DC level (bit 8), and valid flag (bit 9) into spi_transaction_t::user
#define ILI9341_USER_DC(pin, level) \
    ((void *)((uintptr_t)(0x200U | ((level) ? 0x100U : 0U) | ((uint8_t)(pin)))))

static const char *TAG = "ili9341_drv";

static size_t ili9341_chunk_bytes(const ili9341_t *lcd)
{
    size_t max_sz = ILI9341_MAX_HW_CHUNK_BYTES;
    if (lcd->bus && lcd->bus->max_transfer_sz > 0 && lcd->bus->max_transfer_sz < max_sz) {
        max_sz = lcd->bus->max_transfer_sz;
    }
    // Keep chunk size a multiple of 64 bytes for cache-line alignment in PSRAM DMA
    size_t aligned = max_sz & ~(size_t)63U;
    return (aligned >= 64U) ? aligned : max_sz;
}

static uint32_t ili9341_dma_flag_for_buf(const void *buf)
{
    return esp_ptr_external_ram(buf) ? SPI_TRANS_DMA_USE_PSRAM : 0U;
}

static void IRAM_ATTR ili9341_pre_cb(spi_transaction_t *t)
{
    uintptr_t u = (uintptr_t)t->user;
    if (u & 0x200U) {
        gpio_set_level((gpio_num_t)(u & 0xFFU), (uint32_t)((u >> 8) & 0x1U));
    }
}

esp_err_t ili9341_waitFrameDone(ili9341_t *lcd)
{
    if (!lcd || !lcd->client) {
        return ESP_OK;
    }

    esp_err_t first_err = ESP_OK;
    while (lcd->pending_trans > 0) {
        spi_transaction_t *res = NULL;
        esp_err_t err = spi_device_get_trans_result(lcd->client->handle, &res, portMAX_DELAY);
        lcd->pending_trans--;
        if (err != ESP_OK && first_err == ESP_OK) {
            first_err = err;
            ESP_LOGE(TAG, "spi_device_get_trans_result failed: %s", esp_err_to_name(err));
        } else if (res && (res->flags & (SPI_TRANS_DMA_TX_FAIL | SPI_TRANS_DMA_RX_FAIL))) {
            if (first_err == ESP_OK) {
                first_err = ESP_ERR_INVALID_STATE;
            }
            ESP_LOGE(TAG, "SPI DMA error flag set (flags=0x%08" PRIx32 ")", res->flags);
        }
    }

    if (lcd->bus_acquired) {
        spi_device_release_bus(lcd->client->handle);
        lcd->bus_acquired = false;
    }

    return first_err;
}

void ili9341_writeCommand(ili9341_t *lcd, uint8_t cmd)
{
    ili9341_waitFrameDone(lcd);

    spi_transaction_t t = {
        .length = 8,
        .flags = SPI_TRANS_USE_TXDATA,
        .tx_data = { cmd },
        .user = ILI9341_USER_DC(lcd->dc_pin, 0),
    };
    esp_err_t err = spi_device_polling_transmit(lcd->client->handle, &t);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "writeCommand(0x%02X) failed: %s", cmd, esp_err_to_name(err));
    }
}

void ili9341_writeData(ili9341_t *lcd, uint8_t data)
{
    ili9341_waitFrameDone(lcd);

    spi_transaction_t t = {
        .length = 8,
        .flags = SPI_TRANS_USE_TXDATA,
        .tx_data = { data },
        .user = ILI9341_USER_DC(lcd->dc_pin, 1),
    };
    esp_err_t err = spi_device_polling_transmit(lcd->client->handle, &t);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "writeData(0x%02X) failed: %s", data, esp_err_to_name(err));
    }
}

esp_err_t ili9341_writeCmdData(ili9341_t *lcd, uint8_t cmd, const uint8_t *data, size_t len)
{
    if (!lcd || !lcd->client) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!data || len == 0) {
        ili9341_writeCommand(lcd, cmd);
        return ESP_OK;
    }

    ili9341_waitFrameDone(lcd);

    esp_err_t err = spi_device_acquire_bus(lcd->client->handle, portMAX_DELAY);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to acquire SPI bus for cmd 0x%02X: %s", cmd, esp_err_to_name(err));
        return err;
    }

    spi_transaction_t cmd_t = {
        .length = 8,
        .flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_CS_KEEP_ACTIVE,
        .tx_data = { cmd },
        .user = ILI9341_USER_DC(lcd->dc_pin, 0),
    };
    err = spi_device_polling_transmit(lcd->client->handle, &cmd_t);

    size_t offset = 0;
    while (err == ESP_OK && offset < len) {
        size_t chunk = (len - offset > 4) ? 4 : (len - offset);
        bool is_last = (offset + chunk == len);
        spi_transaction_t data_t = {
            .length = chunk * 8,
            .flags = SPI_TRANS_USE_TXDATA | (is_last ? 0U : SPI_TRANS_CS_KEEP_ACTIVE),
            .user = ILI9341_USER_DC(lcd->dc_pin, 1),
        };
        memcpy(data_t.tx_data, data + offset, chunk);
        err = spi_device_polling_transmit(lcd->client->handle, &data_t);
        offset += chunk;
    }

    spi_device_release_bus(lcd->client->handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "writeCmdData(0x%02X, len=%u) failed: %s", cmd, (unsigned)len, esp_err_to_name(err));
    }
    return err;
}

esp_err_t ili9341_sendFrameSync(ili9341_t *lcd, const uint16_t *buf, size_t len)
{
    if (!lcd || !lcd->client || !buf || len == 0) {
        ESP_LOGE(TAG, "Invalid buffer or length for frame transmission");
        return ESP_ERR_INVALID_ARG;
    }

    size_t byte_len = len * sizeof(uint16_t);
    size_t chunk_max = ili9341_chunk_bytes(lcd);
    size_t num_chunks = (byte_len + chunk_max - 1) / chunk_max;
    if (num_chunks > ILI9341_MAX_DATA_CHUNKS) {
        ESP_LOGE(TAG, "Frame %u B needs %u chunks (max %d, chunk=%u B)",
                 (unsigned)byte_len, (unsigned)num_chunks, ILI9341_MAX_DATA_CHUNKS, (unsigned)chunk_max);
        return ESP_ERR_INVALID_SIZE;
    }

    esp_err_t err = ili9341_waitFrameDone(lcd);
    if (err != ESP_OK) {
        return err;
    }

    err = spi_device_acquire_bus(lcd->client->handle, portMAX_DELAY);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to acquire SPI bus for sync frame: %s", esp_err_to_name(err));
        return err;
    }
    lcd->bus_acquired = true;

    const uint8_t *src = (const uint8_t *)buf;
    uint32_t dma_flag = ili9341_dma_flag_for_buf(buf);
    size_t offset = 0;
    for (size_t c = 0; c < num_chunks; ++c) {
        size_t send_bytes = (byte_len - offset > chunk_max) ? chunk_max : (byte_len - offset);
        bool is_last = (c + 1 == num_chunks);
        spi_transaction_t *t = &lcd->tx_pool[c];
        memset(t, 0, sizeof(*t));
        t->length = send_bytes * 8;
        t->tx_buffer = src + offset;
        t->flags = dma_flag | (is_last ? 0U : SPI_TRANS_CS_KEEP_ACTIVE);
        t->user = ILI9341_USER_DC(lcd->dc_pin, 1);

        err = spi_device_queue_trans(lcd->client->handle, t, portMAX_DELAY);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to queue sync chunk %u: %s", (unsigned)c, esp_err_to_name(err));
            ili9341_waitFrameDone(lcd);
            return err;
        }
        lcd->pending_trans++;
        offset += send_bytes;
    }

    return ili9341_waitFrameDone(lcd);
}

esp_err_t ili9341_sendFrameAsync(ili9341_t *lcd,
                                 uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1,
                                 const uint16_t *buf, size_t len)
{
    if (!lcd || !lcd->client || !buf || len == 0) {
        ESP_LOGE(TAG, "Invalid arguments for async frame transmission");
        return ESP_ERR_INVALID_ARG;
    }

    size_t byte_len = len * sizeof(uint16_t);
    size_t chunk_max = ili9341_chunk_bytes(lcd);
    size_t num_chunks = (byte_len + chunk_max - 1) / chunk_max;
    if (num_chunks > ILI9341_MAX_DATA_CHUNKS) {
        ESP_LOGE(TAG, "Async frame %u B needs %u chunks (max %d, chunk=%u B)",
                 (unsigned)byte_len, (unsigned)num_chunks, ILI9341_MAX_DATA_CHUNKS, (unsigned)chunk_max);
        return ESP_ERR_INVALID_SIZE;
    }

    // Ensure previous async packet has completed before reusing tx_pool
    esp_err_t err = ili9341_waitFrameDone(lcd);
    if (err != ESP_OK) {
        return err;
    }

    err = spi_device_acquire_bus(lcd->client->handle, portMAX_DELAY);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to acquire SPI bus for async frame: %s", esp_err_to_name(err));
        return err;
    }
    lcd->bus_acquired = true;

    size_t total_trans = ILI9341_HEADER_TRANS_COUNT + num_chunks;
    memset(lcd->tx_pool, 0, total_trans * sizeof(lcd->tx_pool[0]));

    // [0] CASET command
    lcd->tx_pool[0].length = 8;
    lcd->tx_pool[0].flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_CS_KEEP_ACTIVE;
    lcd->tx_pool[0].tx_data[0] = ILI9341_COL_ADDR_SET;
    lcd->tx_pool[0].user = ILI9341_USER_DC(lcd->dc_pin, 0);

    // [1] CASET coordinates (x0, x1)
    lcd->tx_pool[1].length = 4 * 8;
    lcd->tx_pool[1].flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_CS_KEEP_ACTIVE;
    lcd->tx_pool[1].tx_data[0] = (uint8_t)(x0 >> 8);
    lcd->tx_pool[1].tx_data[1] = (uint8_t)(x0 & 0xFF);
    lcd->tx_pool[1].tx_data[2] = (uint8_t)(x1 >> 8);
    lcd->tx_pool[1].tx_data[3] = (uint8_t)(x1 & 0xFF);
    lcd->tx_pool[1].user = ILI9341_USER_DC(lcd->dc_pin, 1);

    // [2] PASET command
    lcd->tx_pool[2].length = 8;
    lcd->tx_pool[2].flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_CS_KEEP_ACTIVE;
    lcd->tx_pool[2].tx_data[0] = ILI9341_PAGE_ADDR_SET;
    lcd->tx_pool[2].user = ILI9341_USER_DC(lcd->dc_pin, 0);

    // [3] PASET coordinates (y0, y1)
    lcd->tx_pool[3].length = 4 * 8;
    lcd->tx_pool[3].flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_CS_KEEP_ACTIVE;
    lcd->tx_pool[3].tx_data[0] = (uint8_t)(y0 >> 8);
    lcd->tx_pool[3].tx_data[1] = (uint8_t)(y0 & 0xFF);
    lcd->tx_pool[3].tx_data[2] = (uint8_t)(y1 >> 8);
    lcd->tx_pool[3].tx_data[3] = (uint8_t)(y1 & 0xFF);
    lcd->tx_pool[3].user = ILI9341_USER_DC(lcd->dc_pin, 1);

    // [4] RAMWR command
    lcd->tx_pool[4].length = 8;
    lcd->tx_pool[4].flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_CS_KEEP_ACTIVE;
    lcd->tx_pool[4].tx_data[0] = ILI9341_MEMORY_WRITE;
    lcd->tx_pool[4].user = ILI9341_USER_DC(lcd->dc_pin, 0);

    // [5..5+num_chunks-1] Pixel payload chunks (no CS_KEEP_ACTIVE on last chunk)
    const uint8_t *src = (const uint8_t *)buf;
    uint32_t dma_flag = ili9341_dma_flag_for_buf(buf);
    size_t offset = 0;
    for (size_t c = 0; c < num_chunks; ++c) {
        size_t send_bytes = (byte_len - offset > chunk_max) ? chunk_max : (byte_len - offset);
        bool is_last = (c + 1 == num_chunks);
        spi_transaction_t *t = &lcd->tx_pool[ILI9341_HEADER_TRANS_COUNT + c];
        t->length = send_bytes * 8;
        t->tx_buffer = src + offset;
        t->flags = dma_flag | (is_last ? 0U : SPI_TRANS_CS_KEEP_ACTIVE);
        t->user = ILI9341_USER_DC(lcd->dc_pin, 1);
        offset += send_bytes;
    }

    for (size_t i = 0; i < total_trans; ++i) {
        err = spi_device_queue_trans(lcd->client->handle, &lcd->tx_pool[i], portMAX_DELAY);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to queue transaction %u: %s", (unsigned)i, esp_err_to_name(err));
            ili9341_waitFrameDone(lcd);
            return err;
        }
        lcd->pending_trans++;
    }

    return ESP_OK;
}

static void ili9341_hw_reset(ili9341_t *lcd)
{
    if (lcd->rst_pin < 0) {
        ESP_LOGW(TAG, "RST pin not configured, skipping hardware reset");
        return;
    }
    gpio_set_level(lcd->rst_pin, 0);
    vTaskDelay(pdMS_TO_TICKS(100));
    gpio_set_level(lcd->rst_pin, 1);
    vTaskDelay(pdMS_TO_TICKS(100));
}

// Initialization sequence for ILI9341
static void ili9341_initSequence(ili9341_t *lcd)
{
    // Software Reset (requires >= 100 ms delay)
    ili9341_writeCommand(lcd, ILI9341_SOFT_RESET);
    vTaskDelay(pdMS_TO_TICKS(100));

    // Vendor-specific command (Power-on sequence)
    static const uint8_t pwr_seq[] = { 0x03, 0x80, 0x02 };
    ili9341_writeCmdData(lcd, 0xEF, pwr_seq, sizeof(pwr_seq));

    // Power control A
    static const uint8_t pwr_a[] = { 0x00, 0xC1, 0x30 };
    ili9341_writeCmdData(lcd, 0xCF, pwr_a, sizeof(pwr_a));

    // Power control B
    static const uint8_t pwr_b[] = { 0x64, 0x03, 0x12, 0x81 };
    ili9341_writeCmdData(lcd, 0xED, pwr_b, sizeof(pwr_b));

    // Driver timing control A
    static const uint8_t drv_a[] = { 0x85, 0x00, 0x78 };
    ili9341_writeCmdData(lcd, 0xE8, drv_a, sizeof(drv_a));

    // Driver timing control B
    static const uint8_t drv_b[] = { 0x39, 0x2C, 0x00, 0x34, 0x02 };
    ili9341_writeCmdData(lcd, 0xCB, drv_b, sizeof(drv_b));

    // Pump ratio control
    ili9341_writeCommand(lcd, 0xF7);
    ili9341_writeData(lcd, 0x20);

    // Power sequence control
    static const uint8_t pwr_on_seq[] = { 0x00, 0x00 };
    ili9341_writeCmdData(lcd, 0xEA, pwr_on_seq, sizeof(pwr_on_seq));

    // VRH voltage setting (4.6V)
    ili9341_writeCommand(lcd, ILI9341_POWER_CTRL1);
    ili9341_writeData(lcd, 0x23);

    // SAP, BT[3:0] voltage setting
    ili9341_writeCommand(lcd, ILI9341_POWER_CTRL2);
    ili9341_writeData(lcd, 0x10);

    // VCOMH/VCOML voltage setting
    static const uint8_t vcom1[] = { 0x3E, 0x28 };
    ili9341_writeCmdData(lcd, ILI9341_VCOM_CTRL1, vcom1, sizeof(vcom1));

    // VCOM offset control
    ili9341_writeCommand(lcd, ILI9341_VCOM_CTRL2);
    ili9341_writeData(lcd, 0x86);

    // Memory Access Control (MX + BGR)
    ili9341_writeCommand(lcd, ILI9341_MEM_ADDR_CTRL);
    ili9341_writeData(lcd, ILI9341_MADCTL_MX | ILI9341_MADCOLOR);

    // Pixel Format Set (16 bits/pixel RGB565)
    ili9341_writeCommand(lcd, ILI9341_PIXEL_FORMAT);
    ili9341_writeData(lcd, 0x55);

    // Frame Rate Control (0x1B -> 70 Hz)
    static const uint8_t frc[] = { 0x00, 0x1B };
    ili9341_writeCmdData(lcd, ILI9341_FRAME_CTRL_NORMAL, frc, sizeof(frc));

    // Display Function Control (320x240)
    static const uint8_t dfc[] = { 0x08, 0x82, 0x27 };
    ili9341_writeCmdData(lcd, ILI9341_DISPLAY_FUNC_CTRL, dfc, sizeof(dfc));

    // 3GAMMA function (disable)
    ili9341_writeCommand(lcd, ILI9341_3GAMM_CTRL);
    ili9341_writeData(lcd, 0x00);

    // Gamma curve selection
    ili9341_writeCommand(lcd, ILI9341_GAMMA_SET);
    ili9341_writeData(lcd, 0x01);

    // Positive Gamma Correction
    static const uint8_t pgamma[] = {
        0x0F, 0x31, 0x2B, 0x0C, 0x0E, 0x08, 0x4E, 0xF1,
        0x37, 0x07, 0x10, 0x03, 0x0E, 0x09, 0x00
    };
    ili9341_writeCmdData(lcd, ILI9341_POSITIVE_GAMM_CORR, pgamma, sizeof(pgamma));

    // Negative Gamma Correction
    static const uint8_t ngamma[] = {
        0x00, 0x0E, 0x14, 0x03, 0x11, 0x07, 0x31, 0xC1,
        0x48, 0x08, 0x0F, 0x0C, 0x31, 0x36, 0x0F
    };
    ili9341_writeCmdData(lcd, ILI9341_NEGATIVE_GAMM_CORR, ngamma, sizeof(ngamma));

    // Sleep OUT (requires >= 120 ms delay)
    ili9341_writeCommand(lcd, ILI9341_SLEEP_OUT);
    vTaskDelay(pdMS_TO_TICKS(120));

    // Display ON (requires >= 20 ms delay)
    ili9341_writeCommand(lcd, ILI9341_DISPLAY_ON);
    vTaskDelay(pdMS_TO_TICKS(20));

    // Display Inversion OFF
    ili9341_writeCommand(lcd, ILI9341_INVERT_OFF);
}

esp_err_t ili9341_set_spi_freq(ili9341_t *lcd, uint32_t freq_hz, bool read_mode)
{
    if (!lcd || !lcd->bus || freq_hz == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    if (lcd->client) {
        ili9341_waitFrameDone(lcd);
        esp_err_t det_err = spi_bus_detach(lcd->client);
        if (det_err != ESP_OK) {
            return det_err;
        }
        lcd->client = NULL;
    }

    spi_device_interface_config_t dev_config = {
        .clock_speed_hz = (int)freq_hz,
        .mode = 0,
        .spics_io_num = lcd->cs_pin,
        .pre_cb = ili9341_pre_cb,
        .post_cb = NULL,
        .flags = (read_mode ? 0 : SPI_DEVICE_NO_DUMMY),
        .queue_size = ILI9341_TX_QUEUE_DEPTH + 1,
    };

    esp_err_t ret = spi_bus_attach(lcd->bus, &dev_config, lcd->name, &lcd->client);
    if (ret == ESP_OK) {
        lcd->spi_freq_hz = freq_hz;
        lcd->read_mode = read_mode;
    }
    return ret;
}

esp_err_t ili9341_init(ili9341_t *lcd)
{
    esp_err_t ret;
    if (!lcd) {
        ESP_LOGE(TAG, "LCD pointer is NULL");
        return ESP_ERR_INVALID_ARG;
    }
    if (!lcd->bus) {
        ESP_LOGE(TAG, "LCD bus pointer is NULL");
        return ESP_ERR_INVALID_ARG;
    }
    if (!lcd->spi_freq_hz) {
        ESP_LOGE(TAG, "LCD spi_freq_hz is 0");
        return ESP_ERR_INVALID_ARG;
    }
    if (lcd->cs_pin < 0 || lcd->dc_pin < 0) {
        ESP_LOGE(TAG, "LCD cs_pin or dc_pin is negative");
        return ESP_ERR_INVALID_ARG;
    }

    lcd->pending_trans = 0;
    lcd->bus_acquired = false;
    lcd->client = NULL;

    // === GPIO ===
    ESP_LOGI(TAG, "GPIO: DC = %d; RST = %d; CS = %d", lcd->dc_pin, lcd->rst_pin, lcd->cs_pin);
    uint64_t pin_mask = (1ULL << lcd->dc_pin) | (1ULL << lcd->cs_pin);
    if (lcd->rst_pin >= 0) {
        pin_mask |= (1ULL << lcd->rst_pin);
    }
    gpio_config_t io_conf = {
        .mode = GPIO_MODE_OUTPUT,
        .pin_bit_mask = pin_mask,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_DISABLE
    };
    ret = gpio_config(&io_conf);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to configure GPIOs: %s", esp_err_to_name(ret));
        return ret;
    }

    ili9341_hw_reset(lcd);

    lcd->width = lcd->init_width;
    lcd->height = lcd->init_height;

    // === SPI Device Attach ===
    ret = ili9341_set_spi_freq(lcd, lcd->spi_freq_hz, lcd->read_mode);
    if (ret != ESP_OK) {
        return ret;
    }

    ili9341_initSequence(lcd);

    const char *host_name = "Unknown";
    switch (lcd->bus->host) {
        case SPI1_HOST: host_name = "SPI1_HOST"; break;
        case SPI2_HOST: host_name = "SPI2_HOST"; break;
        case SPI3_HOST: host_name = "SPI3_HOST"; break;
        default:        host_name = "Unknown";   break;
    }
    ESP_LOGI(TAG, "\"%s\" init on %s, CS=%d (chunk=%u B)",
             lcd->name, host_name, lcd->cs_pin, (unsigned)ili9341_chunk_bytes(lcd));

    return ESP_OK;
}

void ili9341_setWindow(ili9341_t *lcd, uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    uint8_t col_data[4] = { (uint8_t)(x0 >> 8), (uint8_t)(x0 & 0xFF), (uint8_t)(x1 >> 8), (uint8_t)(x1 & 0xFF) };
    uint8_t page_data[4] = { (uint8_t)(y0 >> 8), (uint8_t)(y0 & 0xFF), (uint8_t)(y1 >> 8), (uint8_t)(y1 & 0xFF) };
    ili9341_writeCmdData(lcd, ILI9341_COL_ADDR_SET, col_data, sizeof(col_data));
    ili9341_writeCmdData(lcd, ILI9341_PAGE_ADDR_SET, page_data, sizeof(page_data));
}

void ili9341_setRotation(ili9341_t *lcd, lcd_rotation_t rotation)
{
    uint8_t madctl = 0;
    rotation = rotation % 4;
    switch (rotation) {
        case ILI9341_ROTATION_0:
            madctl = ILI9341_MADCTL_MX | ILI9341_MADCOLOR;
            lcd->width = lcd->init_width;
            lcd->height = lcd->init_height;
            break;
        case ILI9341_ROTATION_1:
            madctl = ILI9341_MADCTL_MV | ILI9341_MADCOLOR;
            lcd->width = lcd->init_height;
            lcd->height = lcd->init_width;
            break;
        case ILI9341_ROTATION_2:
            madctl = ILI9341_MADCTL_MY | ILI9341_MADCOLOR;
            lcd->width = lcd->init_width;
            lcd->height = lcd->init_height;
            break;
        case ILI9341_ROTATION_3:
            madctl = ILI9341_MADCTL_MX | ILI9341_MADCTL_MY | ILI9341_MADCTL_MV | ILI9341_MADCOLOR;
            lcd->width = lcd->init_height;
            lcd->height = lcd->init_width;
            break;
    }
    ili9341_writeCmdData(lcd, ILI9341_MEM_ADDR_CTRL, &madctl, 1);
    lcd->rotation = rotation;

    const char *rotation_str[] = {"0°", "90°", "180°", "270°"};
    ESP_LOGI(TAG, "\"%s\" rotation set to %s: width = %d; height = %d",
             lcd->name, rotation_str[rotation], lcd->width, lcd->height);
}

esp_err_t ili9341_read_reg(ili9341_t *lcd, uint8_t reg, uint8_t *out, size_t rx_bytes)
{
    if (!lcd || !lcd->client || !out || rx_bytes == 0 || rx_bytes > 4) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t err = ili9341_waitFrameDone(lcd);
    if (err != ESP_OK) {
        return err;
    }

    err = spi_device_acquire_bus(lcd->client->handle, portMAX_DELAY);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to acquire SPI bus for reg 0x%02X: %s", reg, esp_err_to_name(err));
        return err;
    }

    spi_transaction_t cmd_t = {
        .length = 8,
        .flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_CS_KEEP_ACTIVE,
        .tx_data = { reg },
        .user = ILI9341_USER_DC(lcd->dc_pin, 0),
    };
    err = spi_device_polling_transmit(lcd->client->handle, &cmd_t);
    if (err == ESP_OK) {
        spi_transaction_t data_t = {
            .length = rx_bytes * 8,
            .rxlength = rx_bytes * 8,
            .flags = SPI_TRANS_USE_RXDATA,
            .user = ILI9341_USER_DC(lcd->dc_pin, 1),
        };
        err = spi_device_polling_transmit(lcd->client->handle, &data_t);
        if (err == ESP_OK) {
            memcpy(out, data_t.rx_data, rx_bytes);
        }
    }

    spi_device_release_bus(lcd->client->handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "read_reg(0x%02X) failed: %s", reg, esp_err_to_name(err));
    }
    return err;
}

void ili9341_log_diag(ili9341_t *lcd)
{
    static const struct {
        uint8_t reg;
        const char *name;
    } regs[] = {
        { ILI9341_READ_POWER_MODE,      "RDDPM"     },
        { ILI9341_READ_MADCTL,          "RDDMADCTL" },
        { ILI9341_READ_PIXEL_FORMAT,    "RDDCOLMOD" },
        { ILI9341_READ_SELF_DIAGNOSTIC, "RDDSDR"    },
    };

    for (size_t i = 0; i < sizeof(regs) / sizeof(regs[0]); ++i) {
        uint8_t val = 0;
        if (ili9341_read_reg(lcd, regs[i].reg, &val, 1) == ESP_OK) {
            ESP_LOGI(TAG, "%-9s (0x%02X): %02X", regs[i].name, regs[i].reg, val);
        }
    }
}

