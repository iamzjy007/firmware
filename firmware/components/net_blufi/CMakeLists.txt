idf_component_register(
    SRCS "net_blufi.c" "net_blufi_host.c" "blufi_security.c"
    INCLUDE_DIRS "include" "."
    REQUIRES bt esp_wifi esp_event esp_timer nvs_flash mbedtls
)

# Use btc_init's status-returning entry point: the BluFi void wrapper asserts on OOM.
# These are ESP-IDF 5.x internal headers; verify this component when upgrading IDF.
target_include_directories(${COMPONENT_LIB} PRIVATE
    "$ENV{IDF_PATH}/components/bt/common/btc/include"
    "$ENV{IDF_PATH}/components/bt/common/include"
    "$ENV{IDF_PATH}/components/bt/common/osi/include"
)
