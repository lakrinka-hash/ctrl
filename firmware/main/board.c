/**
 * @file board.c
 * @brief Hardware board initialization for ESP32-S3 ctrl_project
 */

#include "driver/gpio.h"
#include "esp_log.h"
#include "sdkconfig.h"

#include "board.h"

static const char *TAG = "board";

static spi_bus_t s_sdcard_bus = {
    .spi_miso_pin = CONFIG_APP_SDCARD_MISO_PIN,
    .spi_mosi_pin = CONFIG_APP_SDCARD_MOSI_PIN,
    .spi_sclk_pin = CONFIG_APP_SDCARD_SCLK_PIN,
    .host = CONFIG_APP_SDCARD_HOST,
    .max_transfer_sz = 4096,
};

static spi_bus_t s_lcd_bus = {
    .spi_miso_pin = CONFIG_APP_LCD_MISO_PIN,
    .spi_mosi_pin = CONFIG_APP_LCD_MOSI_PIN,
    .spi_sclk_pin = CONFIG_APP_LCD_SCLK_PIN,
    .host = CONFIG_APP_LCD_HOST,
    .max_transfer_sz = ILI9341_MAX_HW_CHUNK_BYTES,
};

static i2c_master_bus_handle_t s_i2c_bus = NULL;

static void board_config_cs_high(uint64_t mask)
{
    if (mask == 0) {
        return;
    }
    gpio_config_t cs_conf = {
        .mode = GPIO_MODE_OUTPUT,
        .pin_bit_mask = mask,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&cs_conf);
}

static void board_deselect_all_cs(void)
{
    uint64_t mask = 0;
    if (CONFIG_APP_SDCARD_CS1_PIN >= 0) mask |= (1ULL << CONFIG_APP_SDCARD_CS1_PIN);
    if (CONFIG_APP_SDCARD_CS2_PIN >= 0) mask |= (1ULL << CONFIG_APP_SDCARD_CS2_PIN);
    if (CONFIG_APP_TOUCH_CS_PIN >= 0)   mask |= (1ULL << CONFIG_APP_TOUCH_CS_PIN);
    board_config_cs_high(mask);

    if (CONFIG_APP_SDCARD_CS1_PIN >= 0) gpio_set_level(CONFIG_APP_SDCARD_CS1_PIN, 1);
    if (CONFIG_APP_SDCARD_CS2_PIN >= 0) gpio_set_level(CONFIG_APP_SDCARD_CS2_PIN, 1);
    if (CONFIG_APP_TOUCH_CS_PIN >= 0)   gpio_set_level(CONFIG_APP_TOUCH_CS_PIN, 1);
}

static void board_backlight_init(void)
{
    if (CONFIG_APP_LCD_LED_PIN < 0) {
        return;
    }
    gpio_config_t led_conf = {
        .mode = GPIO_MODE_OUTPUT,
        .pin_bit_mask = (1ULL << CONFIG_APP_LCD_LED_PIN),
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&led_conf);
    gpio_set_level(CONFIG_APP_LCD_LED_PIN, 0);
}

void board_lcd_set_backlight(bool on)
{
    if (CONFIG_APP_LCD_LED_PIN < 0) {
        return;
    }
    gpio_set_level(CONFIG_APP_LCD_LED_PIN, on ? 1 : 0);
    ESP_LOGI(TAG, "LCD backlight (GPIO=%d) turned %s", CONFIG_APP_LCD_LED_PIN, on ? "ON" : "OFF");
}

static esp_err_t board_i2c_init(void)
{
    i2c_master_bus_config_t bus_config = {
        .i2c_port = -1,
        .sda_io_num = CONFIG_APP_RTC_SDA_PIN,
        .scl_io_num = CONFIG_APP_RTC_SCL_PIN,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t ret = i2c_new_master_bus(&bus_config, &s_i2c_bus);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "I2C bus init ok (SDA=%d, SCL=%d)",
                 bus_config.sda_io_num, bus_config.scl_io_num);
    } else {
        ESP_LOGE(TAG, "I2C bus init failed: %s", esp_err_to_name(ret));
    }
    return ret;
}

esp_err_t board_init(board_t *board)
{
    if (!board) {
        return ESP_ERR_INVALID_ARG;
    }

    board->sdcard_bus = NULL;
    board->lcd_bus = NULL;
    board->i2c_bus = NULL;

    board_deselect_all_cs();
    board_backlight_init();

    esp_err_t ret = spi_bus_init(&s_sdcard_bus);
    if (ret == ESP_OK) {
        board->sdcard_bus = &s_sdcard_bus;
    } else {
        ESP_LOGE(TAG, "SD card SPI bus init failed: %s", esp_err_to_name(ret));
    }

    ret = spi_bus_init(&s_lcd_bus);
    if (ret == ESP_OK) {
        if (CONFIG_APP_LCD_MISO_PIN >= 0) {
            gpio_set_pull_mode(CONFIG_APP_LCD_MISO_PIN, GPIO_PULLUP_ONLY);
        }
        board->lcd_bus = &s_lcd_bus;
    } else {
        ESP_LOGE(TAG, "LCD SPI bus init failed: %s", esp_err_to_name(ret));
    }

    ret = board_i2c_init();
    if (ret == ESP_OK) {
        board->i2c_bus = s_i2c_bus;
    }

    return ESP_OK;
}

void board_fill_lcd_cfg(const board_t *board, ili9341_t *lcd)
{
    *lcd = (ili9341_t) {
        .name = "ILI9341",
        .dc_pin = CONFIG_APP_LCD_DC_PIN,
        .rst_pin = CONFIG_APP_LCD_RST_PIN,
        .cs_pin = CONFIG_APP_LCD_CS_PIN,
        .init_width = BOARD_LCD_WIDTH,
        .init_height = BOARD_LCD_HEIGHT,
        .spi_freq_hz = BOARD_LCD_INIT_FREQ_HZ,
        .read_mode = true,
        .bus = board ? board->lcd_bus : NULL,
    };
}

esp_err_t board_fill_sd_cfg(const board_t *board, uint8_t slot, sdcard_t *sd)
{
    if (!board || !board->sdcard_bus || !sd) {
        return ESP_ERR_INVALID_ARG;
    }

    switch (slot) {
        case 1:
            *sd = (sdcard_t) {
                .label = "SD1",
                .host = board->sdcard_bus->host,
                .cs_pin = CONFIG_APP_SDCARD_CS1_PIN,
                .mount_point = "/sd1",
                .max_freq_khz = 20000,
                .max_files = 4,
            };
            return ESP_OK;
        case 2:
            *sd = (sdcard_t) {
                .label = "SD2",
                .host = board->sdcard_bus->host,
                .cs_pin = CONFIG_APP_SDCARD_CS2_PIN,
                .mount_point = "/sd2",
                .max_freq_khz = 20000,
                .max_files = 4,
            };
            return ESP_OK;
        default:
            return ESP_ERR_INVALID_ARG;
    }
}

int board_i2c_scan(i2c_master_bus_handle_t bus, uint8_t *addrs, size_t max_addrs)
{
    if (!bus) {
        return 0;
    }
    ESP_LOGI(TAG, "Scanning I2C bus (0x03..0x77)...");
    int found = 0;
    for (uint16_t addr = 0x03; addr <= 0x77; ++addr) {
        if (i2c_master_probe(bus, addr, 50) == ESP_OK) {
            ESP_LOGI(TAG, "  I2C device found at 0x%02X", (unsigned)addr);
            if (addrs && (size_t)found < max_addrs) {
                addrs[found] = (uint8_t)addr;
            }
            found++;
        }
    }
    ESP_LOGI(TAG, "I2C scan done: %d device(s) found.", found);
    return found;
}
