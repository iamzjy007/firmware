#include <assert.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "sys_radio.h"

typedef uint32_t TickType_t;
typedef int wifi_ap_record_t;
typedef void* QueueHandle_t;
typedef struct {
    int kind;
    uint32_t request_id;
    int32_t event_id;
    bool ip_event;
    uint8_t reason;
    int ip;
    char dir[64];
    int minutes;
} radio_message_t;
typedef struct { uint32_t id; bool completed; bool ok; } radio_result_t;
enum { RADIO_RESULTS=32, RADIO_QUEUE_LEN=24, CMD_SLEEP=7, CMD_SUSPEND=8, CMD_RESUME=9,
       MSG_WIFI=100, MSG_BLUFI=101, MALLOC_CAP_INTERNAL=1, ESP_OK=0, pdTRUE=1 };
#define ESP_LOGI(...) ((void)0)
#define pdMS_TO_TICKS(ms) (ms)
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
#define __ATOMIC_ACQ_REL 4

static QueueHandle_t s_worker=(void*)1, s_commands=(void*)1;
static radio_result_t s_results[RADIO_RESULTS];
static uint32_t s_next_id;
static bool s_http_stop_pending, s_prov_active, s_prov_starting, s_wifi_up, s_event_overflow, s_busy, s_resume_requested;
static int s_state_lock;
static TickType_t now;
static uint32_t s_cancel_suspend_through;
static int64_t s_pairing_until_us, s_prov_deadline_us;
static int64_t esp_timer_get_time(void) { return (int64_t)now * 1000; }
static radio_message_t queue[RADIO_QUEUE_LEN];
static unsigned head, tail, count, steps, step_limit, stop_calls, stop_succeeds_on, inject_resume_step;
static unsigned executed[16];
static bool http_ready, pairing_enabled, resources_released=true, s_bt_up;
static char s_prov_status[64];
static jmp_buf owner_exit;
static char status_text[64];
static int xQueueSend(QueueHandle_t q, const void* value, unsigned timeout) {
    (void)q; (void)timeout;
    if (count == RADIO_QUEUE_LEN) return 0;
    queue[tail] = *(const radio_message_t*)value;
    tail = (tail+1)%RADIO_QUEUE_LEN; count++;
    return pdTRUE;
}
static int xQueueReceive(QueueHandle_t q, void* output, unsigned timeout) {
    (void)q;
    if (++steps > step_limit) longjmp(owner_exit, 1);
    now += timeout;
    if (inject_resume_step && steps == inject_resume_step) sys_radio_resume();
    if (!count) return 0;
    *(radio_message_t*)output = queue[head];
    head = (head+1)%RADIO_QUEUE_LEN; count--;
    return pdTRUE;
}
static TickType_t xTaskGetTickCount(void) { return now; }
static void vTaskDelay(unsigned ticks) { now += ticks; }
static void worker_wake(void) {}
static void publish_state(void) {}
static void net_blufi_process(void) {}
static bool net_blufi_active(void) { return s_prov_active; }
static bool net_blufi_resources_released(void) { return resources_released; }
static void net_blufi_stop(void) {}
static bool wifi_stop_full(void) { return true; }
static void net_http_set_pairing_enabled(bool enabled) { pairing_enabled=enabled; }
static bool net_http_stop_ready(void) { return http_ready; }
static bool net_http_stop(void) {
    stop_calls++;
    if (stop_succeeds_on && stop_calls >= stop_succeeds_on) http_ready=true;
    return http_ready;
}
static int esp_wifi_sta_get_ap_info(wifi_ap_record_t* ap) { (void)ap; return -1; }
static bool wifi_apply_ip_text(void) { return false; }
static void ensure_transfer(void) {}
static void handle_wifi(const radio_message_t* message) { (void)message; }
static void prov_set_status(const char* text) { snprintf(status_text,sizeof(status_text),"%s",text); snprintf(s_prov_status,sizeof(s_prov_status),"%s",text); }
static bool execute_request(const radio_message_t* message) {
    assert(message->kind > 0 && message->kind < 16);
    executed[message->kind]++;
    return true;
}

/* PRODUCTION_FUNCTIONS */

static void reset(void) {
    memset(s_results,0,sizeof(s_results)); memset(executed,0,sizeof(executed));
    s_next_id=0; head=tail=count=steps=stop_calls=0; now=0; step_limit=20;
    s_http_stop_pending=s_prov_active=s_prov_starting=s_wifi_up=s_event_overflow=s_busy=false;
    http_ready=false; stop_succeeds_on=0; inject_resume_step=0; status_text[0]=0;
    s_resume_requested=false; s_cancel_suspend_through=0; s_pairing_until_us=0; s_prov_deadline_us=0;
    pairing_enabled=false; resources_released=true; s_bt_up=false; s_prov_status[0]=0;
}
static void pump(void) { if (!setjmp(owner_exit)) radio_worker(NULL); }
static void result(uint32_t id, bool expected_done, bool expected_ok) {
    bool done=false, ok=false;
    assert(sys_radio_request_result(id,&done,&ok));
    assert(done==expected_done);
    if (done) assert(ok==expected_ok);
}
int main(void) {
    uint32_t a,b;
    reset();
    assert(sys_radio_request(SYS_RADIO_PROV_START,&a));
    assert(sys_radio_request(SYS_RADIO_PROV_STOP,&b));
    pump(); result(a,true,false); result(b,true,true);
    assert(executed[SYS_RADIO_PROV_START]==0 && executed[SYS_RADIO_PROV_STOP]==1);
    puts("cancel supersedes start waiting for HTTP");

    reset(); stop_succeeds_on=4;
    assert(sys_radio_request(SYS_RADIO_PROV_START,&a));
    pump(); result(a,true,true);
    assert(stop_calls>=4 && executed[SYS_RADIO_PROV_START]==1);
    puts("failed HTTP cleanup allocation is retried before BLE starts");

    reset(); step_limit=310;
    assert(sys_radio_request(SYS_RADIO_PROV_START,&a));
    pump(); result(a,true,false);
    assert(executed[SYS_RADIO_PROV_START]==0 && strstr(status_text,"传输未结束"));
    puts("stalled HTTP expires without releasing its resources");

    reset();
    assert(!run_radio(SYS_RADIO_PROV_START));
    assert(now>=30000);
    a=s_next_id;
    assert(sys_radio_request(SYS_RADIO_PROV_STOP,&b));
    finish_request(a,true);
    result(b,false,false);
    puts("late completion cannot acknowledge a later operation");

    reset();
    assert(sys_radio_request(SYS_RADIO_BT_ON,&a));
    finish_request(a,true);
    s_next_id=RADIO_RESULTS;
    assert(sys_radio_request(SYS_RADIO_BT_OFF,&b));
    finish_request(a,false);
    result(b,false,false);
    puts("old result cannot overwrite a reused ring slot");

    reset();
    for(unsigned i=0;i<RADIO_QUEUE_LEN;i++) assert(sys_radio_request(SYS_RADIO_WIFI_ON,&a));
    assert(!sys_radio_request(SYS_RADIO_WIFI_ON,&b));
    puts("queue overflow is reported to the caller");

    reset();
    assert(!sys_radio_request((sys_radio_request_t)7,&a));
    assert(!sys_radio_request((sys_radio_request_t)100,&a));
    assert(sys_radio_request(SYS_RADIO_SUSPEND,&a));
    http_ready=true; pump(); result(a,true,true);
    assert(executed[SYS_RADIO_SUSPEND]==1);
    puts("public suspend routes through the same owner preflight");
    reset();
    assert(sys_radio_request(SYS_RADIO_SUSPEND,&a));
    inject_resume_step=2;
    pump(); result(a,true,false);
    assert(executed[SYS_RADIO_SUSPEND]==0 && executed[CMD_RESUME]==1);
    puts("resume cancels a pending suspend without relying on queue capacity");
    reset();
    assert(sys_radio_request(SYS_RADIO_SUSPEND,&a));
    sys_radio_resume(); /* Cancel before the owner has even dequeued SUSPEND. */
    http_ready=true; pump(); result(a,true,false);
    assert(executed[SYS_RADIO_SUSPEND]==0 && executed[CMD_RESUME]==1);
    assert(sys_radio_request(SYS_RADIO_SUSPEND,&b));
    steps=0; pump(); result(b,true,true);
    assert(executed[SYS_RADIO_SUSPEND]==1);
    puts("resume cancels queued old suspend but permits a new one");
    reset(); s_prov_active=true;
    prov_set_status("配网成功"); prov_stop();
    assert(pairing_enabled && s_pairing_until_us==120000000);
    assert(!strcmp(s_prov_status,"配网成功"));
    step_limit=1205; pump();
    assert(!pairing_enabled && !s_pairing_until_us);
    puts("successful BLE stop preserves result and provides only a 120s pairing window");

    reset(); s_prov_active=true;
    prov_set_status("等待手机连接"); prov_stop();
    assert(!pairing_enabled && !s_pairing_until_us && !strcmp(s_prov_status,"已取消"));
    puts("cancelled provisioning never opens the HTTP pairing window");

    reset(); s_prov_active=true; resources_released=false;
    prov_set_status("配网成功"); prov_stop();
    assert(!pairing_enabled && !s_pairing_until_us && strstr(s_prov_status,"清理超时"));
    puts("successful Wi-Fi does not hide an unsafe BLE stop or open HTTP pairing");
    reset(); s_prov_active=true; s_prov_deadline_us=180000000;
    prov_set_status("等待手机连接"); step_limit=1805; http_ready=true;
    /* Keep the fake protocol active until the actual owner timeout stops it. */
    pump();
    assert(!s_prov_active && !pairing_enabled && !s_pairing_until_us);
    assert(strstr(s_prov_status,"配网超时") && !executed[SYS_RADIO_PROV_START]);
    puts("abandoned provisioning times out without opening HTTP pairing");

    reset(); s_prov_active=true; s_prov_deadline_us=180000000; resources_released=false;
    prov_set_status("等待手机连接"); step_limit=1805; http_ready=true;
    pump();
    assert(!s_prov_active && !pairing_enabled && strstr(s_prov_status,"资源未释放"));
    puts("timeout with quarantined BLE retains resources and reports recovery required");
    puts("14 radio owner scenarios passed");
    return 0;
}
