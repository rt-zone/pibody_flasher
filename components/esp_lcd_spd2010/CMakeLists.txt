# Copied from Waveshare's 1.46inch-Touch-LCD-Module demo (Espressif, Apache-2.0).
idf_component_register(SRCS "esp_lcd_spd2010.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_lcd driver)
