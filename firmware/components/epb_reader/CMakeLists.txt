idf_component_register(
    SRCS "epb_reader.c"
    INCLUDE_DIRS "include"
    REQUIRES heap mbedtls storage_txn esp_timer freertos
)
