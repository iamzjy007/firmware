cmake_minimum_required(VERSION 3.16)

# 官方 epdiy 2.1.3 作为组件直接引用（目录本身就是一个 IDF 组件）
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../epdiy")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(epd_bringup)
