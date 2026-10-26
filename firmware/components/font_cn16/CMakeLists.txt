idf_component_register(
    SRCS "font_cn16.c" "font_cn16_data.c" "gbk_utf8.c" "gbk_map.c"
    INCLUDE_DIRS "include"
    REQUIRES epdiy
    EMBED_FILES "font_cn16_bitmaps.bin"
)
