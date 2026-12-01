# 组件名 = 文件夹名 = esp_lvgl
# 不要叫 lvgl：那会和 Component Manager 下载的托管组件 lvgl 重名，CMake 报冲突
#
# REQUIRES 里放本组件公开依赖的组件：
#   lvgl      —— esp_lvgl.c 里 #include "lvgl.h"
#   lcd       —— esp_lvgl.c 里 #include "lv_port_disp.h" / "lcd.h" / "spi.h"
#   esp_timer —— 用到 esp_timer_create / esp_timer_start_periodic
idf_component_register(SRCS "esp_lvgl.c" "esp_lvgl_evt.c"
                       INCLUDE_DIRS "."
                       REQUIRES lvgl lcd esp_timer)
