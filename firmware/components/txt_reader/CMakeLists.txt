idf_component_register(
    SRCS "reader_cfg.c" "txt_layout.c" "txt_toc.c" "txt_source.c"
    INCLUDE_DIRS "include"
    REQUIRES font_render font_cn16 sdcard_fs storage_txn log esp_timer
)
