idf_component_register(
    SRCS "net_blufi.c" "net_blufi_host.c" "blufi_security.c"
    INCLUDE_DIRS "include" "."
    REQUIRES bt esp_wifi esp_event esp_timer nvs_flash mbedtls
)
