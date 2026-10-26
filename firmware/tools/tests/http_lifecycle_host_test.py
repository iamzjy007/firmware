#!/usr/bin/env python3
"""Exercise actual HTTP stop/session functions with a deterministic task/socket SDK shim.
This verifies application ownership/timeout state transitions, not scheduler/TCP behavior.
"""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root/'components/net_http/net_http.c').read_text()

def function(signature):
    begin = source.index(signature)
    brace = source.index('{', begin)
    depth, end = 1, brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[begin:end]

harness = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#define ESP_OK 0
#define ESP_FAIL (-1)
#define pdPASS 1
#define SHUT_RDWR 2
#define pdMS_TO_TICKS(x) (x)
#define ESP_LOGW(...) ((void)0)
typedef int esp_err_t;
typedef void* httpd_handle_t;
static const char* TAG;
static httpd_handle_t s_srv;
static bool s_stopping, s_stop_task_live, s_transfer_active;
static int s_session_fds[2]={-1,-1};
static int lock_depth, creates, stops, shutdowns, closes, deletes;
static int64_t now;
static bool fail_create, finish_transfer_on_delay;
static void (*pending_task)(void*);
static void state_lock(void) { assert(lock_depth==0); lock_depth++; }
static void state_unlock(void) { assert(lock_depth==1); lock_depth--; }
static int64_t esp_timer_get_time(void) { return now; }
static void vTaskDelay(int ticks) { now += (int64_t)ticks*1000; if(finish_transfer_on_delay) s_transfer_active=false; }
static void vTaskDelete(void* task) { (void)task; assert(lock_depth==0); deletes++; }
static int shutdown(int fd,int how) { assert(lock_depth==1&&fd>=0&&how==SHUT_RDWR); shutdowns++; return 0; }
static int close(int fd) { assert(lock_depth==1&&fd>=0); closes++; return 0; }
static int xTaskCreate(void (*fn)(void*), const char* name, int stack, void* arg, int priority, void* handle) {
 (void)name;(void)stack;(void)arg;(void)priority;(void)handle;
 assert(lock_depth==1); creates++; if(fail_create) { fail_create=false; return 0; } pending_task=fn; return pdPASS;
}
static void session_close(httpd_handle_t server,int fd);
static esp_err_t httpd_stop(httpd_handle_t server) {
 assert(lock_depth==0&&!s_transfer_active&&server==s_srv); stops++;
 for(int i=0;i<2;i++) if(s_session_fds[i]>=0)session_close(server,s_session_fds[i]);
 return ESP_OK;
}
'''
for signature in ['bool net_http_running(void)', 'bool net_http_stopping(void)',
                  'bool net_http_stop_ready(void)', 'bool net_http_transfer_busy(void)',
                  'static esp_err_t session_open(', 'static void session_close(',
                  'static void stop_worker(', 'static bool begin_stop(void)',
                  'bool net_http_stop(void)']:
    harness += function(signature) + '\n'
harness += r'''
static void reset(void) {
 s_srv=(void*)1; s_stopping=s_stop_task_live=s_transfer_active=false;
 s_session_fds[0]=s_session_fds[1]=-1; now=0; fail_create=finish_transfer_on_delay=false;
 pending_task=0; creates=stops=shutdowns=closes=deletes=0;
}
int main(void) {
 reset(); assert(session_open(s_srv,12)==ESP_OK); assert(session_open(s_srv,13)==ESP_OK);
 assert(session_open(s_srv,14)==ESP_FAIL); assert(!net_http_stop()); assert(now>=3000000);
 assert(creates==1&&stops==0&&s_stopping); int64_t before=now;
 assert(!net_http_stop()); assert(now==before&&creates==1); assert(!net_http_running());
 pending_task(0); assert(stops==1&&closes==2&&net_http_stop_ready());
 assert(net_http_stop()&&stops==1); /* repeated stop cannot double-delete */
 reset(); fail_create=true; assert(!net_http_stop()&&s_stopping&&!s_stop_task_live&&creates==1);
 before=now; assert(!net_http_stop()&&creates==2&&now==before); pending_task(0); assert(net_http_stop_ready());
 reset(); s_transfer_active=true; assert(!net_http_stop()&&stops==0);
 finish_transfer_on_delay=true; pending_task(0); assert(stops==1&&net_http_stop_ready());
 puts("PASS: two-session budget, single stop owner, bounded first wait/nonblocking retry, task-create retry, transfer-before-server teardown");
}
'''
with tempfile.TemporaryDirectory(prefix='http-lifecycle-host-') as directory:
    work = Path(directory)
    (work/'test.c').write_text(harness)
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-variable', str(work/'test.c'), '-o', str(work/'test')], check=True)
    subprocess.run([str(work/'test')], check=True)
