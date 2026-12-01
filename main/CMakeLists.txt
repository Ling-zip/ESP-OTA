idf_component_register(SRCS "main.c"
                    INCLUDE_DIRS "."
                    PRIV_REQUIRES lvgl lcd esp_lvgl bt esp_wifi esp_event nvs_flash smp_dfu zcbor http)