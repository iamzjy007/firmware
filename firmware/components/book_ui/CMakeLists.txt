idf_component_register(
    SRCS "book_ui.c" "saver_jpg.c"
    INCLUDE_DIRS "include"
    REQUIRES epdiy board_seller_v7 display_ed103tc2 font_render font_cn16 sdcard_fs buttons_adc esp_timer txt_reader epub_reader epb_reader freertos job_control sys_status net_http
)
