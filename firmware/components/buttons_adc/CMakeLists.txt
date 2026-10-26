idf_component_register(
    SRCS "buttons_adc.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_adc freertos log heap
)
