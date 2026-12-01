#include "spi.h"
#include "stdint.h"
#include <stdio.h>
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"

spi_device_handle_t spi_device_handler;

//CS 由 gpio_set_level(LCD_CS, ...) 手动控制，驱动不管 CS
static void lcd_cs(int level)
{
    gpio_set_level(LCD_CS, level);
}

//把一段缓冲区发出去。is_cmd=1 时 DC=0（命令），否则 DC=1（数据）
static void lcd_send(const uint8_t * data, uint32_t len, bool is_cmd)
{
    if (len == 0)
    {
        return;
    }

    gpio_set_level(LCD_DC, is_cmd ? 0 : 1);

    spi_transaction_t t = {
        .length = len * 8,
        .tx_buffer = data,
    };
    spi_device_polling_transmit(spi_device_handler, &t);
}

esp_err_t spi_lcd_init(void)
{
    esp_err_t err_code;

    //CS 用普通 GPIO 手动控制，所以这里要配成输出
    gpio_config_t cs_cfg = {
        .intr_type = GPIO_INTR_DISABLE,
        .mode = GPIO_MODE_OUTPUT,
        .pin_bit_mask = 1ull << LCD_CS,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .pull_up_en = GPIO_PULLUP_DISABLE,
    };
    gpio_config(&cs_cfg);
    lcd_cs(1);

    spi_bus_config_t buscfg = {
        .sclk_io_num = LCD_SCL,
        .mosi_io_num = LCD_SDA,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 128 * 160 * sizeof(uint16_t),
    };

    err_code = spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO);
    ESP_ERROR_CHECK(err_code);

    spi_device_interface_config_t spi_device_cfg = {
        .clock_source = SPI_CLK_SRC_DEFAULT,
        .clock_speed_hz = 60000000, //与 Zephyr 参考工程一致，先保证能显示再提速
        .mode = 0,
        .queue_size = 1,
        .spics_io_num = -1, //关键：交给驱动管 CS 会限制多段传输，这里自己拉
    };

    err_code = spi_bus_add_device(SPI2_HOST, &spi_device_cfg, &spi_device_handler);
    return err_code;
}

//一段连续操作期间把 CS 拉低并保持，中途不抬起，拉低片选
void spi_lcd_begin(void)
{
    lcd_cs(0);
}

void spi_lcd_end(void)
{
    lcd_cs(1);
}

//发命令或参数数据（初始化用，自己管 CS）
void spi_lcd_cmd(uint8_t cmd, const uint8_t * params, uint32_t param_len)
{
    lcd_cs(0);
    lcd_send(&cmd, 1, true);
    if (params != NULL && param_len > 0)
    {
        lcd_send(params, param_len, false);
    }
    lcd_cs(1);
}

//保持 CS 状态下发命令 / 数据（调用前先 spi_lcd_begin()）
void spi_lcd_write_cmd_ex(uint8_t cmd)
{
    lcd_send(&cmd, 1, true);
}

void spi_lcd_write_data_ex(uint8_t * p_data, uint32_t len)
{
    lcd_send(p_data, len, false);
}
