idf_component_register(
    SRCS "sdcard_fs.c"
    INCLUDE_DIRS "include"
    REQUIRES fatfs driver sdmmc
)
