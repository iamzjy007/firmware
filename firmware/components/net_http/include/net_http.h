/**
 * @file net_http.h
 * @brief 局域网传书 / 控书 HTTP 服务（书单页 Wi‑Fi 有 IP 时自动开启）。
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NET_HTTP_PORT 80

void net_http_start(void);
void net_http_stop(void);
bool net_http_running(void);
void net_http_set_pairing_enabled(bool enabled);
void net_http_confirm_ota(void);

/** 网页上传/删除后置位；书单 UI 轮询后 clear。 */
bool net_http_books_dirty(void);
void net_http_clear_books_dirty(void);

#ifdef __cplusplus
}
#endif
