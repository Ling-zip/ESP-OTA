#ifndef LCD_H
#define LCD_H

#include "driver/gpio.h"
#include "spi.h"

#define LCD_SCLK_Clr() gpio_set_level(LCD_SCL, 0)//scl  置0
#define LCD_SCLK_Set() gpio_set_level(LCD_SCL, 1)//     置1

#define LCD_MOSI_Clr() gpio_set_level(LCD_SDA, 0)//SDA=MOSI
#define LCD_MOSI_Set() gpio_set_level(LCD_SDA, 1)

#define LCD_RES_Clr()  gpio_set_level(LCD_RES, 0)//RES
#define LCD_RES_Set()  gpio_set_level(LCD_RES, 1)

#define LCD_DC_Clr()   gpio_set_level(LCD_DC, 0)//DC
#define LCD_DC_Set()   gpio_set_level(LCD_DC, 1)
 		     
#define LCD_CS_Clr()   gpio_set_level(LCD_CS, 0)//CS
#define LCD_CS_Set()   gpio_set_level(LCD_CS, 1)

void lcd_init(void);

void lcd_write_cmd(uint8_t data);

void lcd_set_window(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2);   //端点都包含
void lcd_set_window_hold(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2);  //需先 spi_lcd_begin()

void lcd_write_data_bulk(uint8_t *data, uint32_t len);

void LCD_Fill(uint16_t xsta, uint16_t ysta, uint16_t xend, uint16_t yend, uint16_t color);

#endif
