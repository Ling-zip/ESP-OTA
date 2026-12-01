#include "esp_lvgl_evt.h"
#include "lvgl.h"
#include "freertos/FreeRTOS.h"
#include "esp_lvgl.h"

esp_lvgl_evt_t lv_flag;
lvgl_evt_handler_t lvgl_handler;

static void lv_Sw_cb(lv_event_t * e)
{
    lv_obj_t * obj = lv_event_get_current_target_obj(e);
    uint8_t btn = (uint8_t)(uintptr_t)lv_event_get_user_data(e);

    if (btn == 0)
    {
        if (lv_obj_has_state(obj, LV_STATE_CHECKED))
        {
            lvgl_handler(ESP_WIFI_CONNECTEDING);
            lv_label_set_text(lv_obj_get_child(lv_obj_get_parent(obj), 1), "WIFI ON");
        }
        else
        {
            lvgl_handler(ESP_WIFI_CLOSED);
            lv_label_set_text(lv_obj_get_child(lv_obj_get_parent(obj), 1), "WIFI OFF");
        }
    }
    else if (btn == 1)
    {
        if (lv_obj_has_state(obj, LV_STATE_CHECKED))
        {
            lvgl_handler(ESP_HTTP_CONNECTEDING);
            lv_label_set_text(lv_obj_get_child(lv_obj_get_parent(obj), 1), "HTTP ON");
        }
        else
        {
            lvgl_handler(ESP_HTTP_CLOSED);
            lv_label_set_text(lv_obj_get_child(lv_obj_get_parent(obj), 1), "HTTP OFF");
        }
    }
    else if (btn == 2)
    {
        if (lv_obj_has_state(obj, LV_STATE_CHECKED))
        {
            lvgl_handler(ESP_BLE_CONNECTEDING);
            lv_label_set_text(lv_obj_get_child(lv_obj_get_parent(obj), 2), "BLE ON");
        }
        else
        {
            lvgl_handler(ESP_BLE_CLOSED);
            lv_label_set_text(lv_obj_get_child(lv_obj_get_parent(obj), 2), "BLE OFF");
        }
    }
    else if (btn == 3)
    {
        if (lv_obj_has_state(obj, LV_STATE_CHECKED))
        {
            lvgl_handler(ESP_DFU_CONNECTEDING);
            lv_label_set_text(lv_obj_get_child(lv_obj_get_parent(obj), 2), "DFU ON");
        }
        else
        {
            lvgl_handler(ESP_DFU_NEXT);
            lv_label_set_text(lv_obj_get_child(lv_obj_get_parent(obj), 2), "DFU next");
        }
    }
}

void esp_lvgl(lvgl_evt_handler_t p_evt)
{
    lvgl_handler = p_evt;

    lv_obj_t * view = table_view();

    lv_obj_t * page1 = lv_obj_get_child(lv_tabview_get_content(view), 0);
    lv_obj_t * page2 = lv_obj_get_child(lv_tabview_get_content(view), 1);
    lv_obj_t * page3 = lv_obj_get_child(lv_tabview_get_content(view), 2);

    /* user_data 用整数转指针传递：不要传 `&局部变量`，栈帧返回后就悬空了 */
    lv_obj_t * sw1 = lv_switch_create(page1);
    lv_obj_set_align(sw1, LV_ALIGN_CENTER);
    lv_obj_add_event_cb(sw1, lv_Sw_cb, LV_EVENT_VALUE_CHANGED, (void *)(uintptr_t)0);

    lv_obj_t * wifi_lanle = lv_label_create(page1);
    lv_obj_align(wifi_lanle, LV_ALIGN_CENTER, 0, 40);
    lv_label_set_text_fmt(wifi_lanle, "WIFI OFF");

    lv_obj_t * sw2 = lv_switch_create(page2);
    lv_obj_set_align(sw2, LV_ALIGN_CENTER);
    lv_obj_add_event_cb(sw2, lv_Sw_cb, LV_EVENT_VALUE_CHANGED, (void *)(uintptr_t)1);

    lv_obj_t * http_lanle = lv_label_create(page2);
    lv_obj_align(http_lanle, LV_ALIGN_CENTER, 0, 40);
    lv_label_set_text_fmt(http_lanle, "HTTP OFF");

    lv_obj_t * sw3 = lv_switch_create(page3);
    lv_obj_set_align(sw3, LV_ALIGN_TOP_MID);
    lv_obj_add_event_cb(sw3, lv_Sw_cb, LV_EVENT_VALUE_CHANGED, (void *)(uintptr_t)2);

    lv_obj_t * sw4 = lv_switch_create(page3);
    lv_obj_set_align(sw4, LV_ALIGN_CENTER);
    lv_obj_add_event_cb(sw4, lv_Sw_cb, LV_EVENT_VALUE_CHANGED, (void *)(uintptr_t)3);

    lv_obj_t * ble_lanle = lv_label_create(page3);
    lv_obj_align(ble_lanle, LV_ALIGN_CENTER, 0, 40);
    lv_label_set_text_fmt(ble_lanle, "BLE OFF");
}
