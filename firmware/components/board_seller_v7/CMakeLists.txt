idf_component_register(
    SRCS "epd_board_seller_v7.c"
    INCLUDE_DIRS "include"
    REQUIRES epdiy driver
)

# epdiy 内部头文件（lcd_driver.h / tps65185.h / epd_board_i2c.h）位于 epdiy/src 下，
# epdiy 组件已把 src/ 暴露为 include 目录，这里无需额外处理。
if(CMAKE_C_COMPILER_VERSION VERSION_GREATER_EQUAL 12)
    target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-error=bidi-chars=)
endif()
