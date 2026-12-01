#if 1

#include "lv_port_indev.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define MS_TO_TICKS(ms) pdMS_TO_TICKS(ms)

static void keypad_init(void);
static void keypad_read(lv_indev_t * indev, lv_indev_data_t * data);
static uint32_t keypad_get_key(void);

typedef const struct
{
    gpio_num_t pin;
    uint32_t   key;
}key_t;

lv_indev_t * indev_keypad;

static lv_group_t * lv_group_init(void)
{
    lv_group_t * group = lv_group_create();
    lv_indev_set_group(indev_keypad,  group);

    return group;
}

lv_group_t * lv_port_indev_init(void)
{
    /*Initialize your keypad or keyboard if you have*/
    keypad_init();

    /*Register a keypad input device*/
    indev_keypad = lv_indev_create();
    lv_indev_set_type(indev_keypad, LV_INDEV_TYPE_KEYPAD);
    lv_indev_set_read_cb(indev_keypad, keypad_read);

    return lv_group_init();
}
/*Initialize your keypad*/
static void keypad_init(void)
{
    gpio_config_t gpio_cfg = {0};

    gpio_cfg.intr_type = GPIO_INTR_DISABLE;
    gpio_cfg.mode = GPIO_MODE_INPUT;
    gpio_cfg.pin_bit_mask = (1ull << GPIO_NUM_18) | (1ull << GPIO_NUM_21) | (1ull << GPIO_NUM_22) | (1ull << GPIO_NUM_16);
    gpio_cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    gpio_cfg.pull_up_en = GPIO_PULLUP_ENABLE;   //按键按下接地，用内部上拉，松开时电平稳定为高

    gpio_config(&gpio_cfg);
}

/*Will be called by the library to read the mouse*/
static void keypad_read(lv_indev_t * indev_drv, lv_indev_data_t * data)
{
    static uint32_t last_key = 0;

    /*Get whether the a key is pressed and save the pressed key*/
    uint32_t act_key = keypad_get_key();
    if(act_key != 0) {
        data->state = LV_INDEV_STATE_PRESSED;

        /*Translate the keys to LVGL control characters according to your key definitions*/
        switch(act_key) {
            case 1:
                act_key = LV_KEY_ENTER;
                break;
            case 2:
                act_key = LV_KEY_PREV;
                break;
            case 3:
                act_key = LV_KEY_LEFT;
                break;
            case 4:
                act_key = LV_KEY_RIGHT;
                break;
            // case 5:
            //     act_key = LV_KEY_NEXT;
            //    break;
        }

        last_key = act_key;
    }
    else {
        data->state = LV_INDEV_STATE_RELEASED;
    }

    data->key = last_key;
}

/*Get the currently being pressed key.  0 if no key is pressed*/
static uint32_t keypad_get_key(void)
{
    uint32_t pressed_key = 0;
    key_t key_map[] = 
    {
        { GPIO_NUM_16, 1 },
        { GPIO_NUM_22, 2 },
        { GPIO_NUM_18, 3 },
        { GPIO_NUM_21, 4 },
    };

    for (int i = 0; i < sizeof(key_map) / sizeof(key_map[0]); i++)
    {
        if (gpio_get_level(key_map[i].pin) == 0)
        {
            pressed_key = key_map[i].key;
            break;
        }
    }

    return pressed_key;
}

/*This dummy typedef exists purely to silence -Wpedantic.*/
typedef int keep_pedantic_happy;

#endif
