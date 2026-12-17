// Independent PSRAM reads on CPU1. Approx. 4 KiB per millisecond, with
// periodic idle time. No storage, networking, or changes to the test planes.
#include <stdatomic.h>
enum { BG_BYTES=256*1024, BURST=4096 };
static uint8_t *reader_src, *reader_dst;
static atomic_uint reader_state;
static unsigned bursts, reader_sum, reader_bad, reader_us;

static void read_load(void *unused) {
    unsigned start=now_us(),next=start;
    atomic_store(&reader_state,1);
    while(atomic_load(&reader_state)==1) {
        if((int32_t)(now_us()-next)<0) continue;
        next=now_us()+1000;
        unsigned idx=bursts%(BG_BYTES/BURST);
        memcpy(reader_dst,reader_src+idx*BURST,BURST);
        if(reader_dst[0]!=idx || reader_dst[BURST-1]!=(uint8_t)(idx+255)) reader_bad++;
        reader_sum+=reader_dst[0];
        if(++bursts%256==0) { vTaskDelay(1); next=now_us(); }
    }
    reader_us=now_us()-start;
    atomic_store(&reader_state,3);
    vTaskDelete(NULL);
}
static bool start_reader(void) {
    reader_src=heap_caps_aligned_alloc(64,BG_BYTES,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    reader_dst=heap_caps_aligned_alloc(64,BURST,MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
    if(!reader_src || !reader_dst) return false;
    for(unsigned i=0;i<BG_BYTES;i++) reader_src[i]=(uint8_t)(i/BURST+i);
    if(esp_cache_msync(reader_src,BG_BYTES,ESP_CACHE_MSYNC_FLAG_DIR_C2M)!=ESP_OK) return false;
    if(xTaskCreatePinnedToCore(read_load,"qy_reader",3072,NULL,3,NULL,1)!=pdPASS) return false;
    for(unsigned i=0;i<10 && !atomic_load(&reader_state);i++) vTaskDelay(1);
    return atomic_load(&reader_state)==1;
}
static bool finish_reader(void) {
    if(atomic_load(&reader_state)!=1) return false;
    atomic_store(&reader_state,2);
    for(unsigned i=0;i<10 && atomic_load(&reader_state)!=3;i++) vTaskDelay(1);
    if(atomic_load(&reader_state)!=3) return false;
    printf("QY,bg_bursts=%u,burst_bytes=%u,bg_us=%u,bg_bad=%u,bg_sum=%u\n",
           bursts,BURST,reader_us,reader_bad,reader_sum);
    heap_caps_free(reader_src);
    heap_caps_free(reader_dst);
    return bursts && !reader_bad;
}
