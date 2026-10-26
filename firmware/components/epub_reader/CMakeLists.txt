idf_component_register(
    SRCS "epub_load.c" "miniz/miniz.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "miniz"
    REQUIRES log heap freertos esp_timer storage_txn
)
set_source_files_properties(miniz/miniz.c PROPERTIES COMPILE_FLAGS "-w")
