#ifndef BLUETOOTH_H
#define BLUETOOTH_H

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化 NimBLE 主机并开始扫描，等待目标设备广播
 *
 * 内部会做 nvs_flash_init / nimble_port_init / peer_init / ble_store_config_init，
 * 最后创建 NimBLE 主机任务。函数返回后协议栈在独立任务里运行。
 *
 * @note 只能调用一次。重复调用会重复初始化协议栈，导致堆被耗尽或直接崩溃，
 *       调用方需要自己保证（UI 层已用按钮置灰 + 静态标志位做保护）。
 */
void ble_init(void);

/**
 * @brief 停止蓝牙功能
 * 
 */
void ble_stop(void);

extern struct peer * peer_handle;

#ifdef __cplusplus
}
#endif

#endif /* BLUETOOTH_H */
