# ST7735S + LVGL 移植踩坑总结

目标：ESP32 (ESP-IDF v6.1) + 1.8" ST7735S (128×160) + LVGL 9.6
参考实现：`D:\nrf_doc\peripheral_lvgl`（nRF52832 / Zephyr，同一块屏）

---

## 一、编译与工程结构

| # | 现象 | 原因 | 修法 |
|---|---|---|---|
| 1 | `lcd/` 里 4 个文件从未参与编译 | 目录不在组件搜索路径里 | 根 `CMakeLists.txt` 加 `set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/lcd")` |
| 2 | `undefined reference to lcd_init` | 组件没被 `main` 引用，链接器整包回收 | `main/CMakeLists.txt` 加 `REQUIRES lcd` |
| 3 | `fatal error: lvgl/lvgl.h: No such file` | LVGL 9 的 `INCLUDE_DIRS` 是组件根目录，头文件就叫 `lvgl.h`，没有 `lvgl/` 这一层 | 改成 `#include "lvgl.h"` |
| 4 | `fatal error: lv_port_disp_template.h` | 模板文件改名后 `.c` 里的 include 没跟着改 | 改为 `lv_port_disp.h` / `lv_port_indev.h` |
| 5 | `implicit declaration of lcd_write_data_bulk` | 函数定义了但头文件没声明 | 在 `lcd.h` 补声明 |
| 6 | `implicit declaration of mouse_get_xy` | 键盘模板里没有鼠标函数（这是 pointer 模板的） | 删除该调用 |
| 7 | `#warning MY_DISP_HOR_RES` 被当成错误 | IDF 默认 `-Werror`，模板的 `#warning` 变成编译失败 | 按实际分辨率定义 `128` / `160` |
| 8 | `implicit declaration of portMAX_DELAY` | `spi.c` 缺 FreeRTOS 头文件 | 加 `#include "freertos/FreeRTOS.h"` |
| 9 | `lcd.c` 缺 `delay_ms`，且 `vTaskDelay` 未声明 | 函数本来就没实现；只包含 `FreeRTOS.h` 不够 | 补 `#include "freertos/task.h"` 并实现 `delay_ms()` |
| 10 | 组件看不到 LVGL 头文件 | `REQUIRES` 里没有 `lvgl` | `lcd/CMakeLists.txt` 的 `REQUIRES` 加 `lvgl` |

**要点**：头文件对外公开的依赖（`lcd.h` 里 include 了 `driver/gpio.h`）必须放 `REQUIRES`，不能放 `PRIV_REQUIRES`，否则引用方找不到头文件。

---

## 二、SPI 驱动（ESP-IDF 特有）

| # | 现象 | 原因 | 修法 |
|---|---|---|---|
| 11 | 花屏，每个像素颜色都不同 | 请求 60 MHz，但 ESP32 SPI 时钟源是 80 MHz APB **只能整数分频**，实际取到 40 MHz，远超 ST7735S 上限（62.5 ns ≈ 16 MHz） | 降到 **8 MHz**（与 Zephyr 参考工程 `mipi-max-frequency = <8000000>` 一致） |
| 12 | `spi_master: polling can't get buslock` ×4 | `SPI_TRANS_CS_KEEP_ACTIVE` **必须在总线已被 `spi_device_acquire_bus()` 锁住期间**才合法（`spi_master.c` 的 `spi_device_polling_start` 会校验），否则返回 `ESP_ERR_INVALID_ARG` | 见 #13：干脆不用这套机制 |
| 13 | CS 需要跨多个事务保持，但 SPI 驱动的锁语义很绕 | `spi_device_acquire_bus()` 与 `polling_transmit` 组合容易用错（取锁后立刻释放、未锁总线就发带标志的事务，都失败） | **绕开驱动**：`.spics_io_num = -1`，CS 用普通 GPIO 自己拉（`spi_lcd_begin()` / `spi_lcd_end()`） |
| 14 | 单发命令必须逐个字节一次事务 | 初始化时每个命令+每个参数各一次 SPI 事务，CS 抖动几十次 | 改成 `spi_lcd_cmd(cmd, params[], len)`，**一条命令 + 它的参数 = 一个事务** |
| 15 | DC 电平在传输结束后才翻转 | 原 `lcd_write_cmd()` 先发数据再 `LCD_DC_Set()` | DC 必须**在传输开始前**设置好 |

---

## 三、ST7735S 面板特性（核心）

| # | 现象 | 原因 | 修法 |
|---|---|---|---|
| 16 | **花屏：每个像素颜色都不同** | **ST7735S 每次写像素前必须重发 COLMOD(0x3A)**，否则退回默认像素格式。Zephyr 有专门提交说明此事（`drivers: display: st7735r: support ST7735S`），ST7735**R** 不需要，所以网上例程大多没有这句 | 写像素前在**同一个 CS 周期内**发 `0x3A` + `0x05` |
| 17 | 按钮边缘锯齿状撕裂、文字乱码、右侧黑带 | **窗口像素数 ≠ 送入的像素数**：`disp_flush` 传 `area->x2 + 1`，窗口函数内部又 `+2`，窗口变成 130×10 而数据只有 128×10，地址计数器每行错位并累积 | 窗口端点与 `area` 严格一致（都是包含端点），删除那个"结束坐标+1"的反直觉接口 |
| 18 | 整体颜色反色（黑↔白、红↔青） | 初始化里**少发 `0x20` (Display Inversion Off)**，面板停在默认的反转状态。Zephyr 驱动有这条，本工程漏了 | 初始化末尾补 `0x20`，并补 `0x13` (Normal Display Mode On) |
| 19 | LVGL 内容绿蓝互换，`LCD_Fill` 却正常 | **两条路径字节序不一致**：LVGL 的 `lv_color_t` 位域是 `{blue,green,red}`（`LV_COLOR_MAKE(r8,g8,b8) {b8,g8,r8}`），小端机上缓冲为**低字节在前** `00 F8`；面板实际需要**高字节在前** `F8 00` | `disp_flush` 里对 LVGL 缓冲做**字节交换**（`LCD_Fill` 本来写的就是高字节在前，无需改） |
| 20 | 红蓝互换（红显示成黄/蓝） | `MADCTL` 的 BGR 位（`0x08`）取值不当 | 本模块实测用 **`MADCTL = 0xC0`**（MX\|MY，**BGR=0**）；置 BGR 位反而红蓝互换 |
| 21 | 屏幕右侧/边缘残留黑边 | 控制器 RAM 是 **132×162**，可视区 128×160，需偏移跳过不可见区 | `g_x_offset = 2`、`g_y_offset = 1`（在窗口函数里加） |

**排查方法**：颜色问题一定要**隔离变量**。`MADCTL(BGR)` 和字节序都会影响通道映射，同时改动时观测结果会互相抵消。最后是靠"2×2 组合矩阵自检"（4 轮，每轮上红下蓝）一次性定案的。

---

## 四、内存与任务

| # | 现象 | 原因 | 修法 |
|---|---|---|---|
| 22 | 反复复位，`stack overflow in task main` | `CONFIG_ESP_MAIN_TASK_STACK_SIZE` 默认 **3584** 字节，LVGL 渲染链路（`lv_timer_handler` → 重绘 → 绘制）栈开销很大 | 提到 **8192**（同时写进 `sdkconfig.defaults`，否则 reconfigure 会被覆盖）。Zephyr 参考工程同样因此把 `CONFIG_MAIN_STACK_SIZE` 加到 8192 |
| 23 | 初始化失败时变成反复复位，看不到原因 | `ESP_ERROR_CHECK()` 直接 abort | 改为判断返回值 + 打印错误码 |

---

## 五、LVGL 使用注意

| # | 现象 | 原因 | 修法 |
|---|---|---|---|
| 24 | 按钮"看不见" | LVGL 默认主题是**浅色模式**，屏幕背景 `LIGHT_COLOR_SCR` 和按钮 `color_grey` 都是浅灰，对比度极低 | 显式设置 `bg_color` / `text_color` |
| 25 | `lv_button` 上没文字 | 按钮是容器，不会自动生成标签 | 手动 `lv_label_create(button)` + `lv_obj_center()` |
| 26 | 首次绘制前屏幕是随机彩色 | LVGL 只写脏区域，未被绘制的像素保留面板上电随机值 | 初始化后先 `LCD_Fill()` 清一次屏 |
| 27 | `lv_conf.h` 找不到 | 走 Kconfig 集成时不需要它，`CONFIG_LV_*` 全在 `sdkconfig` 里 | 无需创建 `lv_conf.h` |

---

## 六、引脚冲突（未解决，需按实际接线确认）

`spi.h` 里 LCD 的定义与 `main.c` 早期版本冲突：

| 引脚 | LCD 用途 | main.c 早期用途 |
|---|---|---|
| GPIO 13 | `LCD_SDA`（SPI MOSI） | LED |
| GPIO 27 | `LCD_CS` | 按键中断 |

`gpio_config()` 会重新配置引脚，**谁后初始化谁生效**。当前 `main.c` 已不再使用这两个引脚，故无冲突；若后续要加 LED/按键，需另选空闲引脚（可用：18、19、21、22、23、32、33）。

---

## 七、最终配置速查

| 项目 | 值 |
|---|---|
| SPI 时钟 | `8000000`（8 MHz） |
| SPI 模式 | `mode = 0`，`spics_io_num = -1`（CS 手动 GPIO 控制） |
| MADCTL (0x36) | `0xC0`（MX\|MY，BGR=0） |
| COLMOD (0x3A) | `0x05`，且**每次写像素前重发** |
| 反转 | 发 `0x20`（INV_OFF） |
| 视频内存窗口偏移 | x +2，y +1 |
| 像素字节序 | 高字节在前（`F8 00`）；LVGL 缓冲需在 `disp_flush` 里交换 |
| main 任务栈 | 8192 |
| 分辨率 | 128×160 |
