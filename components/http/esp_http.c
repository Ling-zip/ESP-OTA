#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdbool.h>
#include <stdlib.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_http_client.h"
#include "esp_partition.h"
#include "esp_rom_md5.h"
#include "nvs.h"
#include "esp_http.h"

/* ================== 接口定义（对应 OneNET fuse-ota 南向 API） ==================
 *
 *  1) 上报版本   POST /fuse-ota/{pid}/{dev}/version   body {"s_version":"..","f_version":".."}
 *  2) 检查任务   GET  /fuse-ota/{pid}/{dev}/check?type=2&version=x.x
 *  3) 下载升级包 GET  /fuse-ota/{pid}/{dev}/{tid}/download
 *
 * path 里绝对不能带 " HTTP/1.1"，请求行由 esp_http_client 自己拼。
 * ============================================================================ */

#define HTTP_HOST   "iot-api.heclouds.com"
#define PRODUCT_ID  "VIt4YXn8kh"
#define DEVICE_NAME "ESP"

#define PATH_VERSION  "/fuse-ota/" PRODUCT_ID "/" DEVICE_NAME "/version"
#define PATH_CHECK    "/fuse-ota/" PRODUCT_ID "/" DEVICE_NAME "/check?type=2&version="
#define PATH_DOWNLOAD "/fuse-ota/" PRODUCT_ID "/" DEVICE_NAME "/%u/download"

#define HTTP_AUTH_TOKEN                                                                                                                    \
    "version=2018-10-31&res=products%2FVIt4YXn8kh%2Fdevices%2FESP&et=1797341256&method=md5&sign=KH03qtn29TnyO%2B%2Ba9SStPQ%3D%3D"

#define MAX_RESP_BUFFER 1024
#define DL_CHUNK        4096
#define PKG_PART_LABEL  "storage"

static const char * http = "HTTP_CLIENT";
static TaskHandle_t http_handle;

/* ================= 升级包大小（给 smp_dfu 用） =================
 *
 * storage 分区里只存了裸数据，没有包头，所以"这包有多长"没法从 flash 反推。
 * 下载成功的那一刻在这里记一笔，并通过 NVS 持久化：
 *   - 同一轮运行：直接读 s_pkg_size；
 *   - 掉电重启后：从 NVS 的 "pkg"/"size" 取回。
 * 下载失败/校验失败时清零，避免 BLE 端把半包推给从机。
 */
#define PKG_NVS_NAMESPACE "pkg"
#define PKG_NVS_KEY_SIZE  "size"

static uint32_t s_pkg_size;

static void pkg_size_store(uint32_t size)
{
    s_pkg_size = size;

    nvs_handle_t handle;
    if (nvs_open(PKG_NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK)
    {
        ESP_LOGW(http, "nvs open failed, size only kept in RAM");
        return;
    }

    if (size != 0)
    {
        nvs_set_u32(handle, PKG_NVS_KEY_SIZE, size);
    }
    else
    {
        nvs_erase_key(handle, PKG_NVS_KEY_SIZE); /* 不存在时返回 NOT_FOUND，忽略即可 */
    }
    nvs_commit(handle);
    nvs_close(handle);
}

uint32_t http_get_pkg_size(void)
{
    if (s_pkg_size != 0)
    {
        return s_pkg_size;
    }

    nvs_handle_t handle;
    if (nvs_open(PKG_NVS_NAMESPACE, NVS_READONLY, &handle) == ESP_OK)
    {
        uint32_t size = 0;
        if (nvs_get_u32(handle, PKG_NVS_KEY_SIZE, &size) == ESP_OK)
        {
            s_pkg_size = size;
        }
        nvs_close(handle);
    }

    return s_pkg_size;
}

void http_clear_pkg_size(void)
{
    pkg_size_store(0);
}

/* 响应累积缓冲：分片回调要按偏移追加，不能每次从头覆盖 */
typedef struct
{
    char buf[MAX_RESP_BUFFER + 1];
    int len;
} http_resp_t;

static esp_err_t http_event_handler(esp_http_client_event_t * p_evt)
{
    http_resp_t * resp = (http_resp_t *)p_evt->user_data;

    switch (p_evt->event_id)
    {
        case HTTP_EVENT_ON_DATA:
            if (resp != NULL && p_evt->data_len > 0)
            {
                int space = MAX_RESP_BUFFER - resp->len;
                int n = (p_evt->data_len < space) ? p_evt->data_len : space;

                if (n > 0)
                {
                    memcpy(resp->buf + resp->len, p_evt->data, n);
                    resp->len += n;
                    resp->buf[resp->len] = '\0'; /* 保证可安全当字符串用 */
                }
            }
            break;

        default:
            break;
    }

    /* 必须返回 ESP_OK，返回其它值 esp_http_client 会立刻中断请求 */
    return ESP_OK;
}

/* ------------------------- 极简 JSON 取值（只处理扁平字段） ------------------------- */

static const char * json_seek(const char * json, const char * key)
{
    char pat[32];
    const char * p;

    snprintf(pat, sizeof(pat), "\"%s\"", key);
    p = strstr(json, pat);
    if (p == NULL)
    {
        return NULL;
    }
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
    {
        p++;
    }
    if (*p != ':')
    {
        return NULL;
    }
    p++;
    while (*p == ' ' || *p == '\t')
    {
        p++;
    }
    return p;
}

static bool json_get_u32(const char * json, const char * key, uint32_t * out)
{
    const char * p = json_seek(json, key);
    if (p == NULL)
    {
        return false;
    }
    *out = (uint32_t)strtoul(p, NULL, 10);
    return true;
}

static bool json_get_str(const char * json, const char * key, char * out, size_t out_len)
{
    const char * p = json_seek(json, key);
    size_t i = 0;

    if (p == NULL || *p != '"')
    {
        return false;
    }
    p++;
    while (*p != '\0' && *p != '"' && i < out_len - 1)
    {
        out[i++] = *p++;
    }
    out[i] = '\0';
    return true;
}

/* ------------------------- 公共：执行一次 JSON 请求 ------------------------- */

/* 返回 HTTP 状态码，出错返回 -1 */
static int http_do_request(esp_http_client_method_t method, const char * path, const char * body, http_resp_t * resp)
{
    char url[192];
    esp_err_t err;
    int status;

    snprintf(url, sizeof(url), "http://" HTTP_HOST "%s", path);

    esp_http_client_config_t config = {
        .url = url,
        .event_handler = http_event_handler,
        .user_data = resp,
        .timeout_ms = 10000,
        .disable_auto_redirect = true,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL)
    {
        ESP_LOGE(http, "client init failed");
        return -1;
    }

    esp_http_client_set_method(client, method);
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "Authorization", HTTP_AUTH_TOKEN);

    if (body != NULL)
    {
        esp_http_client_set_post_field(client, body, strlen(body));
    }

    /* 只调用一次，连调两次会重复发送同一个请求 */
    err = esp_http_client_perform(client);
    status = (err == ESP_OK) ? esp_http_client_get_status_code(client) : -1;

    if (err != ESP_OK)
    {
        ESP_LOGE(http, "perform failed: %s", esp_err_to_name(err));
    }

    esp_http_client_cleanup(client);
    return status;
}

/* ------------------------- 1) 上报版本 ------------------------- */

esp_err_t http_report_version(const char * s_version, const char * f_version)
{
    http_resp_t * resp = calloc(1, sizeof(http_resp_t));
    char body[96];
    uint32_t code = 0;
    int status;

    if (resp == NULL)
    {
        return ESP_ERR_NO_MEM;
    }

    snprintf(body, sizeof(body), "{\"s_version\":\"%s\",\"f_version\":\"%s\"}", s_version, f_version);

    status = http_do_request(HTTP_METHOD_POST, PATH_VERSION, body, resp);
    ESP_LOGI(http, "report version: http=%d body=%s", status, resp->buf);

    esp_err_t ret = ESP_FAIL;
    if (status == 200 && json_get_u32(resp->buf, "code", &code) && code == 0)
    {
        ret = ESP_OK;
    }
    else
    {
        ESP_LOGE(http, "report version failed, code=%u", (unsigned)code);
    }

    free(resp);
    return ret;
}

/* ------------------------- 2) 检查升级任务 ------------------------- */

esp_err_t http_check_task(ota_task_t * task)
{
    http_resp_t * resp;
    char path[96];
    uint32_t code = 0;
    int status;

    if (task == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }

    memset(task, 0, sizeof(*task));
    resp = calloc(1, sizeof(http_resp_t));
    if (resp == NULL)
    {
        return ESP_ERR_NO_MEM;
    }

    /* version 参数填设备当前版本；平台会拿它更新设备版本记录 */
    snprintf(path, sizeof(path), PATH_CHECK "1.1");

    status = http_do_request(HTTP_METHOD_GET, path, NULL, resp);
    ESP_LOGI(http, "check task: http=%d body=%s", status, resp->buf);

    esp_err_t ret = ESP_FAIL;

    if (status == 200 && json_get_u32(resp->buf, "code", &code) && code == 0)
    {
        if (json_get_u32(resp->buf, "tid", &task->tid) && json_get_u32(resp->buf, "size", &task->size))
        {
            json_get_u32(resp->buf, "status", &task->status);
            json_get_str(resp->buf, "target", task->target, sizeof(task->target));
            json_get_str(resp->buf, "md5", task->md5, sizeof(task->md5));

            ESP_LOGI(
                http, "task found: tid=%u target=%s size=%u md5=%s status=%u", (unsigned)task->tid, task->target, (unsigned)task->size,
                task->md5, (unsigned)task->status
            );
            ret = ESP_OK;
        }
        else
        {
            ESP_LOGI(http, "no upgrade task");
            ret = ESP_ERR_NOT_FOUND;
        }
    }
    else
    {
        ESP_LOGE(http, "check task failed, code=%u", (unsigned)code);
    }

    free(resp);
    return ret;
}

/* ------------------------- 3) 下载升级包到 storage ------------------------- */

esp_err_t http_download_package(uint32_t tid, uint32_t size, const char * md5_expect)
{
    const esp_partition_t * part;
    esp_http_client_handle_t client = NULL;
    esp_http_client_config_t config;
    uint8_t * buf = NULL;
    md5_context_t md5;
    uint8_t digest[16];
    char url[192];
    char hex[33];
    char * ota_errno = NULL;
    int64_t content_len;
    uint32_t off = 0;
    int last_quarter = -1;
    esp_err_t ret = ESP_FAIL;

    if (tid == 0 || size == 0 || md5_expect == NULL || strlen(md5_expect) != 32)
    {
        ESP_LOGE(http, "invalid download args");
        return ESP_ERR_INVALID_ARG;
    }

    part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, PKG_PART_LABEL);
    if (part == NULL)
    {
        ESP_LOGE(http, "partition \"%s\" not found", PKG_PART_LABEL);
        return ESP_ERR_NOT_FOUND;
    }
    if (size > part->size)
    {
        ESP_LOGE(http, "package %u > partition %u", (unsigned)size, (unsigned)part->size);
        return ESP_ERR_INVALID_SIZE;
    }

    /* 从这一刻起，storage 里的旧包已经不可信了（马上要被擦除），先作废大小记录 */
    pkg_size_store(0);

    snprintf(url, sizeof(url), "http://" HTTP_HOST PATH_DOWNLOAD, (unsigned)tid);
    ESP_LOGI(http, "download: %s", url);

    memset(&config, 0, sizeof(config));
    config.url = url;
    config.timeout_ms = 15000;
    config.buffer_size = DL_CHUNK;
    config.keep_alive_enable = true;

    client = esp_http_client_init(&config);
    buf = malloc(DL_CHUNK);
    if (client == NULL || buf == NULL)
    {
        ESP_LOGE(http, "no mem");
        goto cleanup;
    }

    esp_http_client_set_method(client, HTTP_METHOD_GET);
    esp_http_client_set_header(client, "Authorization", HTTP_AUTH_TOKEN);

    if (esp_http_client_open(client, 0) != ESP_OK)
    {
        ESP_LOGE(http, "open failed");
        goto cleanup;
    }

    content_len = esp_http_client_fetch_headers(client);
    ESP_LOGI(http, "http=%d content_length=%d", esp_http_client_get_status_code(client), (int)content_len);

    /* HTTP 200 不代表成功，真正结果在 Ota-Errno 头里：0 成功 / 5 任务过期 / 6 鉴权失败 */
    if (esp_http_client_get_header(client, "Ota-Errno", &ota_errno) == ESP_OK && ota_errno != NULL)
    {
        ESP_LOGI(http, "Ota-Errno=%s", ota_errno);
        if (atoi(ota_errno) != 0)
        {
            ESP_LOGE(http, "platform refused download");
            esp_http_client_close(client);
            goto cleanup;
        }
    }

    if (esp_http_client_get_status_code(client) != 200)
    {
        ESP_LOGE(http, "bad status");
        esp_http_client_close(client);
        goto cleanup;
    }

    /* 先擦后写：擦除长度必须 4KB 对齐 */
    ESP_LOGI(http, "erasing %u bytes ...", (unsigned)((size + 4095) & ~4095u));
    ESP_ERROR_CHECK(esp_partition_erase_range(part, 0, (size + 4095) & ~4095u));

    esp_rom_md5_init(&md5);

    while (off < size)
    {
        int r = esp_http_client_read(client, (char *)buf, DL_CHUNK);

        if (r == -ESP_ERR_HTTP_EAGAIN)
        {
            vTaskDelay(1 / portTICK_PERIOD_MS);
            continue;
        }
        if (r <= 0)
        {
            ESP_LOGE(http, "read stopped at %u/%u", (unsigned)off, (unsigned)size);
            break;
        }

        if (esp_partition_write(part, off, buf, r) != ESP_OK)
        {
            ESP_LOGE(http, "flash write failed at %u", (unsigned)off);
            break;
        }

        esp_rom_md5_update(&md5, buf, r);
        off += r;

        int quarter = (int)((uint64_t)off * 100 / size) / 25;
        if (quarter != last_quarter)
        {
            last_quarter = quarter;
            ESP_LOGI(http, "progress %d%%", quarter * 25);
        }
    }

    esp_http_client_close(client);

    if (off != size)
    {
        ESP_LOGE(http, "incomplete: %u/%u", (unsigned)off, (unsigned)size);
        goto cleanup;
    }

    esp_rom_md5_final(digest, &md5);
    for (int i = 0; i < 16; i++)
    {
        sprintf(hex + i * 2, "%02x", digest[i]);
    }
    hex[32] = '\0';

    if (strncasecmp(hex, md5_expect, 32) == 0)
    {
        ESP_LOGI(http, "download ok, md5=%s, size=%u", hex, (unsigned)off);
        /* 只有走到这里（长度 + MD5 都对）才把大小记下来，BLE 端据此推包 */
        pkg_size_store((uint32_t)off);
        ret = ESP_OK;
    }
    else
    {
        ESP_LOGE(http, "md5 mismatch: got %s, expect %s", hex, md5_expect);
    }

cleanup:
    if (client != NULL)
    {
        esp_http_client_cleanup(client);
    }
    free(buf);
    return ret;
}

/* ------------------------- 串起来跑一遍 ------------------------- */

static void http_test_task(void * arg)
{
    ota_task_t task;

    /* 1) 上报版本 */
    if (http_report_version("V1.1", "1.0") != ESP_OK)
    {
        ESP_LOGE(http, "step1 failed");
        vTaskDelete(NULL);
        return;
    }

    /* 2) 检查任务 */
    if (http_check_task(&task) != ESP_OK)
    {
        ESP_LOGI(http, "nothing to do");
        vTaskDelete(NULL);
        return;
    }

    /* 3) 下载到 storage */
    if (http_download_package(task.tid, task.size, task.md5) == ESP_OK)
    {
        ESP_LOGI(http, "package ready in \"%s\", can start smp_dfu", PKG_PART_LABEL);
    }
    else
    {
        ESP_LOGE(http, "download failed");
    }

    vTaskDelete(NULL);
}

//初始化http
void http_start(void)
{
    BaseType_t err = xTaskCreate(&http_test_task, "http_test_task", 8192, NULL, 5, &http_handle);
    if (err != pdPASS)
    {
        ESP_LOGE(http, "创建任务失败");
    }
}
