#include "lcd.h"
#include "spi.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define MS_TO_TICKS(ms) pdMS_TO_TICKS(ms)

void gpio_init(void)
{
    gpio_config_t gpio_cfg = {0};

    gpio_cfg.intr_type = GPIO_INTR_DISABLE;
    gpio_cfg.mode = GPIO_MODE_OUTPUT;
    gpio_cfg.pin_bit_mask = 1ull << LCD_DC;
    gpio_cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    gpio_cfg.pull_up_en = GPIO_PULLUP_DISABLE;
    gpio_config(&gpio_cfg);

    gpio_cfg.intr_type = GPIO_INTR_DISABLE;
    gpio_cfg.mode = GPIO_MODE_OUTPUT;
    gpio_cfg.pin_bit_mask = 1ull << LCD_RES;
    gpio_cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    gpio_cfg.pull_up_en = GPIO_PULLUP_DISABLE;
    gpio_config(&gpio_cfg);
}

//写一字节命令（CS 由 spi_lcd_cmd 自己管理）
void lcd_write_cmd(uint8_t data)
{
    spi_lcd_cmd(data, NULL, 0);
}

//写一字节数据：跟在命令后面作为一个参数发出
void lcd_write_btye(uint8_t data)
{
    spi_lcd_cmd(0x00, &data, 1);
}

//写两字节数据
void lcd_write_byte2(uint16_t data)
{
    uint8_t data_buf[2];

    data_buf[0] = data >> 8;
    data_buf[1] = data & 0xFF;

    spi_lcd_begin();
    spi_lcd_write_data_ex(data_buf, 2); //RGB565 是两个字节，写 1 会让后续所有像素错位
    spi_lcd_end();
}

//列/行地址偏移。ST7735S 的 RAM 是 132x162，可视区 128x160，需要偏移跳过不可见区
uint16_t g_x_offset = 2;
uint16_t g_y_offset = 1;

//内部版：假定 CS 已经拉低（用 spi_lcd_begin() 包住，末尾接像素数据时必须用这个，
//否则窗口设置和像素数据会被拆到两个 CS 周期）
void lcd_set_window_hold(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2)
{
    uint8_t buf[2];

    spi_lcd_write_cmd_ex(0x2a); //列地址设置
    buf[0] = (x1 + g_x_offset) >> 8;
    buf[1] = (x1 + g_x_offset) & 0xFF;
    spi_lcd_write_data_ex(buf, 2);
    buf[0] = (x2 + g_x_offset) >> 8;
    buf[1] = (x2 + g_x_offset) & 0xFF;
    spi_lcd_write_data_ex(buf, 2);

    spi_lcd_write_cmd_ex(0x2b); //行地址设置
    buf[0] = (y1 + g_y_offset) >> 8;
    buf[1] = (y1 + g_y_offset) & 0xFF;
    spi_lcd_write_data_ex(buf, 2);
    buf[0] = (y2 + g_y_offset) >> 8;
    buf[1] = (y2 + g_y_offset) & 0xFF;
    spi_lcd_write_data_ex(buf, 2);

    spi_lcd_write_cmd_ex(0x2c); //储存器写
}

//设置显示窗口。x1/y1/x2/y2 都是包含端点（和 LVGL 的 area 语义一致）。
//窗口像素数必须等于随后写入的像素数，否则每行会错位（表现为边缘撕裂、黑带）
void lcd_set_window(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2)
{
    spi_lcd_begin();
    lcd_set_window_hold(x1, y1, x2, y2);
    spi_lcd_end();
}

void lcd_init(void)
{
    gpio_init();

    LCD_RES_Clr(); //复位
    vTaskDelay(MS_TO_TICKS(100));
    LCD_RES_Set();
    vTaskDelay(MS_TO_TICKS(100));

    //************* Start Initial Sequence **********//
    spi_lcd_cmd(0x11, NULL, 0);   //Sleep out
    vTaskDelay(MS_TO_TICKS(120)); //Delay 120ms
    //------------------------------------ST7735S Frame Rate-----------------------------------------//
    spi_lcd_cmd(0xB1, (const uint8_t[]){0x05, 0x3c, 0x3c}, 3);
    spi_lcd_cmd(0xB2, (const uint8_t[]){0x05, 0x3c, 0x3c}, 3);
    spi_lcd_cmd(0xB3, (const uint8_t[]){0x05, 0x3c, 0x3c, 0x05, 0x3c, 0x3c}, 6);
    //------------------------------------End ST7735S Frame Rate---------------------------------//
    spi_lcd_cmd(0xB4, (const uint8_t[]){0x03}, 1); //Dot inversion
    //------------------------------------ST7735S Power Sequence---------------------------------//
    spi_lcd_cmd(0xC0, (const uint8_t[]){0x28, 0x08, 0x04}, 3);
    spi_lcd_cmd(0xC1, (const uint8_t[]){0xc0}, 1);
    spi_lcd_cmd(0xC2, (const uint8_t[]){0x0d, 0x00}, 2);
    spi_lcd_cmd(0xC3, (const uint8_t[]){0x8d, 0x2a}, 2);
    spi_lcd_cmd(0xC4, (const uint8_t[]){0x8d, 0xee}, 2);
    //---------------------------------End ST7735S Power Sequence-------------------------------------//
    spi_lcd_cmd(0xC5, (const uint8_t[]){0x1a}, 1); //VCOM
    //MADCTL: 0x80=MY 0x40=MX 0x08=BGR。
    //本模块实测：MX|MY 且 BGR=0 时颜色正确（置 BGR 位反而导致红蓝互换）
    spi_lcd_cmd(0x36, (const uint8_t[]){0xc0}, 1);

    //------------------------------------ST7735S Gamma Sequence---------------------------------//
    spi_lcd_cmd(
        0xE0, (const uint8_t[]){0x04, 0x22, 0x07, 0x0a, 0x2e, 0x30, 0x25, 0x2a, 0x28, 0x26, 0x2e, 0x3a, 0x00, 0x01, 0x03, 0x13}, 16
    );
    spi_lcd_cmd(
        0xE1, (const uint8_t[]){0x04, 0x16, 0x06, 0x0d, 0x2d, 0x26, 0x23, 0x27, 0x27, 0x25, 0x2d, 0x3b, 0x00, 0x01, 0x04, 0x13}, 16
    );
    //------------------------------------End ST7735S Gamma Sequence-----------------------------//
    spi_lcd_cmd(0x3A, (const uint8_t[]){0x05}, 1); //65k mode

    spi_lcd_cmd(0x20, NULL, 0); //Display Inversion Off（本模块实测无需反转）

    spi_lcd_cmd(0x13, NULL, 0); //Normal Display Mode On
    spi_lcd_cmd(0x29, NULL, 0); //Display on
}

//把 len 字节像素数据连续写入当前窗口（字节序与 LVGL 缓冲一致，低字节在前）
//写像素前必须重发 COLMOD(0x3A)，这是 ST7735S 的硬性要求：不发它芯片会退回默认像素格式，
//屏幕就表现为逐像素乱色（Zephyr 驱动专门为此加过 ST7735S 支持提交）
void lcd_write_data_bulk(uint8_t * data, uint32_t len)
{
    spi_lcd_begin(); //锁总线，0x3A/0x2C/像素数据保持同一 CS

    // spi_lcd_write_cmd_ex(0x3A);             //ST7735S 必须重发 COLMOD
    // uint8_t colmod = 0x05;                  //RGB565
    // spi_lcd_write_data_ex(&colmod, 1);

    spi_lcd_write_cmd_ex(0x2C);       //储存器写
    spi_lcd_write_data_ex(data, len); //像素数据，写完自动递增地址

    spi_lcd_end();
}

//指定区域填充纯色
void LCD_Fill(uint16_t xsta, uint16_t ysta, uint16_t xend, uint16_t yend, uint16_t color)
{
    if (xend <= xsta || yend <= ysta)
    {
        return;
    }

    uint32_t total = (uint32_t)(xend - xsta) * (yend - ysta);
    static uint8_t buf[512]; //static：放 .bss，避免占用调用者栈

    spi_lcd_begin(); //整屏填充全程不抬 CS，地址才能连续递增

    lcd_set_window_hold(xsta, ysta, xend - 1, yend - 1); //窗口必须严格等于要填的像素数

    spi_lcd_write_cmd_ex(0x3A); //ST7735S 必须重发 COLMOD
    uint8_t colmod = 0x05;
    spi_lcd_write_data_ex(&colmod, 1);

    spi_lcd_write_cmd_ex(0x2C);
    for (uint32_t i = 0; i < total;)
    {
        uint32_t n = total - i;
        if (n > sizeof(buf) / 2)
        {
            n = sizeof(buf) / 2;
        }

        for (uint32_t k = 0; k < n; k++)
        {
            buf[k * 2] = color >> 8; //高字节在前（见 spi.h 顶部关于字节序的说明）
            buf[k * 2 + 1] = color & 0xFF;
        }

        spi_lcd_write_data_ex(buf, n * 2);
        i += n;
    }

    spi_lcd_end();
}
