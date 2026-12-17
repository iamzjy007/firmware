# 固件模式：独立无屏扫描验证 / 卖家板阅读 / 点亮测试
if(CONFIG_APP_MODE_SCAN_DRY)
    set(app_sources "scan_dry.c")
elseif(CONFIG_APP_MODE_BUTTON_SCAN)
    set(app_sources "main_buttons.c")
else()
    set(app_sources "main.c")
endif()

message(STATUS "main component SRCS=${app_sources}")

idf_component_register(
    SRCS ${app_sources}
    INCLUDE_DIRS "."
    REQUIRES esp_psram epdiy board_seller_v7 display_ed103tc2 esp_timer esp_pm buttons_adc sdcard_fs storage_txn book_ui reader_runtime sys_status net_http esp_driver_uart
)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(CMAKE_C_COMPILER_VERSION VERSION_GREATER_EQUAL 12)
    target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-error=bidi-chars=)
endif()
