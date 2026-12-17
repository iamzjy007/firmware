/**
 * @file book_ui.h
 * @brief 书单 + TXT 阅读状态机（三键）。
 *
 * 阅读中短按 SELECT 进入排版设置（字号、行距、边距、对齐、缩进、词间距、重排、目录）；
 * 长按 SELECT 退出阅读回书单。设置按书保存在 SD 的 sdr/ 目录，并可写成全局默认。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "epd_highlevel.h"

#ifdef __cplusplus
extern "C" {
#endif

bool book_ui_init(EpdiyHighlevelState* hl, int temperature);

/** 短按：UP/DOWN/SELECT */
bool book_ui_on_key(int key);

/** Owner only. The nonblocking callback may drain adjacent same-direction
 * presses while the TOC is locked. Zero means dispatch normally. */
unsigned book_ui_try_toc_run(int key, unsigned (*take_more)(void *), void *arg);

/** 长按：菜单里移动箭头；阅读中 UP/DOWN 调字号 */
bool book_ui_on_long_key(int key);

/** 长按后继续按住 UP/DOWN：菜单里连续移动箭头 */
bool book_ui_on_repeat(int key);

void book_ui_draw(void);

#ifdef __cplusplus
}
#endif
