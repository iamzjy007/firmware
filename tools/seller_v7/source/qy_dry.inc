// Included only by the separate no-pin IDF 5.3 S3 application.
// Finite links: no automatic wrap, no register changes at VSYNC, no tail padding.
#include "qy_scan.h"
#include "esp_timer.h"
#include "esp_cpu.h"
#include "hal/rmt_ll.h"
#include "soc/rmt_struct.h"
#include "driver/rmt_types_legacy.h"
#include "soc/rmt_periph.h"
extern rmt_mem_t RMTMEM;
#include "freertos/task.h"

enum { QY_LINKS = 44 * 4, QY_CHANNEL = 1 };
static struct {
    uint8_t *plane, *ram[2];
    dma_descriptor_t *desc;
    QyProgress progress;
    volatile unsigned done, failed, worst;
    unsigned base, seam_start, seam_max;
    dma_descriptor_t *last[44];
} dry;

static bool IRAM_ATTR qy_copy(unsigned block, bool timed) {
    unsigned start = block*QY_BANK;
    if (start>=QY_ROWS) return false;
    unsigned rows = QY_ROWS-start;
    if(rows>QY_BANK) rows=QY_BANK;
    uint32_t t=esp_cpu_get_cycle_count();
    memcpy(dry.ram[block&1],dry.plane+start*QY_STRIDE,rows*QY_STRIDE);
    uint32_t dt=esp_cpu_get_cycle_count()-t;
    if (dt>dry.worst) dry.worst=dt;
    return !timed || dt<62630;
}
static bool IRAM_ATTR qy_on_eof(gdma_channel_handle_t ch, gdma_event_data_t *ev, void *user) {
    unsigned i = dry.progress.eof;
    if (dry.failed) return false;
    if (i >= dry.progress.total || (intptr_t)dry.last[dry.base+i] != ev->tx_eof_desc_addr ||
        !qy_eof(&dry.progress,i) ||
        (i+2<dry.progress.total && !qy_queue(&dry.progress,i+2)) ||
        (dry.base+i+2 < 44 && !qy_copy(dry.base+i+2,true))) {
        dry.failed=1;
    } else if (dry.progress.eof==dry.progress.total) dry.done=1;
    return false;
}
static bool qy_links(void) {
    unsigned at = 0;
    memset(dry.desc,0,QY_LINKS*sizeof(*dry.desc));
    // Two finite chains. Banks alternate across the seam: EOF 23 and 24
    // prefetch global blocks 25 and 26 before the second launch.
    for (unsigned b=0;b<44;b++) {
        unsigned len=qy_block_rows(qy_part(b>=25),b>=25?b-25:b)*QY_STRIDE, n=0;
        while (n<len) {
            unsigned size=qy_node_size(len-n);
            if (at>=QY_LINKS || size%4) return false;
            dma_descriptor_t *cur=dry.desc+at;
            cur->buffer=dry.ram[b&1]+n;
            cur->dw0.size=cur->dw0.length=size;
            cur->dw0.owner=DMA_DESCRIPTOR_BUFFER_OWNER_DMA;
            cur->dw0.suc_eof=(n+size==len);
            if (at && !(b==25 && n==0)) dry.desc[at-1].next=cur;
            dry.last[b]=cur;
            at++;n+=size;
        }
    }
    return at==QY_LINKS && qy_copy(0,false) && qy_copy(1,false);
}
static inline uint32_t qy_symbol(unsigned i) {
    return 0x8000u | 461u | ((qy_ticks(i)-461u)<<16);
}
static bool qy_segment(unsigned part) {
    QyPart p=qy_part(part);
    if (p.rows+p.lead+p.trail!=p.pattern*p.loops || p.pattern>=96) return false;
    dry.base=part ? 25 : 0;
    dry.progress=qy_begin(p);
    dry.done=dry.failed=0;
    if (!qy_queue(&dry.progress,0) || !qy_queue(&dry.progress,1)) return false;
    // The 5 and 88 item patterns have a common prefix. Re-arm only
    // the terminator at index 5; never fill all 88 words in the seam.
    RMTMEM.chan[QY_CHANNEL].data32[5].val=part ? qy_symbol(5) : 0;
    rmt_compat_tx_configure_finite_loop(RMT_CKV_CHAN,p.loops);
    rmt_compat_tx_reset_mem(RMT_CKV_CHAN);
    rmt_ll_clear_interrupt_status(&RMT,RMT_LL_EVENT_TX_MASK(QY_CHANNEL)|RMT_LL_EVENT_TX_ERROR(QY_CHANNEL));
    lcd_ll_stop(lcd.hal.dev);
    lcd_ll_reset(lcd.hal.dev);
    lcd_ll_fifo_reset(lcd.hal.dev);
    lcd_ll_enable_auto_next_frame(lcd.hal.dev,false);
    lcd_ll_set_horizontal_timing(lcd.hal.dev,18,16,235,7);
    lcd_ll_set_vertical_timing(lcd.hal.dev,1,part?0:4,p.rows,p.trail);
    lcd_ll_set_hsync_position(lcd.hal.dev,1);
    lcd_ll_clear_interrupt_status(lcd.hal.dev,UINT32_MAX);
    if (gdma_reset(lcd.dma_chan)!=ESP_OK ||
        gdma_start(lcd.dma_chan,(intptr_t)(dry.desc+dry.base*4))!=ESP_OK) return false;
    uint32_t start=esp_cpu_get_cycle_count();
    taskENTER_CRITICAL(&frame_start_spinlock);
    lcd_ll_start(lcd.hal.dev);
    uint32_t launch=esp_cpu_get_cycle_count();
    if (part && launch-dry.seam_start>dry.seam_max) dry.seam_max=launch-dry.seam_start;
    // Candidate sync point: GDCK_STA = 34 clocks following the 18-clock latch.
    unsigned offset=part?2362:374; // 8.28us guard on second segment plus 1.56us
    while ((uint32_t)(esp_cpu_get_cycle_count()-launch)<offset) {}
    rmt_compat_tx_start(RMT_CKV_CHAN);
    taskEXIT_CRITICAL(&frame_start_spinlock);
    bool clk=false,screen=false;
    while ((uint32_t)(esp_cpu_get_cycle_count()-start)<240000u*25u) {
        uint32_t raw=rmt_ll_tx_get_interrupt_status_raw(&RMT,QY_CHANNEL);
        if ((raw & RMT_LL_EVENT_TX_ERROR(QY_CHANNEL)) || dry.failed) break;
        clk=(raw & (RMT_LL_EVENT_TX_DONE(QY_CHANNEL)|RMT_LL_EVENT_TX_LOOP_END(QY_CHANNEL)))!=0;
        screen=(lcd.hal.dev->lcd_user.lcd_start==0);
        if (clk && screen && dry.done) break;
    }
    uint32_t elapsed=esp_cpu_get_cycle_count()-start;
    uint32_t nominal=(p.rows+p.lead+p.trail+part)*19872u/10u;
    if (dry.failed || !dry.done || !qy_finished(&dry.progress,screen,clk) ||
        elapsed+1987 < nominal || elapsed>nominal+48000u) {
        lcd_ll_stop(lcd.hal.dev);
        rmt_ll_tx_stop(&RMT,QY_CHANNEL);
        ESP_LOGE(TAG,"part=%u eof=%u fault=%u lcd=%d gate=%d ticks=%u", part,dry.progress.eof,
                 dry.failed,screen,clk,(unsigned)elapsed);
        return false;
    }
    return true;
}

bool qy_dry_run(void) {
    // No calls to init_bus_gpio, init_ckv_rmt, epd_init, epd_poweron, or GPIO matrix.
    LcdEpdConfig_t cfg={.bus_width=16,.pixel_clock=33333333,.line_front_porch=16,.le_high_time=18};
    assign_lcd_parameters_from_config(&cfg,QY_WIDTH,QY_ROWS);
    ESP_ERROR_CHECK(init_lcd_peripheral());
    esp_intr_disable(lcd.vsync_intr);
    esp_intr_disable(lcd.done_intr);
    lcd_ll_enable_interrupt(lcd.hal.dev,LCD_LL_EVENT_VSYNC_END|LCD_LL_EVENT_TRANS_DONE,false);
    lcd_ll_set_group_clock_coeff(lcd.hal.dev,3,5,3);
    lcd_ll_set_pixel_clock_prescale(lcd.hal.dev,2);
    if (lcd.hal.dev->lcd_clock.lcd_clkm_div_num!=3 ||
        lcd.hal.dev->lcd_clock.lcd_clkm_div_a!=5 || lcd.hal.dev->lcd_clock.lcd_clkm_div_b!=3 ||
        lcd.hal.dev->lcd_clock.lcd_clkcnt_n!=1 || lcd.hal.dev->lcd_clock.lcd_clk_equ_sysclk) {
        deinit_lcd_peripheral();return false;
    }
    rmt_compat_enable_clock(RMT_CKV_CHAN);
    rmt_compat_set_group_clock_src(RMT_CKV_CHAN);
    rmt_compat_set_clock_div(RMT_CKV_CHAN,1);
    rmt_compat_set_mem_blocks(RMT_CKV_CHAN,2);
    rmt_compat_enable_mem_access_nonfifo(true);
    rmt_compat_tx_set_idle_level(RMT_CKV_CHAN,0,true);
    rmt_compat_tx_enable_carrier(RMT_CKV_CHAN,false);
    rmt_compat_tx_enable_loop(RMT_CKV_CHAN,true);
    // Two consecutive hardware memory blocks are allocated to TX1.
    for(unsigned i=0;i<=88;i++){
        RMTMEM.chan[QY_CHANNEL+i/SOC_RMT_MEM_WORDS_PER_CHANNEL]
            .data32[i%SOC_RMT_MEM_WORDS_PER_CHANNEL].val=i==88?0:qy_symbol(i);
    }
    gdma_channel_alloc_config_t cfg_dma={.direction=GDMA_CHANNEL_DIRECTION_TX};
    ESP_ERROR_CHECK(gdma_new_channel(&cfg_dma,&lcd.dma_chan));
    gdma_trigger_t trigger=GDMA_MAKE_TRIGGER(GDMA_TRIG_PERIPH_LCD,0);
    ESP_ERROR_CHECK(gdma_connect(lcd.dma_chan,trigger));
    gdma_tx_event_callbacks_t cb={.on_trans_eof=qy_on_eof};
    ESP_ERROR_CHECK(gdma_register_tx_event_callbacks(lcd.dma_chan,&cb,NULL));
    const uint32_t flags=MALLOC_CAP_INTERNAL|MALLOC_CAP_DMA;
    dry.desc=heap_caps_calloc(QY_LINKS,sizeof(*dry.desc),flags);
    for(int j=0;j<2;j++) dry.ram[j]=heap_caps_aligned_alloc(16,QY_BANK*QY_STRIDE,flags);
    dry.plane=heap_caps_aligned_alloc(64,QY_ROWS*QY_STRIDE,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    bool ok=dry.plane && dry.desc && dry.ram[0] && dry.ram[1];
    if (ok) {
        for(unsigned i=0;i<QY_ROWS;i++) {
            uint8_t *row=dry.plane+i*QY_STRIDE;
            row[0]=row[1]=0;
            for(unsigned j=2;j<QY_STRIDE;j++) row[j]=(uint8_t)(i*13u+j*19u+(i>>8));
        }
    }
    unsigned completed=0,slowest=0;
    while(ok && completed<1024){
        uint32_t start=esp_cpu_get_cycle_count();
        ok=qy_links() && qy_segment(0);
        if(!ok) break;
        dry.seam_start=esp_cpu_get_cycle_count();
        ok=qy_segment(1);
        if(!ok) break;
        unsigned dt=esp_cpu_get_cycle_count()-start;
        if(dt>slowest) slowest=dt;
        completed++;
        vTaskDelay(1);
    }
    lcd_ll_stop(lcd.hal.dev);
    deinit_dma_trans_link();
    deinit_lcd_peripheral();
    rmt_compat_disable_clock(RMT_CKV_CHAN);
    heap_caps_free(dry.desc);
    for(int j=0;j<2;j++)heap_caps_free(dry.ram[j]);
    heap_caps_free(dry.plane);
    printf("QY,phases=%u,peak_refill_ticks=%u,phase_max_ticks=%u,observed_rearm_ticks=%u\n",
           completed,dry.worst,slowest,dry.seam_max);
    return ok && completed==1024;
}
