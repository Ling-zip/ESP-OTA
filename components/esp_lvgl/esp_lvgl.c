#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_attr.h"
#include "lvgl.h"
#include "esp_timer.h"
#include "lv_port_disp.h"
#include "lv_port_indev.h"
#include "lcd.h"
#include "spi.h"
#include "esp_log.h"

esp_timer_handle_t lv_tick_timer;
lv_group_t * page_group;

static const char * TAG = "ESP_LVGL";

static void lv_tick_task(void * arg)
{
    lv_tick_inc(1);
}

static void lvgl_tick_timer_init(void)
{
    const esp_timer_create_args_t timer_args = {
        .callback = &lv_tick_task,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "lv_tick_timer",
    };

    esp_timer_create(&timer_args, &lv_tick_timer);
    esp_timer_start_periodic(lv_tick_timer, 1000);
}

void esp_lvgl_init(void)
{
    lvgl_tick_timer_init();
    lv_init();
    lv_port_disp_init();

    page_group = lv_port_indev_init();
}

/* 每页可聚焦控件的缓冲区上限(采集函数会尊重上限, 不会越界写) */
#define PAGE_OBJ_NUM 8

/**
 * @brief 递归收集 root 下所有"该进组"的控件
 *
 * @param root 遍历起点(某个页面的子节点)
 * @param obj  输出缓冲区
 * @param cap  缓冲区容量
 * @return 实际写入的控件个数(<= cap)
 */
static uint32_t collect_focusable(lv_obj_t * root, lv_obj_t * obj[], uint32_t cap)
{
    uint32_t n = 0;

    if (root == NULL)
        return 0;

    if (lv_obj_is_group_def(root) && n < cap)
    {
        obj[n++] = root; /* 自己就是可聚焦控件 */
    }

    uint32_t cnt = lv_obj_get_child_count(root);
    for (uint32_t i = 0; i < cnt && n < cap; i++)
    {
        n += collect_focusable(lv_obj_get_child(root, i), &obj[n], cap - n); /* 继续往里找 */
    }

    return n;
}

/**
 * @brief 把"标签按钮 + 目标页控件"重新装进组
 *
 * @param parent 标签视图
 * @param page_inx 要装载的页面号(按页容器的子节点序号)
 */
static void remove_and_input_group(lv_obj_t * parent, int32_t page_inx)
{
    lv_obj_t * obj[PAGE_OBJ_NUM];
    lv_obj_t * content = lv_tabview_get_content(parent); //获取页面容器
    lv_obj_t * tab_bar = lv_tabview_get_tab_bar(parent);
    uint32_t cnt = collect_focusable(lv_obj_get_child(content, page_inx), obj, PAGE_OBJ_NUM);

    //把控件移出
    lv_group_remove_all_objs(page_group);

    //标签按钮常驻
    uint32_t tab_cnt = lv_tabview_get_tab_count(parent);
    for (uint32_t i = 0; i < tab_cnt; i++)
    {
        lv_group_add_obj(page_group, lv_obj_get_child(tab_bar, i));
    }

    //把目标页面的控件移入(含 list/menu 这类嵌套里的按钮)
    for (uint32_t i = 0; i < cnt; i++)
    {
        lv_group_add_obj(page_group, obj[i]);
        ESP_LOGI(TAG, "add obj %p", (void *)obj[i]);
    }
}

/**
 * @brief 改变控件组
 *
 * @param parent 标签页面
 */
static void change_group(lv_obj_t * parent, uint32_t key)
{
    uint32_t now_inx = lv_tabview_get_tab_active(parent); //获取当前激活的标签页

    if (now_inx == 0) //如果是第一页
    {
        lv_obj_t * now_focus = lv_group_get_focused(page_group); //获取当前聚焦的控件

        if (now_focus == NULL)
        {
            ESP_LOGW(TAG, "当前组内无控件");
            return;
        }

        if (now_focus == lv_obj_get_child(lv_tabview_get_tab_bar(parent), 0))
        {
            ESP_LOGI(TAG, "移出控件0");
            remove_and_input_group(parent, now_inx + 1);
            lv_group_focus_obj(lv_obj_get_child(lv_tabview_get_tab_bar(parent), 1));
        }
    }
    else if (now_inx == 1) //如果是第二页
    {
        lv_obj_t * now_focus = lv_group_get_focused(page_group); //获取当前聚焦的控件

        ESP_LOGI(TAG, "第三页");
        if (now_focus == NULL)
        {
            ESP_LOGW(TAG, "当前组内无控件");
            return;
        }

        if (now_focus == lv_obj_get_child(lv_tabview_get_tab_bar(parent), 1) && key == LV_KEY_RIGHT)
        {
            ESP_LOGI(TAG, "移出控件2");
            remove_and_input_group(parent, now_inx + 1);
            lv_group_focus_obj(lv_obj_get_child(lv_tabview_get_tab_bar(parent), 2));
        }
        else if (now_focus == lv_obj_get_child(lv_tabview_get_tab_bar(parent), 1) && key == LV_KEY_LEFT)
        {
            ESP_LOGI(TAG, "移出控件1");
            remove_and_input_group(parent, now_inx - 1);
            lv_group_focus_obj(lv_obj_get_child(lv_tabview_get_tab_bar(parent), 0));
        }
    }
    else if (now_inx == 2) //如果是第三页
    {
        lv_obj_t * now_focus = lv_group_get_focused(page_group); //获取当前聚焦的控件

        ESP_LOGI(TAG, "第三页");
        if (now_focus == NULL)
        {
            ESP_LOGW(TAG, "当前组内无控件");
            return;
        }

        if (now_focus == lv_obj_get_child(lv_tabview_get_tab_bar(parent), 2))
        {
            ESP_LOGI(TAG, "移出控件3");
            remove_and_input_group(parent, now_inx - 1);
            lv_group_focus_obj(lv_obj_get_child(lv_tabview_get_tab_bar(parent), 1));
        }
    }
}

/**
 * @brief 标签按键回调
 *
 * @param ea
 */
static void tab_key_cb(lv_event_t * e)
{
    lv_obj_t * btn = lv_event_get_target(e);                       //获取当前对象
    uint32_t key = lv_event_get_key(e);                            //获取输入设备按键
    lv_obj_t * parent = lv_obj_get_parent(lv_obj_get_parent(btn)); //获取当前对象的父级的父级，由 标签按键 到 标签栏 到 标签视图
    uint32_t cut = lv_tabview_get_tab_count(parent);               //获取当前标签栏，有几个标签
    int32_t now_inx = lv_obj_get_index(btn);                       //获取当前按键是父级的第几个子级

    if (key == LV_KEY_RIGHT && now_inx + 1 < cut)
    {
        ESP_LOGI(TAG, "RIGHT按键子级%d", now_inx);
        //把上一页组件移除默认组，将新一页组件加入默认组
        change_group(parent, key);
        //翻到页
        lv_tabview_set_active(parent, now_inx + 1, LV_ANIM_ON);
    }
    else if (key == LV_KEY_LEFT && now_inx - 1 >= 0)
    {
        ESP_LOGI(TAG, "LEFT按键子级%d", now_inx);
        //把上一页组件移除默认组，将新一页组件加入默认组
        change_group(parent, key);
        //翻到页
        lv_tabview_set_active(parent, now_inx - 1, LV_ANIM_ON);
    }
    else if (key == LV_KEY_ENTER && btn == lv_group_get_focused(page_group))
    {
        ESP_LOGI(TAG, "按键子级%d", now_inx);
        remove_and_input_group(parent, now_inx);
        lv_group_focus_obj(btn);
    }
}

lv_obj_t * table_view(void)
{
    //获取屏幕
    lv_obj_t * scr = lv_screen_active();

    //创建视图
    lv_obj_t * view = lv_tabview_create(scr);
    lv_tabview_set_tab_bar_position(view, LV_DIR_TOP);
    lv_tabview_set_tab_bar_size(view, 30);

    //添加标签页(每页放一个标签, 便于按键切页时肉眼确认)
    lv_obj_t * page1 = lv_tabview_add_tab(view, "tab1");
    lv_obj_add_event_cb(lv_obj_get_child(lv_tabview_get_tab_bar(view), 0), tab_key_cb, LV_EVENT_KEY, NULL);

    lv_obj_t * page2 = lv_tabview_add_tab(view, "tab2");
    lv_obj_add_event_cb(lv_obj_get_child(lv_tabview_get_tab_bar(view), 1), tab_key_cb, LV_EVENT_KEY, NULL);

    lv_obj_t * page3 = lv_tabview_add_tab(view, "tab3");
    lv_obj_add_event_cb(lv_obj_get_child(lv_tabview_get_tab_bar(view), 2), tab_key_cb, LV_EVENT_KEY, NULL);

    lv_obj_t * tab_bar = lv_tabview_get_tab_bar(view);
    lv_group_add_obj(page_group, lv_obj_get_child(tab_bar, 0));
    lv_group_add_obj(page_group, lv_obj_get_child(tab_bar, 1));
    lv_group_add_obj(page_group, lv_obj_get_child(tab_bar, 2));

    lv_group_focus_obj(lv_obj_get_child(tab_bar, 0));

    return view;
}
