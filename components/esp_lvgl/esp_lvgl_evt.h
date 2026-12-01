#ifndef ESP_LVGL_EVT_H
#define ESP_LVGL_EVT_H

typedef enum
{
    ESP_WIFI_CLOSED,
    ESP_WIFI_CONNECTEDING,
    ESP_WIFI_CONNECTED,
    ESP_WIFI_DISCONNECTED,
    ESP_WIFI_CONNECT_FAILED,

    ESP_MQTT_CLOSED,
    ESP_MQTT_CONNECTEDING,
    ESP_MQTT_CONNECTED,
    ESP_MQTT_DISCONNECTED,
    ESP_MQTT_CONNECT_FAILED,

    ESP_BLE_CLOSED,
    ESP_BLE_CONNECTEDING,
    ESP_DFU_NEXT,
    ESP_DFU_CONNECTEDING,
    ESP_BLE_CONNECT_FAILED,

    ESP_HTTP_CLOSED,
    ESP_HTTP_CONNECTEDING,
    ESP_HTTP_CONNECTED,
    ESP_HTTP_DISCONNECTED,
    ESP_HTTP_CONNECT_FAILED
} esp_lvgl_state_t;

typedef void (*lvgl_evt_handler_t)(esp_lvgl_state_t evt);

typedef struct
{
    esp_lvgl_state_t state; /* 事件类型 */

} esp_lvgl_evt_t;

extern esp_lvgl_evt_t lv_flag;

void esp_lvgl(lvgl_evt_handler_t p_evt);
#endif /*ESP_LVGL_EVT_H*/