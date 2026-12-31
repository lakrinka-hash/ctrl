idf_component_register(
    SRCS
        "board.c"
        "main.c"

    INCLUDE_DIRS
        "."

    REQUIRES

    PRIV_REQUIRES
        esp_driver_gpio
        esp_driver_i2c
        spi_bus
        ili9341_drv
        gfx
        sdcard
        sd_mirror
        rtc_ds1307
)
