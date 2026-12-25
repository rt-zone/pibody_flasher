#include "board.h"

#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_spd2010.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "ui.h"

static const char *TAG = "board";

#define PIN_BOOT 0
#define PIN_KEY_PWR 6
#define PIN_BAT_CONTROL 7
#define PIN_SDA 11
#define PIN_SCL 10
#define PIN_BL 5
#define PIN_LCD_SCK 40
#define PIN_LCD_D0 46
#define PIN_LCD_D1 45
#define PIN_LCD_D2 42
#define PIN_LCD_D3 41
#define PIN_LCD_CS 21

// TCA9554 expander: EXIO1 (P0) is touch reset, EXIO2 (P1) is panel reset.
#define EXIO_ADDR 0x20
#define EXIO_REG_OUT 0x01
#define EXIO_REG_DIR 0x03  // bit clear = output
#define EXIO_RESETS 0x03

#define STRIP_ROWS 32
#define STRIP_BYTES (UI_W * STRIP_ROWS * 2)

static esp_lcd_panel_handle_t s_panel;
static SemaphoreHandle_t s_done;
static uint8_t *s_strip;
static i2c_master_bus_handle_t s_bus;

void board_power_hold(void)
{
    gpio_set_level(PIN_BAT_CONTROL, 1);
    gpio_config_t out = {.pin_bit_mask = BIT64(PIN_BAT_CONTROL), .mode = GPIO_MODE_OUTPUT};
    gpio_config(&out);
    gpio_set_level(PIN_BAT_CONTROL, 1);
    gpio_config_t in = {
        .pin_bit_mask = BIT64(PIN_KEY_PWR) | BIT64(PIN_BOOT),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&in);
}

void board_power_off(void) { gpio_set_level(PIN_BAT_CONTROL, 0); }
bool board_key_pwr(void) { return gpio_get_level(PIN_KEY_PWR) == 0; }
bool board_key_boot(void) { return gpio_get_level(PIN_BOOT) == 0; }

static bool strip_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *e, void *ctx)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_done, &woken);
    return woken == pdTRUE;
}

esp_err_t board_i2c_add(uint8_t addr, i2c_master_dev_handle_t *dev)
{
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = 100000,
    };
    return s_bus ? i2c_master_bus_add_device(s_bus, &cfg, dev) : ESP_ERR_INVALID_STATE;
}

static esp_err_t panel_reset(void)
{
    i2c_master_bus_config_t cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = PIN_SDA,
        .scl_io_num = PIN_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&cfg, &s_bus), TAG, "i2c");
    i2c_master_dev_handle_t dev;
    ESP_RETURN_ON_ERROR(board_i2c_add(EXIO_ADDR, &dev), TAG, "expander");
    const uint8_t low[] = {EXIO_REG_OUT, (uint8_t)~EXIO_RESETS};
    const uint8_t dir[] = {EXIO_REG_DIR, (uint8_t)~EXIO_RESETS};
    const uint8_t high[] = {EXIO_REG_OUT, 0xFF};
    ESP_RETURN_ON_ERROR(i2c_master_transmit(dev, low, 2, 100), TAG, "expander");
    ESP_RETURN_ON_ERROR(i2c_master_transmit(dev, dir, 2, 100), TAG, "expander");
    vTaskDelay(pdMS_TO_TICKS(50));
    ESP_RETURN_ON_ERROR(i2c_master_transmit(dev, high, 2, 100), TAG, "expander");
    vTaskDelay(pdMS_TO_TICKS(120));
    return ESP_OK;
}

esp_err_t board_lcd_init(void)
{
    ESP_RETURN_ON_ERROR(panel_reset(), TAG, "panel reset");
    s_done = xSemaphoreCreateBinary();
    s_strip = heap_caps_malloc(STRIP_BYTES, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    ESP_RETURN_ON_FALSE(s_done && s_strip, ESP_ERR_NO_MEM, TAG, "strip");

    spi_bus_config_t bus = {
        .sclk_io_num = PIN_LCD_SCK,
        .data0_io_num = PIN_LCD_D0,
        .data1_io_num = PIN_LCD_D1,
        .data2_io_num = PIN_LCD_D2,
        .data3_io_num = PIN_LCD_D3,
        .data4_io_num = -1,
        .data5_io_num = -1,
        .data6_io_num = -1,
        .data7_io_num = -1,
        .max_transfer_sz = STRIP_BYTES,
        .flags = SPICOMMON_BUSFLAG_MASTER,
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO), TAG, "spi");
    esp_lcd_panel_io_spi_config_t io_cfg = {
        .cs_gpio_num = PIN_LCD_CS,
        .dc_gpio_num = -1,
        .spi_mode = 0,
        .pclk_hz = 40 * 1000 * 1000,
        .trans_queue_depth = 4,
        .on_color_trans_done = strip_done,
        .lcd_cmd_bits = 32,
        .lcd_param_bits = 8,
        .flags.quad_mode = true,
    };
    esp_lcd_panel_io_handle_t io;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io_cfg, &io), TAG, "io");
    spd2010_vendor_config_t vendor = {.flags.use_qspi_interface = 1};
    esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = -1,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config = &vendor,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_spd2010(io, &panel_cfg, &s_panel), TAG, "panel");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "panel");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "panel");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(s_panel, true), TAG, "panel");

    gpio_config_t bl = {.pin_bit_mask = BIT64(PIN_BL), .mode = GPIO_MODE_OUTPUT};
    gpio_config(&bl);
    gpio_set_level(PIN_BL, 1);
    return ESP_OK;
}

void board_lcd_draw(const uint16_t *fb)
{
    if (!s_panel) {
        return;
    }
    for (int y = 0; y < UI_H; y += STRIP_ROWS) {
        int rows = UI_H - y < STRIP_ROWS ? UI_H - y : STRIP_ROWS;
        memcpy(s_strip, fb + y * UI_W, rows * UI_W * 2);
        if (esp_lcd_panel_draw_bitmap(s_panel, 0, y, UI_W, y + rows, s_strip) == ESP_OK) {
            xSemaphoreTake(s_done, pdMS_TO_TICKS(500));
        }
    }
}
