idf_component_register(
    SRCS "net_http.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_http_server esp_http_client app_update json sdcard_fs storage_txn esp_netif esp_wifi esp_timer mbedtls nvs_flash
)
