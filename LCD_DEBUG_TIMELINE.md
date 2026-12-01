# 屏幕调试全过程（按提问顺序）

每个阶段记录：**你提出的问题 → 当时的判断 → 根因 → 修法**。
配套文档：`LCD_DEBUG_NOTES.md`（按问题类型归类的完整清单）

---

## 阶段 1：CMake 接入 —— "修改 LCD 文件夹中的 cmake 文件，使 lcd 文件夹中的文件添加到整个工程"

**问题**：`lcd/` 目录里的文件从未被编译。

**判断**：目录不在 ESP-IDF 的组件搜索路径内。

**修法**：
- 根 `CMakeLists.txt` 加 `set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/lcd")`
- `main/CMakeLists.txt` 加 `REQUIRES lcd`
- `lcd/CMakeLists.txt` 的 `PRIV_REQUIRES` → `REQUIRES`（因为 `lcd.h` 对外 include 了 `driver/gpio.h`）

**结果**：`liblcd.a` 生成，但 ELF 里搜不到 `lcd_init`——因为没人调用，链接器整包回收。

---

## 阶段 2：LVGL 移植层接入 —— "我右添加了4个文件"（`lv_port_disp` / `lv_port_indev`）

**问题**：新加的 LVGL 移植层 + 官方模板，编译不过。

**判断**：模板改名后遗留 + LVGL 9 的路径变更。

**修法**：
- `#include "lv_port_disp_template.h"` → `"lv_port_disp.h"`（文件名早就改了）
- `#include "lvgl/lvgl.h"` → `"lvgl.h"`（LVGL 9 的 `INCLUDE_DIRS` 就是组件根目录，没有 `lvgl/` 这一层）
- 模板的 `#warning` 被 IDF 的 `-Werror` 变成编译错误 → 定义 `MY_DISP_HOR_RES/VER_RES = 128/160`
- `lcd/CMakeLists.txt` 的 `REQUIRES` 加 `lvgl`
- 补 `lcd_write_data_bulk` 等缺失的头文件声明

**顺带确认**：走 Kconfig 集成时**不需要** `lv_conf.h`，配置全在 `sdkconfig`。

---

## 阶段 3：按键扫描 —— "static uint32_t keypad_get_key(void)在这个函数中加按键扫描"

**问题**：模板里的 `keypad_get_key()` 是空函数。

**修法**：用 `key_map[]` 表把 4 个 GPIO 映射成键值 1~4，加 20ms 状态变化消抖。

**同时修掉模板遗留问题**：
- `pull_up_en = GPIO_PULLDOWN_DISABLE` —— 枚举名填错（下拉键接地的按键需要**上拉**）
- `lv_port_indev_init()` 缺返回类型（隐式 int）
- `keypad_read()` 里调了 `mouse_get_xy()`——那是鼠标模板的函数，键盘模板没有

---

## 阶段 4：花屏（第一版）—— "屏幕呈现混乱的彩色，每一个像素都不一样"

**问题**：全屏彩色噪声。

**排查路径**：
1. SPI 时钟请求 **60 MHz**，但 ESP32 的 SPI 时钟源是 80 MHz APB **只能整数分频**，实际取到 **40 MHz**
2. ST7735S 写周期 62.5 ns ≈ 上限 **16 MHz**，40 MHz 是它的 2.5 倍

**修法**：降到 **8 MHz**（对齐你 Zephyr 参考工程里的 `mipi-max-frequency = <8000000>`）。

**结果**：变成白屏——因为又暴露出 CS 机制的问题（阶段 5）。

---

## 阶段 5：白屏（第一版）—— "还是花屏" / "直接白屏 E (531) spi_master: polling can't get buslock"

**问题**：`polling can't get buslock` ×4，屏幕全白。

**根因**：这里**我自己引错了两个坑**——
- 第一次：`spi_device_acquire_bus()` 取锁后又立刻 `release_bus()`，随后才发带 `SPI_TRANS_CS_KEEP_ACTIVE` 标志的事务
- 第二次：只保留标志、删掉锁

`SPI_TRANS_CS_KEEP_ACTIVE` **必须在总线被 `spi_device_acquire_bus()` 锁住期间**才合法，否则 `spi_device_polling_start()` 返回 `ESP_ERR_INVALID_ARG`。

**修法**：**绕开驱动的锁语义**——`.spics_io_num = -1`，CS 改成普通 GPIO 自己拉（`spi_lcd_begin()` / `spi_lcd_end()`），行为完全可预测。

**同时**：把初始化的"命令+每个参数各一次事务"合并成 `spi_lcd_cmd(cmd, params[], len)`，消除 CS 抖动；并修掉 DC 在传输结束后才翻转的时序错误。

---

## 阶段 6：颜色不对（第一次）—— "颜色为什么是反色？"

**问题**：整体反色（黑↔白、红↔青）。

**根因**：`lcd_init()` **从来没发过 `0x20`（Display Inversion Off）**，面板停在默认的反转状态。Zephyr 驱动有这条命令，本工程漏了。

**修法**：初始化末尾补 `0x20`，并补 `0x13`（Normal Display Mode On）。

**参照**：对照 Zephyr `display_st7735r.c` 的完整初始化顺序逐条核对，发现只差 `0x20`、`0x13` 两条（`0x01` SWRESET 用 RES 引脚硬件复位等效）。

---

## 阶段 7：有图案但撕裂 —— 照片："有图案了，但是不是我想要的"

**问题**：屏幕出现图案，但按钮边缘呈锯齿状撕裂、文字乱码，右侧有黑带。

**根因（窗口长度错位）**：`disp_flush` 传 `area->x2 + 1`，而窗口函数内部又 `+2`，窗口被设成 **130×10** 而实际只送 **128×10** 像素。每行少填 2 像素，地址计数器逐行累积错位。

**修法**：删除那个"结束坐标+1"的反直觉接口，改成端点全部包含、与 LVGL 的 `area` 语义一致的 `lcd_set_window_hold()`。

**结果**：图案正常，但**颜色仍然不对**。

---

## 阶段 8：颜色不对（第二次）—— 三轮排查

### 8a. 拿到关键参照：Zephyr 的参数表 + 设备树

你贴出 `nrf52dk_nrf52832.overlay` 的参数表，一次性排除了 `colmod`/`invctr`/`pwctr`/分辨率等十几个变量。逐项比对后发现唯一不一致的是 **MADCTL**（你的表是 `0xC0`，代码里是 `0x00`）。

**同时**从 Zephyr 驱动源码里挖到一条更重要的信息：

```c
/* ST7735S requires repeating COLMOD for each transfer */
```

对应的上游提交说明：

> **ST7735S requires the COLMOD command be repeated as part of writing pixels, otherwise it goes back to some kind of default which is likely wrong.**

**修法**：写像素前**在同一个 CS 周期内**重发 `0x3A` + `0x05`。这是花屏问题的**真正根因**（ST7735**R** 没这要求，所以网上例程几乎都没这句）。

### 8b. 栈溢出导致反复复位

**问题**：改完后反复复位，日志报 `***ERROR*** A stack overflow in task main has been detected`。

**定位**：解析 backtrace → `vApplicationStackOverflowHook`。

**根因**：`CONFIG_ESP_MAIN_TASK_STACK_SIZE` 默认 **3584** 字节，LVGL 渲染链路（`lv_timer_handler` → 重绘 → 绘制）栈开销大。

**修法**：提到 **8192**，并写进 `sdkconfig.defaults` 防止 reconfigure 被覆盖。（你的 Zephyr 工程里也有同样记录：`CONFIG_MAIN_STACK_SIZE=8192`）

### 8c. 颜色矩阵自检定案

**问题**：`LCD_Fill` 颜色正确，但 LVGL 内容颜色错误（红显示成黄、绿蓝互换、灰变白）。

**过程中的教训**：`MADCTL` 的 **BGR 位**和**字节序**都会影响通道映射，**同时改动时观测结果会互相抵消**。我因此在两个变量间反复了四轮。

**定案方法**：2×2 组合矩阵——`MADCTL(0xC0/0xC8)` × 字节序(低字节在前/高字节在前)，4 轮各显示"上红下蓝"，由你在屏幕前选出正确的一轮。

**你的结论**：第 2 轮 = `MADCTL = 0xC0` + **高字节在前**（`F8 00`）。

**最终根因**：LVGL 的 `lv_color_t` 位域是 `{blue, green, red}`（`LV_COLOR_MAKE(r8,g8,b8) {b8,g8,r8}`，`lv_color.h:215`），小端机上缓冲为**低字节在前** `00 F8`，而面板要**高字节在前** `F8 00`。`LCD_Fill` 走自己的缓冲本来是对的，`disp_flush` 把 LVGL 缓冲**原样**发出就错了。

**最终修法**：
- `disp_flush()` 里对 LVGL 缓冲做**字节交换**（核心修复）
- `MADCTL = 0xC0`（MX|MY，**BGR=0**）
- 帧缓冲窗口偏移 `g_x_offset=2`、`g_y_offset=1`（控制器 RAM 132×162，可视区 128×160）

**验收**：全部正确。

---

## 沉淀下来的方法

| 原则 | 本轮的验证 |
|---|---|
| **每次只动一个变量** | 阶段 8c 之前反复绕圈，就是因为同时动 MADCTL 和字节序 |
| **用"已知输入→已知输出"判定** | 4 组矩阵一次定案；而"按钮颜色不对"无法定位到具体哪一位 |
| **抓 raw 数据，不停在现象层** | `bytes=00 F8 00 F8` 直接把问题缩小到字节序 |
| **优先读参考实现和原始文档** | COLMOD 答案在 Zephyr 提交信息里，字节序答案在 `lv_color.h:215` |
| **先二分定位再深挖** | "不经过 LVGL 的纯色填充是否正常"一刀切成面板侧 / LVGL 侧 |

工具速查（都在你本机）：

```bash
# 查 IDF 某 API 的实现
grep -rn "函数名" D:/esp/v6.1/esp-idf/components/

# 查某段代码的来龙去脉（COLMOD 那条就是这么挖出来的）
git -C D:/ncs/v3.4.1/zephyr log -S "关键字" -- 文件路径

# 崩溃地址还原到源码行
xtensa-esp32-elf-addr2line -pfiaC -e build/xxx.elf 0x400xxxxx
```
