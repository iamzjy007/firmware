#!/usr/bin/env python3
"""Run real HTTP deadline/escaping helpers with a deterministic SDK clock/recv shim."""
from pathlib import Path
import subprocess
import re
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'components/net_http/net_http.c').read_text()

def function(name):
    begin = source.index(name)
    begin = source.rfind('\n', 0, begin) + 1
    brace = source.index('{', begin)
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[begin:end]

harness = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#define HTTPD_SOCK_ERR_TIMEOUT (-3)
typedef struct { int calls; int timeouts; int bytes; int64_t step; } httpd_req_t;
static int64_t now, s_transfer_started, s_transfer_progress;
static bool s_stopping;
static void state_lock(void) {}
static void state_unlock(void) {}
static int64_t esp_timer_get_time(void) { return now; }
static void vTaskDelay(int ticks) { now += ticks*1000; }
static int httpd_req_recv(httpd_req_t* req, char* data, size_t count) {
 req->calls++; now += req->step;
 if (req->calls <= req->timeouts) return HTTPD_SOCK_ERR_TIMEOUT;
 int n=req->bytes; if(n>(int)count)n=(int)count; memset(data,'x',n); return n;
}
'''
harness += '\n'.join(re.findall(r'^#define TRANSFER_(?:IDLE|TOTAL)_US.*$', source, re.M)) + '\n'
harness += '\n'.join(function(name) for name in ['transfer_allowed(', 'receive_body(', 'json_escape_name('])
harness += r'''
static void reset(void) { now=0; s_transfer_started=0; s_transfer_progress=0; s_stopping=false; }
int main(void) {
 char data[64]; reset(); httpd_req_t r={.timeouts=3,.bytes=4,.step=1000000};
 assert(receive_body(&r,data,sizeof(data))==4); assert(r.calls==4); assert(s_transfer_progress==now);
 reset(); r=(httpd_req_t){.timeouts=100,.bytes=4,.step=1000000};
 assert(receive_body(&r,data,sizeof(data))==HTTPD_SOCK_ERR_TIMEOUT); assert(r.calls==10);
 reset(); now=180000000; s_transfer_progress=now; r=(httpd_req_t){.bytes=4};
 assert(receive_body(&r,data,sizeof(data))==HTTPD_SOCK_ERR_TIMEOUT); assert(r.calls==0);
 reset(); s_stopping=true; r=(httpd_req_t){.bytes=4};
 assert(receive_body(&r,data,sizeof(data))==HTTPD_SOCK_ERR_TIMEOUT); assert(r.calls==0);
 char escaped[64]; assert(json_escape_name("A\"\\\n\001中文",escaped,sizeof(escaped))>0);
 assert(!strcmp(escaped,"A\\\"\\\\\\u000a\\u0001中文"));
 assert(json_escape_name("too long",escaped,2)==0);
 puts("PASS: transient receive jitter, idle deadline, total deadline, stop cancellation, JSON control/UTF-8 escaping");
}
'''
with tempfile.TemporaryDirectory(prefix='http-deadline-host-') as directory:
    work = Path(directory)
    (work/'test.c').write_text(harness)
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', str(work/'test.c'), '-o', str(work/'test')], check=True)
    subprocess.run([str(work/'test')], check=True)
