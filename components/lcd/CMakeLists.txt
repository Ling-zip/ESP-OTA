# lcd 组件：组件名即文件夹名，其他组件用 REQUIRES lcd 引用。
# lcd.h 里 include 了 driver/gpio.h，spi.h 里用了 spi_device_handle_t，
# 头文件对外公开，所以这两个依赖必须放 REQUIRES 而不是 PRIV_REQUIRES。
idf_component_register(SRCS 
                            "lcd.c" 
                            "spi.c"
                            "lv_port_disp.c"
                            "lv_port_indev.c"
                            
                       INCLUDE_DIRS 
                            "."

                       REQUIRES lvgl esp_driver_spi esp_driver_gpio)
