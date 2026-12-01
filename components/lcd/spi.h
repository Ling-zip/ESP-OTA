#ifndef SPI_H
#define SPI_H

#include <stdbool.h>
#include "driver/spi_master.h"   //spi_device_handle_t 定义在这里

#define LCD_SCL 14
#define LCD_SDA 13
#define LCD_RES 25
#define LCD_DC  26
#define LCD_CS  27

extern spi_device_handle_t spi_device_handler;

//CS 由普通 GPIO 手动控制（spics_io_num = -1），不需要 SPI 驱动的锁机制
esp_err_t spi_lcd_init(void);
void spi_lcd_begin(void);                                                  //CS 拉低并保持
void spi_lcd_end(void);                                                    //抬 CS
void spi_lcd_cmd(uint8_t cmd, const uint8_t *params, uint32_t param_len);  //发命令+参数
void spi_lcd_write_cmd_ex(uint8_t cmd);                                    //仅在 begin/end 之间用
void spi_lcd_write_data_ex(uint8_t * p_data, uint32_t len);

#endif
