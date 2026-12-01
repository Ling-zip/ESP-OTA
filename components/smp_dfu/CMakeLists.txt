set(dfu_srcs "smp_dfu.c" "bluetooth.c")

idf_component_register(SRCS ${dfu_srcs}
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES nvs_flash bt esp_partition zcbor nimble_central_utils http)
