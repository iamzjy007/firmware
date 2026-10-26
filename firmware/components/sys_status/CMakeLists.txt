set(radio_reqs esp_adc esp_timer nvs_flash esp_wifi esp_event esp_netif sdcard_fs bt net_blufi net_http font_render)

idf_component_register(
    SRCS "sys_status.c" "sys_radio.c"
    INCLUDE_DIRS "include"
    REQUIRES ${radio_reqs}
)
