idf_component_register(
    SRCS "font_render.c" "font_ft.c"
    INCLUDE_DIRS "include" "."
    REQUIRES epdiy font_cn16 esp_rom
    EMBED_FILES "heiti_subset.otf"
)

set(FT_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/../../../diy-esp32s3-epub-reader/externals/freetype-2.14.1")
if(NOT EXISTS "${FT_SOURCE_DIR}/CMakeLists.txt")
    set(FT_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/../../../../diy-esp32s3-epub-reader/externals/freetype-2.14.1")
endif()
set(FT_DISABLE_ZLIB TRUE CACHE BOOL "" FORCE)
set(FT_DISABLE_BZIP2 TRUE CACHE BOOL "" FORCE)
set(FT_DISABLE_PNG TRUE CACHE BOOL "" FORCE)
set(FT_DISABLE_HARFBUZZ TRUE CACHE BOOL "" FORCE)
set(FT_DISABLE_BROTLI TRUE CACHE BOOL "" FORCE)
set(SKIP_INSTALL_ALL TRUE CACHE BOOL "" FORCE)
add_subdirectory("${FT_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/freetype" EXCLUDE_FROM_ALL)
target_compile_options(freetype PRIVATE -O2)

target_include_directories(${COMPONENT_LIB} PUBLIC "${FT_SOURCE_DIR}/include")
target_link_libraries(${COMPONENT_LIB} PUBLIC freetype)
# IDF 用 --wrap=longjmp；确保 wrap 实现不被 GC 掉
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u __wrap_longjmp")
