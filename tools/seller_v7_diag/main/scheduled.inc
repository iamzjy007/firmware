// CPU1 can consume one bounded read after selected full-block refills.
// No queue or catch-up. A delayed consumer must discard its slot.
#include <stdatomic.h>
enum { BURST=1152, BG_BYTES=256*BURST };
static uint8_t *reader_src, *reader_dst;
static TaskHandle_t reader;
static atomic_uint reader_state;
static unsigned bursts, reader_sum, reader_bad, reader_us, offered, busy_skip,
                late_skip, reader_max, last_issue, slow_read;

static void read_load(void *unused) {
    unsigned start=now_us();
    atomic_store(&reader_state,1);
    for(;;){
        ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
        unsigned state=atomic_load(&reader_state);
        if(state==3) break;
        if(state!=2) continue;
        unsigned delay=now_us()-last_issue;
        if(delay>16) late_skip++;
        else {
            unsigned idx=bursts%256;
            memcpy(reader_dst,reader_src+idx*BURST,BURST);
            unsigned end=now_us()-last_issue;
            if(end>reader_max) reader_max=end;
            if(end>48) slow_read++;
            /* Source is initialized from the absolute byte offset. */
            uint8_t first=(uint8_t)(idx*(BURST+1u));
            if(reader_dst[0]!=first || reader_dst[BURST-1]!=(uint8_t)(first+BURST-1)) reader_bad++;
            reader_sum+=reader_dst[0];
            bursts++;
        }
        atomic_store(&reader_state,1);
    }
    reader_us=now_us()-start;
    atomic_store(&reader_state,4);
    vTaskDelete(NULL);
}

static inline void issue_read(unsigned b,unsigned entry){
    // Leave both trailing callbacks free at each boundary.
    if(b==23 || b==24 || b==42 || b==43) return;
    if(atomic_load(&reader_state)!=1 || esp_cpu_get_cycle_count()-entry>48000){
        busy_skip++;
        return;
    }
    last_issue=now_us();
    offered++;
    atomic_store(&reader_state,2);
    BaseType_t wake=pdFALSE;
    vTaskNotifyGiveFromISR(reader,&wake);
    // CPU1 is pinned to the other core. No context switch on the scan core.
}
static bool start_reader(void) {
    reader_src=heap_caps_aligned_alloc(64,BG_BYTES,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    reader_dst=heap_caps_aligned_alloc(64,BURST,MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
    if(!reader_src || !reader_dst) return false;
    for(unsigned i=0;i<BG_BYTES;i++) reader_src[i]=(uint8_t)(i/BURST+i);
    if(esp_cache_msync(reader_src,BG_BYTES,ESP_CACHE_MSYNC_FLAG_DIR_C2M)!=ESP_OK) return false;
    if(xTaskCreatePinnedToCore(read_load,"qy_slot",3072,NULL,3,&reader,1)!=pdPASS) return false;
    for(unsigned i=0;i<10 && !atomic_load(&reader_state);i++) vTaskDelay(1);
    return atomic_load(&reader_state)==1;
}
static bool finish_reader(void) {
    for(unsigned i=0;i<10 && atomic_load(&reader_state)==2;i++) vTaskDelay(1);
    if(atomic_load(&reader_state)!=1) return false;
    atomic_store(&reader_state,3);
    xTaskNotifyGive(reader);
    for(unsigned i=0;i<10 && atomic_load(&reader_state)!=4;i++) vTaskDelay(1);
    if(atomic_load(&reader_state)!=4) return false;
    printf("QY,bg_bursts=%u,burst_bytes=%u,bg_us=%u,bg_bad=%u,bg_sum=%u\n",
           bursts,BURST,reader_us,reader_bad,reader_sum);
    printf("QY,offered=%u,busy_skip=%u,late_skip=%u,read_max_us=%u,read_over_48us=%u\n",
           offered,busy_skip,late_skip,reader_max,slow_read);
    heap_caps_free(reader_src);
    heap_caps_free(reader_dst);
    return bursts && !reader_bad && offered==bursts+late_skip && offered+busy_skip==40*PHASES;
}
