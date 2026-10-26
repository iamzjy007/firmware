/**
 * @file net_http.c
 * @brief 局域网控制端：列表 / 多选删除 / 上传 TXT·EPUB·EPB。
 */
#include "net_http.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cJSON.h>
#include <esp_heap_caps.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_http_server.h>
#include <esp_log.h>
#include <esp_netif.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <nvs.h>

#include "sdcard_fs.h"
#include "storage_txn.h"

static const char* TAG = "net_http";

static httpd_handle_t s_srv;
static bool s_dirty;
static bool s_pairing_enabled;
static char s_device_token[33];

void net_http_set_pairing_enabled(bool enabled) {
    s_pairing_enabled = enabled;
}

static bool load_device_token(void) {
    if (s_device_token[0]) {
        return true;
    }
    nvs_handle_t nvs;
    if (nvs_open("net_http", NVS_READWRITE, &nvs) != ESP_OK) {
        return false;
    }
    size_t token_size = sizeof(s_device_token);
    esp_err_t err = nvs_get_str(nvs, "token", s_device_token, &token_size);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        uint8_t random[16];
        esp_fill_random(random, sizeof(random));
        for (size_t i = 0; i < sizeof(random); i++) {
            snprintf(s_device_token + i * 2, 3, "%02x", random[i]);
        }
        err = nvs_set_str(nvs, "token", s_device_token);
        if (err == ESP_OK) {
            err = nvs_commit(nvs);
        }
    }
    nvs_close(nvs);
    return err == ESP_OK && strlen(s_device_token) == 32;
}

static bool token_equal(const char* supplied) {
    if (!supplied || strlen(supplied) != 32 || !load_device_token()) {
        return false;
    }
    unsigned diff = 0;
    for (size_t i = 0; i < 32; i++) {
        diff |= (unsigned)(uint8_t)supplied[i] ^ (unsigned)(uint8_t)s_device_token[i];
    }
    return diff == 0;
}

static bool authorized(httpd_req_t* req) {
    size_t len = httpd_req_get_hdr_value_len(req, "X-Device-Token");
    if (len != 32) {
        return false;
    }
    char token[33];
    return httpd_req_get_hdr_value_str(req, "X-Device-Token", token, sizeof(token)) == ESP_OK &&
           token_equal(token);
}

void net_http_clear_books_dirty(void) {
    s_dirty = false;
}

bool net_http_books_dirty(void) {
    return s_dirty;
}

bool net_http_running(void) {
    return s_srv != NULL;
}

static void mark_dirty(void) {
    s_dirty = true;
}

static esp_err_t send_json(httpd_req_t* req, int code, const char* json) {
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    const char* status = "500 Internal Server Error";
    if (code == 200) {
        status = "200 OK";
    } else if (code == 400) {
        status = "400 Bad Request";
    } else if (code == 401) {
        status = "401 Unauthorized";
    } else if (code == 403) {
        status = "403 Forbidden";
    } else if (code == 413) {
        status = "413 Content Too Large";
    }
    httpd_resp_set_status(req, status);
    return httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
}

static bool require_auth(httpd_req_t* req) {
    if (authorized(req)) {
        return true;
    }
    send_json(req, 401, "{\"error\":\"unauthorized\"}");
    return false;
}

/* ---- 嵌入式控制页 ---- */
static const char* PAGE_HTML =
    "<!DOCTYPE html><html lang=zh-CN><head><meta charset=utf-8>"
    "<meta name=viewport content=\"width=device-width,initial-scale=1\">"
    "<title>EPDiy 传书</title>"
    "<style>"
    "body{font-family:system-ui,sans-serif;margin:12px;max-width:720px;background:#f6f6f4;color:#222}"
    "h1{font-size:1.25rem;margin:0 0 8px}"
    ".card{background:#fff;border:1px solid #ddd;border-radius:10px;padding:12px;margin:10px 0}"
    "table{width:100%;border-collapse:collapse;font-size:14px}"
    "th,td{padding:8px 4px;border-bottom:1px solid #eee;text-align:left;word-break:break-all}"
    "button,.btn{appearance:none;border:0;border-radius:8px;padding:10px 14px;font-size:15px;background:#1a1a1a;color:#fff}"
    "button.secondary{background:#eee;color:#111}"
    "button.danger{background:#b00020}"
    "button:disabled{opacity:.45}"
    "input[type=file]{width:100%;margin:8px 0}"
    "#msg{min-height:1.2em;margin:8px 0;color:#444;font-size:14px}"
    ".row{display:flex;gap:8px;flex-wrap:wrap;align-items:center}"
    ".muted{color:#777;font-size:13px}"
    "</style></head><body>"
    "<h1>EPDiy 局域网传书</h1>"
    "<p class=muted id=meta>加载中…</p>"
    "<div class=card>"
    "<div class=row>"
    "<button type=button onclick=loadBooks()>刷新列表</button>"
    "<button type=button class=secondary onclick=toggleAll(true)>全选</button>"
    "<button type=button class=secondary onclick=toggleAll(false)>取消全选</button>"
    "<button type=button class=danger id=delBtn onclick=deleteSelected() disabled>删除所选</button>"
    "</div>"
    "<div id=msg></div>"
    "<table><thead><tr><th style=\"width:36px\"></th><th>书名</th><th style=\"width:72px\">大小</th></tr></thead>"
    "<tbody id=list></tbody></table>"
    "</div>"
    "<div class=card>"
    "<b>上传 TXT / EPUB / EPB</b>"
    "<input type=file id=file accept=.txt,.epub,.epb,text/plain,application/epub+zip,application/octet-stream multiple>"
    "<div class=row><button type=button onclick=uploadFiles()>开始上传</button></div>"
    "<p class=muted>文件写入 SD 卡 books/ 目录；上传后回阅读器书单长按 SELECT 进设置再返回，或点刷新。</p>"
    "</div>"
    "<script>"
    "let books=[];let token=localStorage.getItem('epdiyToken')||'';"
    "const $=id=>document.getElementById(id);"
    "async function ensureToken(){if(token)return true;try{const r=await fetch('/api/pair');const j=await r.json();"
    "if(r.ok&&j.token){token=j.token;localStorage.setItem('epdiyToken',token);return true}}catch(_){}return false}"
    "function authHeaders(extra){return Object.assign({'X-Device-Token':token},extra||{})}"
    "function fmt(n){if(n>=1048576)return(n/1048576).toFixed(1)+'MB';if(n>=1024)return(n/1024).toFixed(0)+'KB';return n+'B'}"
    "function setMsg(t,ok){$('msg').textContent=t||'';$('msg').style.color=ok===false?'#b00020':'#444'}"
    "function syncDel(){const n=[...document.querySelectorAll('.ck:checked')].length;$('delBtn').disabled=n===0;$('delBtn').textContent=n?'删除所选('+n+')':'删除所选'}"
    "function toggleAll(on){document.querySelectorAll('.ck').forEach(c=>c.checked=on);syncDel()}"
    "function render(){"
    "const tb=$('list');tb.innerHTML='';"
    "if(!books.length){tb.innerHTML='<tr><td colspan=3 class=muted>暂无书籍</td></tr>';syncDel();return}"
    "books.forEach((b,i)=>{"
    "const tr=document.createElement('tr');"
    "tr.innerHTML=`<td><input class=ck type=checkbox data-i=${i}></td><td>${esc(b.name)}</td><td>${fmt(b.size||0)}</td>`;"
    "tb.appendChild(tr)}"
    ");"
    "document.querySelectorAll('.ck').forEach(c=>c.onchange=syncDel);syncDel()}"
    "function esc(s){return String(s).replace(/[&<>\"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','\"':'&quot;',\"'\":'&#39;'}[c]))}"
    "async function loadBooks(){"
    "try{const r=await fetch('/api/books');const j=await r.json();books=j.books||[];"
    "$('meta').textContent=`设备 ${j.ip||''} · 共 ${books.length} 本 · 端口 ${j.port||80}`;"
    "render();setMsg('已刷新',true)}catch(e){setMsg('刷新失败: '+e,false)}}"
    "async function deleteSelected(){"
    "const names=[...document.querySelectorAll('.ck:checked')].map(c=>books[+c.dataset.i].name);"
    "if(!names.length)return;if(!confirm('确认删除 '+names.length+' 本？\\n'+names.join('\\n')))return;"
    "setMsg('删除中…');"
    "try{if(!await ensureToken())throw new Error('请先在设备上打开蓝牙配网');const r=await fetch('/api/delete',{method:'POST',headers:authHeaders({'Content-Type':'application/json'}),body:JSON.stringify({names})});"
    "const j=await r.json();if(!r.ok)throw new Error(j.error||r.status);"
    "setMsg('已删除 '+ (j.deleted||0) +' 本'+(j.failed?('，失败 '+j.failed):''),true);await loadBooks()}"
    "catch(e){setMsg('删除失败: '+e,false)}}"
    "async function uploadFiles(){"
    "const input=$('file');const files=[...input.files];if(!files.length){setMsg('请先选择文件',false);return}"
    "for(const f of files){"
    "setMsg('上传 '+f.name+' …');"
    "const fd=new FormData();fd.append('file',f,f.name);"
    "try{if(!await ensureToken())throw new Error('请先在设备上打开蓝牙配网');const r=await fetch('/api/upload',{method:'POST',headers:authHeaders(),body:fd});const t=await r.text();"
    "let j={};try{j=JSON.parse(t)}catch(_){}"
    "if(!r.ok)throw new Error(j.error||t||r.status);setMsg('已上传 '+f.name,true)}"
    "catch(e){setMsg('上传失败 '+f.name+': '+e,false);return}}"
    "input.value='';await loadBooks()}"
    "ensureToken().then(loadBooks);"
    "</script></body></html>";

static void get_ip_str(char* out, size_t n) {
    out[0] = 0;
    esp_netif_t* netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (!netif) {
        return;
    }
    esp_netif_ip_info_t ip;
    if (esp_netif_get_ip_info(netif, &ip) == ESP_OK) {
        snprintf(out, n, IPSTR, IP2STR(&ip.ip));
    }
}

static esp_err_t h_root(httpd_req_t* req) {
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, PAGE_HTML, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t h_api_books(httpd_req_t* req) {
    sdcard_book_t* books = heap_caps_calloc(SDCARD_MAX_BOOKS, sizeof(sdcard_book_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!books) {
        books = calloc(SDCARD_MAX_BOOKS, sizeof(sdcard_book_t));
    }
    if (!books) {
        return send_json(req, 500, "{\"error\":\"oom\"}");
    }
    int n = sdcard_fs_scan_books(books, SDCARD_MAX_BOOKS);
    if (n < 0) {
        n = 0;
    }
    cJSON* root = cJSON_CreateObject();
    char ip[24];
    get_ip_str(ip, sizeof(ip));
    cJSON_AddStringToObject(root, "ip", ip);
    cJSON_AddNumberToObject(root, "port", NET_HTTP_PORT);
    cJSON_AddNumberToObject(root, "count", n);
    cJSON* arr = cJSON_AddArrayToObject(root, "books");
    for (int i = 0; i < n; i++) {
        cJSON* o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "name", books[i].name);
        cJSON_AddNumberToObject(o, "size", books[i].size);
        cJSON_AddNumberToObject(o, "mtime", books[i].mtime);
        cJSON_AddItemToArray(arr, o);
    }
    char* s = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    free(books);
    if (!s) {
        return send_json(req, 500, "{\"error\":\"json\"}");
    }
    esp_err_t err = send_json(req, 200, s);
    free(s);
    return err;
}

static esp_err_t h_api_delete(httpd_req_t* req) {
    if (!require_auth(req)) {
        return ESP_OK;
    }
    int total = req->content_len;
    if (total <= 0 || total > 8192) {
        return send_json(req, 400, "{\"error\":\"bad body\"}");
    }
    char* body = calloc(1, (size_t)total + 1);
    if (!body) {
        return send_json(req, 500, "{\"error\":\"oom\"}");
    }
    int got = 0;
    while (got < total) {
        int r = httpd_req_recv(req, body + got, total - got);
        if (r <= 0) {
            free(body);
            return send_json(req, 500, "{\"error\":\"recv\"}");
        }
        got += r;
    }
    cJSON* root = cJSON_Parse(body);
    free(body);
    if (!root) {
        return send_json(req, 400, "{\"error\":\"json\"}");
    }
    cJSON* names = cJSON_GetObjectItem(root, "names");
    if (!cJSON_IsArray(names)) {
        cJSON_Delete(root);
        return send_json(req, 400, "{\"error\":\"need names[]\"}");
    }
    int deleted = 0, failed = 0;
    cJSON* it;
    cJSON_ArrayForEach(it, names) {
        if (!cJSON_IsString(it) || !it->valuestring) {
            failed++;
            continue;
        }
        if (sdcard_fs_delete_book(it->valuestring)) {
            deleted++;
        } else {
            failed++;
        }
    }
    cJSON_Delete(root);
    if (deleted > 0) {
        mark_dirty();
    }
    char resp[96];
    snprintf(resp, sizeof(resp), "{\"ok\":true,\"deleted\":%d,\"failed\":%d}", deleted, failed);
    return send_json(req, 200, resp);
}

static bool extract_boundary(const char* ctype, char* out, size_t n) {
    if (!ctype || !out || n < 8) {
        return false;
    }
    const char* p = strstr(ctype, "boundary=");
    if (!p) {
        return false;
    }
    p += 9;
    if (*p == '"' || *p == '\'') {
        p++;
    }
    size_t i = 0;
    while (p[i] && p[i] != ';' && p[i] != '"' && p[i] != '\'' && p[i] != ' ' && p[i] != '\r' && p[i] != '\n' &&
           i + 1 < n) {
        out[i] = p[i];
        i++;
    }
    out[i] = 0;
    return i > 0;
}

static bool extract_filename(const char* headers, char* out, size_t n) {
    const char* p = strstr(headers, "filename=\"");
    if (!p) {
        p = strstr(headers, "filename=");
        if (!p) {
            return false;
        }
        p += 9;
        if (*p == '"') {
            p++;
        }
    } else {
        p += 10;
    }
    size_t i = 0;
    while (p[i] && p[i] != '"' && p[i] != '\r' && p[i] != '\n' && p[i] != ';' && i + 1 < n) {
        /* 剥掉路径，只留 basename */
        if (p[i] == '/' || p[i] == '\\') {
            i++;
            out[0] = 0;
            size_t j = 0;
            while (p[i] && p[i] != '"' && p[i] != '\r' && p[i] != '\n' && p[i] != ';' && j + 1 < n) {
                out[j++] = p[i++];
            }
            out[j] = 0;
            return j > 0;
        }
        out[i] = p[i];
        i++;
    }
    out[i] = 0;
    return i > 0;
}

/**
 * 简易 multipart：流式写入第一个 file 字段到 books/。
 * 大文件不整包进 RAM。
 */
static esp_err_t h_api_upload(httpd_req_t* req) {
    if (!require_auth(req)) {
        return ESP_OK;
    }
    char ctype[128] = {0};
    if (httpd_req_get_hdr_value_str(req, "Content-Type", ctype, sizeof(ctype)) != ESP_OK) {
        return send_json(req, 400, "{\"error\":\"no content-type\"}");
    }
    char boundary[72];
    if (!extract_boundary(ctype, boundary, sizeof(boundary))) {
        return send_json(req, 400, "{\"error\":\"no boundary\"}");
    }

    const size_t chunk = 4096;
    char* buf = heap_caps_malloc(chunk + 8, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        buf = malloc(chunk + 8);
    }
    if (!buf) {
        return send_json(req, 500, "{\"error\":\"oom\"}");
    }

    /* 先读出头部，找 filename 与正文起点 */
    char head[1024];
    size_t head_len = 0;
    int remain = req->content_len;
    bool found_body = false;
    char fname[SDCARD_NAME_MAX];
    fname[0] = 0;

    while (remain > 0 && head_len + 1 < sizeof(head) && !found_body) {
        int want = (int)(sizeof(head) - 1 - head_len);
        if (want > remain) {
            want = remain;
        }
        if (want > (int)chunk) {
            want = (int)chunk;
        }
        int r = httpd_req_recv(req, buf, want);
        if (r <= 0) {
            free(buf);
            return send_json(req, 500, "{\"error\":\"recv head\"}");
        }
        remain -= r;
        if (head_len + (size_t)r >= sizeof(head)) {
            free(buf);
            return send_json(req, 400, "{\"error\":\"header too large\"}");
        }
        memcpy(head + head_len, buf, (size_t)r);
        head_len += (size_t)r;
        head[head_len] = 0;
        char* sep = strstr(head, "\r\n\r\n");
        if (sep) {
            *sep = 0;
            if (!extract_filename(head, fname, sizeof(fname))) {
                free(buf);
                return send_json(req, 400, "{\"error\":\"no filename\"}");
            }
            if (!sdcard_fs_book_name_ok(fname)) {
                free(buf);
                return send_json(req, 400, "{\"error\":\"bad name (need .txt/.epub/.epb)\"}");
            }
            size_t body_off = (size_t)(sep + 4 - head);
            size_t leftover = head_len - body_off;
            if (leftover > 0) {
                memmove(buf, head + body_off, leftover);
            }
            head_len = leftover; /* reuse as leftover count in buf */
            found_body = true;
            break;
        }
    }
    if (!found_body) {
        free(buf);
        return send_json(req, 400, "{\"error\":\"no multipart body\"}");
    }

    char path[320];
    if (!sdcard_fs_book_path(fname, path, sizeof(path))) {
        free(buf);
        return send_json(req, 400, "{\"error\":\"path\"}");
    }
    storage_txn_t* txn = storage_txn_begin(path);
    if (!txn) {
        free(buf);
        return send_json(req, 500, "{\"error\":\"open sd\"}");
    }

    char dash_boundary[80];
    snprintf(dash_boundary, sizeof(dash_boundary), "\r\n--%s", boundary);
    size_t blen = strlen(dash_boundary);

    /* 滑动窗口：buf 前 head_len 字节是已读未写数据 */
    size_t have = head_len;
    bool done = false;
    uint32_t written = 0;
    while (!done) {
        if (remain > 0 && have < chunk) {
            int want = (int)(chunk - have);
            if (want > remain) {
                want = remain;
            }
            int r = httpd_req_recv(req, buf + have, want);
            if (r <= 0) {
                storage_txn_abort(txn);
                free(buf);
                return send_json(req, 500, "{\"error\":\"recv body\"}");
            }
            remain -= r;
            have += (size_t)r;
        }

        /* 在缓冲里找 boundary */
        char* hit = NULL;
        if (have >= blen) {
            for (size_t i = 0; i + blen <= have; i++) {
                if (memcmp(buf + i, dash_boundary, blen) == 0) {
                    hit = buf + i;
                    break;
                }
            }
        }
        if (hit) {
            size_t data_len = (size_t)(hit - buf);
            if (data_len > 0) {
                if (!storage_txn_write(txn, buf, data_len)) {
                    storage_txn_abort(txn);
                    free(buf);
                    return send_json(req, 500, "{\"error\":\"write\"}");
                }
                written += (uint32_t)data_len;
            }
            done = true;
            /* 把剩余请求体读完，避免连接挂住 */
            while (remain > 0) {
                int want = remain > (int)chunk ? (int)chunk : remain;
                int r = httpd_req_recv(req, buf, want);
                if (r <= 0) {
                    break;
                }
                remain -= r;
            }
            break;
        }

        /* 保留 blen-1 字节，其余写入（避免边界跨块） */
        if (have > blen - 1) {
            size_t flush = have - (blen - 1);
            if (!storage_txn_write(txn, buf, flush)) {
                storage_txn_abort(txn);
                free(buf);
                return send_json(req, 500, "{\"error\":\"write\"}");
            }
            written += (uint32_t)flush;
            memmove(buf, buf + flush, blen - 1);
            have = blen - 1;
        } else if (remain <= 0) {
            /* Multipart 必须有结束 boundary；截断请求不得发布半个文件。 */
            storage_txn_abort(txn);
            free(buf);
            return send_json(req, 400, "{\"error\":\"incomplete multipart\"}");
        }
    }

    if (!storage_txn_commit(txn)) {
        free(buf);
        return send_json(req, 500, "{\"error\":\"commit\"}");
    }
    free(buf);
    mark_dirty();
    ESP_LOGI(TAG, "uploaded %s (%u bytes)", fname, (unsigned)written);

    char resp[192];
    snprintf(resp, sizeof(resp), "{\"ok\":true,\"name\":\"%s\",\"size\":%u}", fname, (unsigned)written);
    return send_json(req, 200, resp);
}


static const char* basename_from_url(const char* url) {
    const char* slash = strrchr(url, '/');
    const char* name = slash ? slash + 1 : url;
    if (!name[0]) {
        return "download.bin";
    }
    return name;
}

static bool name_from_url_ok(const char* name, char* out, size_t n) {
    if (!name || !out || n < 8) {
        return false;
    }
    /* 去掉 query */
    char tmp[SDCARD_NAME_MAX];
    size_t i = 0;
    for (; name[i] && name[i] != '?' && name[i] != '#' && i + 1 < sizeof(tmp); i++) {
        tmp[i] = name[i];
    }
    tmp[i] = 0;
    if (!sdcard_fs_book_name_ok(tmp)) {
        return false;
    }
    snprintf(out, n, "%s", tmp);
    return true;
}

typedef struct {
    storage_txn_t* txn;
    uint8_t* buffer;
    size_t buffered;
    size_t capacity;
    uint32_t written;
    bool ok;
} fetch_ctx_t;

#define FETCH_HTTP_BUFFER_SIZE (16 * 1024)
#define FETCH_WRITE_BUFFER_SIZE (32 * 1024)

static bool fetch_flush(fetch_ctx_t* ctx) {
    if (!ctx || !ctx->txn || !ctx->buffered) {
        return true;
    }
    if (!storage_txn_write(ctx->txn, ctx->buffer, ctx->buffered)) {
        ctx->ok = false;
        return false;
    }
    ctx->written += (uint32_t)ctx->buffered;
    ctx->buffered = 0;
    return true;
}

static esp_err_t fetch_http_event(esp_http_client_event_t* evt) {
    fetch_ctx_t* ctx = (fetch_ctx_t*)evt->user_data;
    if (!ctx || !ctx->txn) {
        return ESP_OK;
    }
    if (evt->event_id == HTTP_EVENT_ON_DATA && evt->data && evt->data_len > 0) {
        const uint8_t* source = (const uint8_t*)evt->data;
        size_t remaining = (size_t)evt->data_len;
        while (remaining > 0) {
            size_t available = ctx->capacity - ctx->buffered;
            size_t copied = remaining < available ? remaining : available;
            memcpy(ctx->buffer + ctx->buffered, source, copied);
            ctx->buffered += copied;
            source += copied;
            remaining -= copied;
            if (ctx->buffered == ctx->capacity && !fetch_flush(ctx)) {
                return ESP_FAIL;
            }
        }
    }
    return ESP_OK;
}

static esp_err_t h_api_status(httpd_req_t* req) {
    char ip[24];
    get_ip_str(ip, sizeof(ip));
    const esp_partition_t* running = esp_ota_get_running_partition();
    char buf[192];
    snprintf(
        buf, sizeof(buf),
        "{\"ok\":true,\"ip\":\"%s\",\"wifi\":%s,\"http\":true,\"auth\":true,\"port\":%d,\"ota\":\"%s\"}",
        ip, ip[0] ? "true" : "false", NET_HTTP_PORT, running ? running->label : "unknown"
    );
    return send_json(req, 200, buf);
}

static esp_err_t h_api_pair(httpd_req_t* req) {
    if (!s_pairing_enabled) {
        return send_json(req, 403, "{\"error\":\"pairing closed\"}");
    }
    if (!load_device_token()) {
        return send_json(req, 500, "{\"error\":\"token unavailable\"}");
    }
    char response[80];
    snprintf(response, sizeof(response), "{\"ok\":true,\"token\":\"%s\"}", s_device_token);
    return send_json(req, 200, response);
}

static void ota_reboot_task(void* arg) {
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(1200));
    esp_restart();
}

static esp_err_t h_api_ota(httpd_req_t* req) {
    if (!require_auth(req)) {
        return ESP_OK;
    }
    const esp_partition_t* update = esp_ota_get_next_update_partition(NULL);
    if (!update || req->content_len <= 0 || (size_t)req->content_len > update->size) {
        return send_json(req, 413, "{\"error\":\"image size\"}");
    }
    esp_ota_handle_t ota = 0;
    esp_err_t err = esp_ota_begin(update, (size_t)req->content_len, &ota);
    if (err != ESP_OK) {
        return send_json(req, 500, "{\"error\":\"ota begin\"}");
    }
    uint8_t* buffer = heap_caps_malloc(4096, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!buffer) {
        esp_ota_abort(ota);
        return send_json(req, 500, "{\"error\":\"oom\"}");
    }
    int remaining = req->content_len;
    while (remaining > 0) {
        int wanted = remaining > 4096 ? 4096 : remaining;
        int received = httpd_req_recv(req, (char*)buffer, wanted);
        if (received <= 0 || esp_ota_write(ota, buffer, (size_t)received) != ESP_OK) {
            free(buffer);
            esp_ota_abort(ota);
            return send_json(req, 500, "{\"error\":\"ota write\"}");
        }
        remaining -= received;
    }
    free(buffer);
    err = esp_ota_end(ota);
    if (err != ESP_OK || esp_ota_set_boot_partition(update) != ESP_OK) {
        return send_json(req, 500, "{\"error\":\"ota verify\"}");
    }
    ESP_LOGI(TAG, "OTA accepted partition=%s size=%d", update->label, req->content_len);
    esp_err_t response = send_json(req, 200, "{\"ok\":true,\"reboot\":true}");
    xTaskCreate(ota_reboot_task, "ota_reboot", 3072, NULL, 5, NULL);
    return response;
}

void net_http_confirm_ota(void) {
    const esp_partition_t* running = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    if (running && esp_ota_get_state_partition(running, &state) == ESP_OK &&
        state == ESP_OTA_IMG_PENDING_VERIFY) {
        esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
        ESP_LOGI(TAG, "OTA health confirmation: %s", esp_err_to_name(err));
    }
}

/**
 * POST /api/fetch_url  {"url":"https://.../logic.epub","name":"logic.epub"}
 * name 可选；默认取 URL 末段。写入 SD books/，供小程序远程点播。
 */
static esp_err_t h_api_fetch_url(httpd_req_t* req) {
    if (!require_auth(req)) {
        return ESP_OK;
    }
    int total = req->content_len;
    if (total <= 0 || total > 2048) {
        return send_json(req, 400, "{\"error\":\"bad body\"}");
    }
    char* body = calloc(1, (size_t)total + 1);
    if (!body) {
        return send_json(req, 500, "{\"error\":\"oom\"}");
    }
    int got = 0;
    while (got < total) {
        int r = httpd_req_recv(req, body + got, total - got);
        if (r <= 0) {
            free(body);
            return send_json(req, 500, "{\"error\":\"recv\"}");
        }
        got += r;
    }
    cJSON* root = cJSON_Parse(body);
    free(body);
    if (!root) {
        return send_json(req, 400, "{\"error\":\"json\"}");
    }
    cJSON* jurl = cJSON_GetObjectItem(root, "url");
    cJSON* jname = cJSON_GetObjectItem(root, "name");
    if (!cJSON_IsString(jurl) || !jurl->valuestring || !jurl->valuestring[0]) {
        cJSON_Delete(root);
        return send_json(req, 400, "{\"error\":\"need url\"}");
    }
    const char* url = jurl->valuestring;
    char fname[SDCARD_NAME_MAX];
    if (cJSON_IsString(jname) && jname->valuestring && jname->valuestring[0]) {
        if (!sdcard_fs_book_name_ok(jname->valuestring)) {
            cJSON_Delete(root);
            return send_json(req, 400, "{\"error\":\"bad name\"}");
        }
        snprintf(fname, sizeof(fname), "%s", jname->valuestring);
    } else if (!name_from_url_ok(basename_from_url(url), fname, sizeof(fname))) {
        cJSON_Delete(root);
        return send_json(req, 400, "{\"error\":\"bad url name\"}");
    }

    char path[384];
    if (!sdcard_fs_book_path(fname, path, sizeof(path))) {
        cJSON_Delete(root);
        return send_json(req, 500, "{\"error\":\"path\"}");
    }
    storage_txn_t* txn = storage_txn_begin(path);
    if (!txn) {
        cJSON_Delete(root);
        return send_json(req, 500, "{\"error\":\"open\"}");
    }

    uint8_t* fetch_buffer = heap_caps_malloc(
        FETCH_WRITE_BUFFER_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
    );
    if (!fetch_buffer) {
        storage_txn_abort(txn);
        cJSON_Delete(root);
        return send_json(req, 500, "{\"error\":\"oom\"}");
    }
    fetch_ctx_t ctx = {
        .txn = txn,
        .buffer = fetch_buffer,
        .buffered = 0,
        .capacity = FETCH_WRITE_BUFFER_SIZE,
        .written = 0,
        .ok = true,
    };
    esp_http_client_config_t cfg = {
        .url = url,
        .event_handler = fetch_http_event,
        .user_data = &ctx,
        .timeout_ms = 60000,
        .buffer_size = FETCH_HTTP_BUFFER_SIZE,
        .buffer_size_tx = 1024,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    esp_err_t err = ESP_FAIL;
    int status = 0;
    wifi_ps_type_t previous_ps = WIFI_PS_MIN_MODEM;
    bool restore_ps = esp_wifi_get_ps(&previous_ps) == ESP_OK;
    if (restore_ps) {
        esp_wifi_set_ps(WIFI_PS_NONE);
    }
    int64_t started_us = esp_timer_get_time();
    if (client) {
        err = esp_http_client_perform(client);
        status = esp_http_client_get_status_code(client);
        esp_http_client_cleanup(client);
    }
    if (restore_ps) {
        esp_wifi_set_ps(previous_ps);
    }
    if (err == ESP_OK && ctx.ok && status >= 200 && status < 300) {
        fetch_flush(&ctx);
    }
    int64_t elapsed_ms = (esp_timer_get_time() - started_us) / 1000;
    free(fetch_buffer);
    if (err != ESP_OK || !ctx.ok || status < 200 || status >= 300) {
        storage_txn_abort(txn);
        ESP_LOGW(TAG, "fetch fail url=%s err=%s http=%d", url, esp_err_to_name(err), status);
        cJSON_Delete(root);
        return send_json(req, 500, "{\"error\":\"fetch\"}");
    }
    if (!storage_txn_commit(txn)) {
        cJSON_Delete(root);
        return send_json(req, 500, "{\"error\":\"commit\"}");
    }
    mark_dirty();
    uint32_t speed_kbps = elapsed_ms > 0 ? (uint32_t)(((uint64_t)ctx.written * 1000) / elapsed_ms / 1024) : 0;
    ESP_LOGI(
        TAG, "fetched %s (%u bytes) in %lld ms (%u KiB/s) from %s", fname,
        (unsigned)ctx.written, (long long)elapsed_ms, (unsigned)speed_kbps, url
    );
    char resp[384];
    snprintf(
        resp, sizeof(resp),
        "{\"ok\":true,\"name\":\"%s\",\"size\":%u,\"elapsed_ms\":%lld,\"speed_kbps\":%u}",
        fname, (unsigned)ctx.written, (long long)elapsed_ms, (unsigned)speed_kbps
    );
    cJSON_Delete(root);
    return send_json(req, 200, resp);
}

static const httpd_uri_t k_uris[] = {
    {.uri = "/", .method = HTTP_GET, .handler = h_root},
    {.uri = "/api/status", .method = HTTP_GET, .handler = h_api_status},
    {.uri = "/api/pair", .method = HTTP_GET, .handler = h_api_pair},
    {.uri = "/api/books", .method = HTTP_GET, .handler = h_api_books},
    {.uri = "/api/delete", .method = HTTP_POST, .handler = h_api_delete},
    {.uri = "/api/upload", .method = HTTP_POST, .handler = h_api_upload},
    {.uri = "/api/fetch_url", .method = HTTP_POST, .handler = h_api_fetch_url},
    {.uri = "/api/ota", .method = HTTP_POST, .handler = h_api_ota},
};

void net_http_stop(void) {
    if (!s_srv) {
        return;
    }
    httpd_stop(s_srv);
    s_srv = NULL;
    ESP_LOGI(TAG, "http stopped");
}

void net_http_start(void) {
    if (s_srv) {
        return;
    }
    if (!sdcard_fs_is_mounted()) {
        ESP_LOGW(TAG, "sd not mounted, skip http");
        return;
    }
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = NET_HTTP_PORT;
    cfg.lru_purge_enable = true;
    cfg.recv_wait_timeout = 30;
    cfg.send_wait_timeout = 30;
    cfg.max_uri_handlers = 12;
    /* 默认 4096；上传在 handler 里用 PSRAM 缓冲，栈不必过大（省内部 RAM） */
    cfg.stack_size = 6144;

    esp_err_t err = httpd_start(&s_srv, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(
            TAG, "httpd_start %s internal=%uKB largest=%uKB", esp_err_to_name(err),
            (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
            (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024)
        );
        s_srv = NULL;
        return;
    }
    for (size_t i = 0; i < sizeof(k_uris) / sizeof(k_uris[0]); i++) {
        httpd_register_uri_handler(s_srv, &k_uris[i]);
    }
    char ip[24];
    get_ip_str(ip, sizeof(ip));
    ESP_LOGI(TAG, "http ready http://%s/", ip[0] ? ip : "0.0.0.0");
}
