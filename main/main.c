#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>

#include "esp_lvgl.h"
#include "esp_lvgl_evt.h"
#include "lcd.h"
#include "spi.h"

#include "esp_lvgl.h"

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "nvs_flash.h"

#include "esp_wifi.h"
#include "mqtt_client.h"
#include "protocol_examples_common.h"

#include "host/ble_gap.h"
#include "host/ble_gatt.h"

#include "esp_http.h"
#include "bluetooth.h" /* smp_dfu：ble_init() */
#include "smp_dfu.h"

#define MS_TO_TICKS(ms) pdMS_TO_TICKS(ms)
static const char * TAG_M = "mqtts";
static const char * TAG_W = "wifi";
#define WIFI_NAAE     "ciallo"
#define WIFI_PASSWORD "888456qq"

esp_lvgl_evt_t lvgl_flag;
esp_lvgl_state_t al_evt;
bool wifi_flag = false;
static bool ble_started = false;
static esp_mqtt_client_handle_t client;

/**
 * @brief MQTT事件处理
 *
 * @param handler_args
 * @param base
 * @param event_id
 * @param event_data
 */
static void mqtt_event_handler(void * handler_args, esp_event_base_t base, int32_t event_id, void * event_data)
{
    ESP_LOGD(TAG_M, "Event dispatched from event loop base=%s, event_id=%" PRIi32, base, event_id);
    esp_mqtt_event_handle_t event = event_data;
    esp_mqtt_client_handle_t client = event->client;
    int msg_id;
    switch ((esp_mqtt_event_id_t)event_id)
    {
        case MQTT_EVENT_CONNECTED:
            ESP_LOGI(TAG_M, "MQTT_EVENT_CONNECTED");
            msg_id = esp_mqtt_client_subscribe(client, "$sys/VIt4YXn8kh/ESP//thing/property/post/reply", 0);
            ESP_LOGI(TAG_M, "sent subscribe successful, msg_id=%d", msg_id);
            break;

        case MQTT_EVENT_DISCONNECTED:
            ESP_LOGI(TAG_M, "MQTT_EVENT_DISCONNECTED");
            break;

        case MQTT_EVENT_SUBSCRIBED:

            break;
        case MQTT_EVENT_UNSUBSCRIBED:
            ESP_LOGI(TAG_M, "MQTT_EVENT_UNSUBSCRIBED, msg_id=%d", event->msg_id);
            break;

        case MQTT_EVENT_PUBLISHED:
            ESP_LOGI(TAG_M, "MQTT_EVENT_PUBLISHED, msg_id=%d", event->msg_id);
            break;

        case MQTT_EVENT_DATA:
            ESP_LOGI(TAG_M, "MQTT_EVENT_DATA");
            printf("TOPIC=%.*s\r\n", event->topic_len, event->topic);
            printf("DATA=%.*s\r\n", event->data_len, event->data);
            break;

        case MQTT_EVENT_ERROR:
            ESP_LOGI(TAG_M, "MQTT_EVENT_ERROR");
            if (event->error_handle->error_type == MQTT_ERROR_TYPE_TCP_TRANSPORT)
            {
                ESP_LOGI(TAG_M, "Last error code reported from esp-tls: 0x%x", event->error_handle->esp_tls_last_esp_err);
                ESP_LOGI(TAG_M, "Last tls stack error number: 0x%x", event->error_handle->esp_tls_stack_err);
                ESP_LOGI(
                    TAG_M, "Last captured errno : %d (%s)", event->error_handle->esp_transport_sock_errno,
                    strerror(event->error_handle->esp_transport_sock_errno)
                );
            }
            else if (event->error_handle->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED)
            {
                ESP_LOGI(TAG_M, "Connection refused error: 0x%x", event->error_handle->connect_return_code);
            }
            else
            {
                ESP_LOGW(TAG_M, "Unknown error type: 0x%x", event->error_handle->error_type);
            }
            break;
        default:
            ESP_LOGI(TAG_M, "Other event id:%d", event->event_id);
            break;
    }
}

/**
 * @brief 开始MQTT连接
 *
 */
static void mqtt_app_start(void)
{
    //配置连接参数
    const esp_mqtt_client_config_t mqtt_cfg = {
        .broker =
            {
                .address.uri = "mqtt://mqtts.heclouds.com:1883", //服务器地址

            },
        .credentials = {
            .username = "VIt4YXn8kh",  //产品ID
            .client_id = "ESP",        //设备名称
            .authentication.password = //设备密钥
            "version=2018-10-31&res=products%2FVIt4YXn8kh%2Fdevices%2FESP&et=1797341256&method=md5&sign=KH03qtn29TnyO%2B%2Ba9SStPQ%3D%3D",
        }
    };

    ESP_LOGI(TAG_M, "[APP] Free memory: %" PRIu32 " bytes", esp_get_free_heap_size());
    client = esp_mqtt_client_init(&mqtt_cfg); //初始化参数，获得连接句柄
    /* The last argument may be used to pass data to the event handler, in this example mqtt_event_handler */
    esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL); //注册事件函数
    esp_mqtt_client_start(client);                                                      //开始连接
}

/**
 * @brief WIFI事件函数
 *
 * @param arg
 * @param event_base
 * @param event_id
 * @param event_data
 */
static void wiif_event_handler(void * arg, esp_event_base_t event_base, int32_t event_id, void * event_data)
{
    //
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_CONNECTED)
    {
        wifi_flag = true;
        ESP_LOGI(TAG_W, "设备已连接\r\n");
    }
    else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED)
    {
        ESP_LOGI(TAG_W, "断开连接\r\n");
        wifi_flag = false;
        if (al_evt == ESP_WIFI_CONNECTEDING)
        {
            esp_wifi_start();
        }

        esp_mqtt_client_stop(client);
    }
    else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START)
    {
        esp_wifi_connect();
        ESP_LOGI(TAG_W, "开始连接\r\n");
    }
}

void wifi_init(void)
{
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    wifi_config_t wifi_cfg = {
        .sta = {
            .ssid = WIFI_NAAE,
            .password = WIFI_PASSWORD,
        }
    };

    esp_netif_init(); //初始化LWIP协议栈

    esp_event_loop_create_default();                                                      //创建默认事件组
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wiif_event_handler, NULL);  //向事件组注册事件（WIFI)
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wiif_event_handler, NULL); //向事件组注册事件（IP)

    esp_netif_create_default_wifi_sta(); //创建默认的无线局域网站点模式

    esp_wifi_init(&cfg);                         //初始化wifi
    esp_wifi_set_mode(WIFI_MODE_STA);            //配置WIFI为STA模式
    esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg); //设置wifi连接目标参数
}

/**
 * @brief LVGL 事件函数
 *
 * @param evt
 */
static void lvlg_handler(esp_lvgl_state_t evt)
{
    static uint32_t len;
    al_evt = evt;

    switch (evt)
    {
        case ESP_WIFI_CONNECTEDING:
            esp_wifi_start();

            break;

        case ESP_WIFI_CLOSED:
        {
            esp_wifi_stop();
        }

        break;

        case ESP_DFU_CONNECTEDING:
        {
            if (peer_handle != NULL)
            {
                uint32_t pkg_len = http_get_pkg_size();
                len = pkg_len;

                if (pkg_len == 0)
                {
                    MODLOG_DFLT(WARN, "storage 里没有可用升级包，跳过 DFU（先走 HTTP 下载）\n");
                    return;
                }

                MODLOG_DFLT(INFO, "开始推送升级包：%u 字节\n", (unsigned)pkg_len);
                smp_init(peer_handle, pkg_len);
            }
        }
        break;

        case ESP_DFU_NEXT:
        {
            if (peer_handle != NULL)
            {
                smp_init(peer_handle, len);
            }
        }
        break;

        case ESP_BLE_CONNECTEDING:
        {
            if (!ble_started)
            {
                ble_started = true;
                ble_init();
            }
        }
        break;

        case ESP_BLE_CLOSED:
        {
            if (ble_started == true)
            {
                ble_stop();
            }
            ble_started = false;
        }

        break;

        case ESP_HTTP_CONNECTEDING:
            http_start();
            break;

        case ESP_MQTT_CONNECTEDING:
        {
            if (wifi_flag == true)
            {
                mqtt_app_start();
            }
        }
        break;

        case ESP_MQTT_CLOSED:
        {
            esp_mqtt_client_stop(client);
        }

        break;

        default:
            break;
    }
}

void app_main(void)
{
    esp_err_t err;

    err = spi_lcd_init();//初始化SPI
    if (err != ESP_OK)
    {
        printf("spi_lcd_init failed: %s\n", esp_err_to_name(err));
    }

    lcd_init();//初始化LCD
    esp_lvgl_init();//初始化LVGL

    ESP_ERROR_CHECK(nvs_flash_init());

    wifi_init();

    esp_lvgl(lvlg_handler);
    while (1)
    {
        lv_timer_handler();
        vTaskDelay(MS_TO_TICKS(10));
    }
}
