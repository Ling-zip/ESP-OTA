#ifndef ESP_HTTP_H
#define ESP_HTTP_H

#include <stdint.h>
#include "esp_err.h"

/* 检查升级任务返回的信息 */
typedef struct
{
    uint32_t tid;        /* 任务 ID，下载和上报状态都要用 */
    uint32_t size;       /* 升级包字节数 */
    uint32_t status;     /* 1 待升级 / 2 下载中 / 3 升级中 */
    char     target[16]; /* 目标版本号 */
    char     md5[33];    /* 升级包 MD5，下载完必须校验 */
} ota_task_t;

/* 上报设备当前版本。s_version = 软件版本, f_version = 固件版本 */
esp_err_t http_report_version(const char *s_version, const char *f_version);

/* 检查是否有升级任务。返回 ESP_OK 且 task->tid != 0 表示有任务 */
esp_err_t http_check_task(ota_task_t *task);

/* 把升级包下载到 storage 分区并校验 MD5 */
esp_err_t http_download_package(uint32_t tid, uint32_t size, const char *md5_expect);

/* 取最近一次下载成功的升级包字节数。
 * 返回值同时缓存在 RAM 和 NVS 里，所以掉电重启后仍然拿得到；
 * 返回 0 表示 storage 里没有可用的升级包（没下过 / 下了一半 / 校验失败）。
 * smp_dfu 用这个值作为 mcumgr image upload 的 "len" 字段。 */
uint32_t http_get_pkg_size(void);

/* 主动作废当前记录的包大小（下载前、或想强制重新下载时调用） */
void http_clear_pkg_size(void);

/* 起一个任务把上面三步串起来跑一遍（调试用） */
void http_start(void);

#endif
