#pragma once

#include <stdbool.h>
#include <stdint.h>

/** 把 jpg/jpeg/bmp 按比例缩进当前帧缓冲，居中。失败返回 false。 */
bool saver_show_file(const char* path, uint8_t* fb);
