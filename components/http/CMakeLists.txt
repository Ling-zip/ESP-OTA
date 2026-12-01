set(http "esp_http.c")

idf_component_register(SRCS ${http}
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES esp-tls nvs_flash esp_event esp_netif esp_http_client esp_partition)
