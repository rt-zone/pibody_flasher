idf_component_register(
    SRCS "main.c" "board.c" "ui.c" "flasher.c" "registry.c" "logstore.c" "stats.c" "touch.c" "clock.c"
    INCLUDE_DIRS "."
    REQUIRES usb esp_lcd esp_lcd_spd2010 esp_driver_i2c esp_driver_spi esp_driver_gpio
             esp_driver_usb_serial_jtag esp_partition nvs_flash mbedtls esp_timer)

# `idf.py flash` also writes the Pico image into its own partition.
set(PICO_IMG "${PROJECT_DIR}/image/pico_img.bin")
if(EXISTS ${PICO_IMG})
    esptool_py_flash_to_partition(flash "pico_img" "${PICO_IMG}")
else()
    message(WARNING "image/pico_img.bin is missing: run tools/make_image.py first")
endif()
