"""Execute the production UI provisioning state functions with deterministic owners.

The functions are extracted unchanged from book_ui.c; no copied implementation
is maintained in the harness. Physical display/BLE/HTTP work is replaced by
observable owner operations and a coherent snapshot publisher.
"""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest


def extract_function(source, name):
    match = re.search(r"^static void " + re.escape(name) + r"\([^\n]*\)\s*\{", source, re.M)
    if not match:
        raise AssertionError(f"production function {name} not found")
    start = source.index("{", match.start())
    depth = 1
    end = start + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[match.start():end]


PREFIX = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sys_radio.h"
enum { UI_SYS, UI_PROV };
static int s_mode = UI_SYS;
static bool s_epd_parked, s_prov_leaving, s_rail_on;
static uint32_t s_prov_start_request, s_prov_stop_request, s_prov_seen;
static int64_t s_prov_success_ms, now_us = 1000000;
static char s_status[128];
static struct { int font_px; } s_global = {50}, s_cfg;
static unsigned close_count, prepare_count, font_park_count, font_unpark_count;
static unsigned park_count, unpark_count, prov_draw_count, sys_draw_count, poweroff_count;
static unsigned start_count, stop_count, snapshot_count;
static bool accepting = true, http_stopping;
static uint32_t next_request;
static sys_radio_snapshot_t current_radio, publish_radio;
static uint32_t publish_at_result;
static struct { bool completed, ok; } results[32];

static void close_book(void) { close_count++; }
static void prepare_memory_for_open(void) { prepare_count++; }
static void font_render_park_for_radio(void) { font_park_count++; }
static void font_render_unpark_after_radio(void) {
    assert(current_radio.resources_released && !current_radio.prov_active && !http_stopping);
    font_unpark_count++;
}
static void font_render_set_px(int px) { s_cfg.font_px = px; }
static int font_render_get_px(void) { return s_cfg.font_px; }
void sys_radio_refresh_prov_name(void) {}
const char* sys_radio_wifi_text(void) { return current_radio.wifi_text; }
static void draw_prov(void) { assert(s_mode == UI_PROV); prov_draw_count++; }
static void draw_sys(void) { assert(s_mode == UI_SYS); sys_draw_count++; }
static void board_seller_v7_force_poweroff(void) { poweroff_count++; }
static void epd_park_for_blufi(void) { s_epd_parked = true; park_count++; }
static void epd_unpark_after_blufi(void) {
    assert(current_radio.resources_released && !current_radio.prov_active && !http_stopping);
    assert(s_epd_parked);
    s_epd_parked = false;
    unpark_count++;
}
static int64_t esp_timer_get_time(void) { return now_us; }
static bool net_http_stopping(void) { return http_stopping; }
bool sys_radio_request(sys_radio_request_t request, uint32_t* id) {
    if (!accepting) return false;
    assert(next_request + 1 < sizeof(results)/sizeof(results[0]));
    *id = ++next_request;
    if (request == SYS_RADIO_PROV_START) start_count++;
    else { assert(request == SYS_RADIO_PROV_STOP); stop_count++; }
    return true;
}
bool sys_radio_request_result(uint32_t id, bool* completed, bool* ok) {
    assert(id > 0 && id <= next_request);
    *completed = results[id].completed;
    *ok = results[id].ok;
    if (*completed && id == publish_at_result) {
        current_radio = publish_radio;
        publish_at_result = 0;
    }
    return true;
}
void sys_radio_snapshot(sys_radio_snapshot_t* out) { *out = current_radio; snapshot_count++; }
'''

SCENARIOS = r'''
static void state(bool active, bool released, bool busy, const char* status) {
    current_radio.prov_active = active;
    current_radio.resources_released = released;
    current_radio.busy = busy;
    strcpy(current_radio.prov_status, status);
    strcpy(current_radio.wifi_text, "192.168.1.2");
    current_radio.prov_seq++;
}
static void result(uint32_t id, bool ok) { results[id].completed = true; results[id].ok = ok; }
static void pending_start(void) {
    state(false, true, false, "未启动");
    enter_prov();
    assert(start_count == 1 && s_prov_start_request == 1 && s_epd_parked);
    assert(close_count == 1 && prepare_count == 1 && font_park_count == 1 && prov_draw_count == 1);
}
static void active_start(const char* status) {
    pending_start();
    state(true, false, false, status);
    result(s_prov_start_request, true);
    maybe_refresh_prov();
    assert(!s_prov_start_request && s_epd_parked && !unpark_count);
}
static void publish_on_result(uint32_t id, bool active, bool released, const char* status) {
    publish_radio = current_radio;
    publish_radio.prov_active = active;
    publish_radio.resources_released = released;
    publish_radio.busy = false;
    publish_radio.prov_seq++;
    strcpy(publish_radio.prov_status, status);
    publish_at_result = id;
}

static void success_without_keys(void) {
    active_start("配网成功");
    assert(s_prov_success_ms == 1000 && stop_count == 0);
    now_us = 3499000;
    maybe_refresh_prov();
    assert(stop_count == 0 && unpark_count == 0);
    now_us = 3500000;
    maybe_refresh_prov();
    assert(stop_count == 1 && s_prov_stop_request != 0 && unpark_count == 0);
    result(s_prov_stop_request, true);
    publish_on_result(s_prov_stop_request, false, true, "配网成功");
    maybe_refresh_prov();
    assert(unpark_count == 1 && !s_epd_parked && !s_prov_stop_request);
    assert(prov_draw_count == 2 && s_mode == UI_PROV && font_unpark_count == 0);
    assert(strcmp(s_status, "配网成功") == 0 && s_prov_seen == current_radio.prov_seq);
    puts("PASS: success advances after 2.5 seconds of owner polls without any key");
}

static void start_failure_release(void) {
    pending_start();
    state(false, false, false, "启动失败");
    result(s_prov_start_request, false);
    maybe_refresh_prov();
    assert(!s_prov_start_request && unpark_count == 0 && s_epd_parked);
    state(false, true, false, "启动失败");
    maybe_refresh_prov();
    assert(unpark_count == 1 && prov_draw_count == 2 && !s_epd_parked);
    puts("PASS: failed start cannot restore display until resources are released");
}

static void start_snapshot_refresh(void) {
    pending_start();
    state(false, false, true, "启动中");
    result(s_prov_start_request, false);
    publish_on_result(s_prov_start_request, false, true, "启动失败");
    maybe_refresh_prov();
    assert(snapshot_count >= 2 && unpark_count == 1);
    assert(strcmp(s_status, "启动失败") == 0);
    puts("PASS: completed START reads its published snapshot before restoration");
}

static void leave_queued_start(void) {
    pending_start();
    leave_prov();
    assert(s_prov_leaving && stop_count == 1 && unpark_count == 0);
    maybe_refresh_prov();
    assert(unpark_count == 0 && font_unpark_count == 0 && s_prov_start_request != 0);
    state(true, false, false, "配网中");
    result(s_prov_start_request, true);
    maybe_refresh_prov();
    assert(unpark_count == 0 && font_unpark_count == 0);
    result(s_prov_stop_request, true);
    publish_on_result(s_prov_stop_request, false, true, "已取消");
    maybe_refresh_prov();
    assert(snapshot_count >= 5 && unpark_count == 1 && font_unpark_count == 1);
    assert(!s_prov_start_request && !s_prov_stop_request && !s_prov_leaving);
    assert(s_mode == UI_SYS && sys_draw_count == 1 && poweroff_count == 1 && !s_rail_on);
    assert(s_cfg.font_px == s_global.font_px);
    puts("PASS: leaving immediately waits for queued START then completed STOP");
}

static void stop_revokes_old_snapshot(void) {
    active_start("配网中");
    leave_prov();
    state(false, true, false, "旧的已退出快照");
    result(s_prov_stop_request, true);
    publish_on_result(s_prov_stop_request, true, false, "仍在停止");
    maybe_refresh_prov();
    assert(s_prov_leaving && s_epd_parked && unpark_count == 0 && font_unpark_count == 0);
    assert(!s_prov_stop_request);
    maybe_refresh_prov();
    assert(stop_count == 2 && s_prov_stop_request != 0);
    puts("PASS: completed STOP rereads state and rejects a stale released snapshot");
}

static void inactive_timeout(void) {
    active_start("配网中");
    state(false, false, false, "配网超时");
    maybe_refresh_prov();
    assert(unpark_count == 0);
    state(false, true, true, "配网超时");
    maybe_refresh_prov();
    assert(unpark_count == 0);
    state(false, true, false, "配网超时");
    maybe_refresh_prov();
    assert(unpark_count == 1 && strcmp(s_status, "配网超时") == 0);
    puts("PASS: inactive timeout restores display only after owner becomes idle and released");
}

static void session_timer_reset(void) {
    s_prov_success_ms = 123;
    s_prov_leaving = true;
    s_prov_stop_request = 99;
    pending_start();
    assert(s_prov_success_ms == 0 && !s_prov_leaving && !s_prov_stop_request);
    now_us = 10000000;
    state(true, false, false, "配网成功");
    result(s_prov_start_request, true);
    maybe_refresh_prov();
    assert(s_prov_success_ms == 10000 && stop_count == 0);
    now_us += 2499000;
    maybe_refresh_prov();
    assert(stop_count == 0);
    puts("PASS: entering a new provisioning session resets the previous success timer");
}

static void http_quiescence(void) {
    active_start("配网成功");
    now_us += 2500000;
    maybe_refresh_prov();
    assert(s_prov_stop_request);
    result(s_prov_stop_request, true);
    publish_on_result(s_prov_stop_request, false, true, "配网成功");
    http_stopping = true;
    maybe_refresh_prov();
    assert(s_epd_parked && unpark_count == 0);
    http_stopping = false;
    maybe_refresh_prov();
    assert(unpark_count == 1);
    puts("PASS: automatic completion cannot bypass an HTTP shutdown in progress");
}

static void busy_stop_retry(void) {
    active_start("配网中");
    accepting = false;
    leave_prov();
    assert(s_prov_leaving && !s_prov_stop_request && !unpark_count);
    maybe_refresh_prov();
    assert(!unpark_count);
    accepting = true;
    maybe_refresh_prov();
    assert(s_prov_stop_request && stop_count == 1 && !unpark_count);
    puts("PASS: a busy STOP queue is retried on later owner polls");
}

int main(int argc, char** argv) {
    assert(argc == 2);
    if (!strcmp(argv[1], "success")) success_without_keys();
    else if (!strcmp(argv[1], "start-failure")) start_failure_release();
    else if (!strcmp(argv[1], "start-snapshot")) start_snapshot_refresh();
    else if (!strcmp(argv[1], "leave-queued-start")) leave_queued_start();
    else if (!strcmp(argv[1], "stop-snapshot")) stop_revokes_old_snapshot();
    else if (!strcmp(argv[1], "timeout")) inactive_timeout();
    else if (!strcmp(argv[1], "timer-reset")) session_timer_reset();
    else if (!strcmp(argv[1], "http-quiescence")) http_quiescence();
    else if (!strcmp(argv[1], "stop-retry")) busy_stop_retry();
    else assert(!"unknown scenario");
    return 0;
}
'''


class UiProvisioningHostTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temporary = tempfile.TemporaryDirectory(prefix="ui-prov-host-")
        work = Path(cls.temporary.name)
        firmware = Path(__file__).resolve().parents[2]
        source = (firmware / "components/book_ui/book_ui.c").read_text()
        functions = "\n\n".join(extract_function(source, name) for name in [
            "enter_prov", "leave_prov", "finish_prov_leave", "maybe_refresh_prov",
        ])
        (work / "test.c").write_text(PREFIX + functions + SCENARIOS)
        cls.binary = work / "ui-prov"
        command = ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-g",
                   "-I", str(firmware / "components/sys_status/include"),
                   str(work / "test.c"), "-o", str(cls.binary)]
        if os.environ.get("UI_PROV_SANITIZE") == "1":
            command += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        subprocess.run(command, check=True, capture_output=True, text=True)

    @classmethod
    def tearDownClass(cls):
        cls.temporary.cleanup()

    def scenario(self, name):
        result = subprocess.run([str(self.binary), name], check=True, capture_output=True, text=True, timeout=5)
        self.assertEqual(result.stdout.count("PASS:"), 1, result.stdout)
        print(result.stdout, end="")

    def test_success_without_keys(self): self.scenario("success")
    def test_start_failure_waits_for_resource_release(self): self.scenario("start-failure")
    def test_start_result_uses_fresh_snapshot(self): self.scenario("start-snapshot")
    def test_exit_with_start_still_queued(self): self.scenario("leave-queued-start")
    def test_stop_result_revokes_old_snapshot(self): self.scenario("stop-snapshot")
    def test_inactive_timeout_restores(self): self.scenario("timeout")
    def test_enter_resets_success_timer(self): self.scenario("timer-reset")
    def test_http_shutdown_is_not_bypassed(self): self.scenario("http-quiescence")
    def test_stop_submission_retries(self): self.scenario("stop-retry")


if __name__ == "__main__":
    unittest.main()
