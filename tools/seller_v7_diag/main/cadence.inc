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
#include "driver/gpio.h"
#include "esp_cache.h"
#include "bank_plan.h"
#ifdef QY_EXTENDED
#define QY_VERSION "T12"
#define QY_ROUNDS 4212u
#elif defined(QY_SCHEDULED)
#define QY_VERSION "T11"
#define QY_ROUNDS 1404u
#elif defined(QY_BACKGROUND)
#define QY_VERSION "T9"
#define QY_ROUNDS 1404u
#elif defined(QY_DYNAMIC)
#define QY_VERSION "T8"
#define QY_ROUNDS 2808u
#elif defined(QY_MARKERS)
#define QY_VERSION "T7"
#define QY_ROUNDS 1024u
#else
#define QY_VERSION "V6"
#define QY_ROUNDS 4096u
#endif
enum { PHASES=QY_ROUNDS, DEADLINE=240000000u/85u };
// Both last EOF callbacks are short. Observe both engines on CPU0 to avoid
// scheduling an observer at the seam. These are polling times, not pin edges.
typedef struct {
    unsigned loop_tick, start_tick, stop_tick, rmt_tick;
    unsigned launch_us, rmt_us, lcd_us, loop_us, tx_us, vsync[3], nv;
    unsigned origin, eof[25], tail, raw_lcd, raw_rmt;
} Observation;
static Observation obs[2];
static volatile Observation *volatile active;
static volatile unsigned copies[44];
static inline unsigned now_us(void) { return (unsigned)esp_timer_get_time(); }
static void print_results(unsigned phase) {
    printf("QY,diag=" QY_VERSION ",phase=%u,cpu=%d,lcd_src=%u,div=%u+%u/%u,prescale=%u,eq=%u,word16=%u,rmt_src=%u,grp_div=%u,chan_div=%u\n",
      phase,xPortGetCoreID(),lcd.hal.dev->lcd_clock.lcd_clk_sel,
      lcd.hal.dev->lcd_clock.lcd_clkm_div_num,lcd.hal.dev->lcd_clock.lcd_clkm_div_b,
      lcd.hal.dev->lcd_clock.lcd_clkm_div_a,lcd.hal.dev->lcd_clock.lcd_clkcnt_n+1,
      lcd.hal.dev->lcd_clock.lcd_clk_equ_sysclk,lcd.hal.dev->lcd_user.lcd_2byte_en,
      RMT.sys_conf.sclk_sel,RMT.sys_conf.sclk_div_num+1,RMT.chnconf0[QY_CHANNEL].div_cnt_chn);
    for(unsigned i=0;i<2;i++){
        Observation *m=&obs[i];
        if (!m->origin) continue;
        printf("QY,part=%u,lcd_us=%u,rmt_start_us=%u,rmt_loop_us=%u,rmt_done_us=%u,vsync_us=%u/%u/%u,lcd_raw=%x,rmt_raw=%x,gdma_tail_ticks=%u\n",
             i,m->lcd_us,m->rmt_us,m->loop_us,m->tx_us,m->vsync[0],m->vsync[1],m->vsync[2],m->raw_lcd,m->raw_rmt,m->tail);
        printf("QY,part=%u,eof_ticks",i);
        for(unsigned j=0;j<25 && m->eof[j];j++) printf(",%u",m->eof[j]);
        puts("");
    }
    printf("QY,refill_by_block_ticks");
    for(unsigned j=0;j<44;j++) printf(",%u",copies[j]);
    puts("");
}
typedef struct {
    uint64_t sum;
    unsigned count, peak, over, phase, block, least;
} Stats;
static void add(Stats *s,unsigned dt,unsigned phase,unsigned block,unsigned limit) {
    if(!s->count || dt<s->least) s->least=dt;
    if(dt>s->peak){s->peak=dt;s->phase=phase;s->block=block;}
    s->sum+=dt;
    s->count++;
    if(limit && dt>limit) s->over++;
}
static void dump(const char *what, const Stats *s) {
    if(!s->count) return;
    printf("QY,metric=%s,n=%u,min=%u,mean=%u,max=%u,over=%u,phase=%u,block=%u\n",
           what,s->count,s->least,(unsigned)(s->sum/s->count),s->peak,s->over,s->phase,s->block);
}
#ifdef QY_MARKERS
#include "controls.inc"
#endif
static Stats warm[3],phase_ticks,seam,lcd_us[2],gate_us[2],dma_ticks[2],tail_ticks[2],active_ticks;
static Stats period, gate_gap, vsync_gap, block_span, idle_time, callback_ticks;
static Stats gap_ticks, gap_pre, lcd_gap_ticks, nonidle, between, refill_slack, interphase;
static unsigned last_loop;
static volatile unsigned ready26;
static volatile unsigned loaded[BANKS];
static TaskHandle_t owner_task;
static void resume_scan(void *ignored) { xTaskNotifyGive(owner_task); }
static struct {
    uint8_t *plane, *ram[BANKS];
    dma_descriptor_t *desc;
    QyProgress progress;
    volatile unsigned done, failed, worst;
    unsigned base, seam_start, seam_max, seam_now;
    dma_descriptor_t *last[44];
} dry;
#ifdef QY_DYNAMIC
#include "dynamic.inc"
#ifdef QY_SCHEDULED
#include "scheduled.inc"
#elif defined(QY_BACKGROUND)
#include "background.inc"
#endif
#endif

static bool IRAM_ATTR qy_copy(unsigned block, bool timed) {
    unsigned start = block*QY_BANK;
    if (start>=QY_ROWS) return false;
    unsigned rows = QY_ROWS-start;
    if(rows>QY_BANK) rows=QY_BANK;
    unsigned t=esp_cpu_get_cycle_count();
    unsigned bank=bank_for(block);
    const uint8_t *src=dry.plane+start*QY_STRIDE;
#ifdef QY_DYNAMIC
    unsigned f=timed && block==1 ? next_pattern(pattern):pattern;
    src+=f*PLANE_PITCH;
    frames[bank]=f;
#endif
    memcpy(dry.ram[bank],src,rows*QY_STRIDE);
    unsigned dt=esp_cpu_get_cycle_count()-t;
    loaded[bank]=block;
    if(block==26) ready26=esp_cpu_get_cycle_count();
    copies[block]=dt;
    if (timed && dt>dry.worst) dry.worst=dt;
    return !timed || dt<62630;
}
static bool IRAM_ATTR qy_on_eof(gdma_channel_handle_t ch, gdma_event_data_t *ev, void *user) {
    unsigned i = dry.progress.eof;
    if (dry.failed) return false;
    unsigned entry=esp_cpu_get_cycle_count();
    if (i<25) active->eof[i]=entry-active->origin;
    const unsigned b=dry.base+i;
    unsigned next=refill_after(b);
    if (i >= dry.progress.total || loaded[bank_for(b)]!=b || (intptr_t)dry.last[dry.base+i] != ev->tx_eof_desc_addr ||
#ifdef QY_DYNAMIC
        !inspect_sram(b) ||
#endif
        !qy_eof(&dry.progress,i) ||
        (i+2<dry.progress.total && !qy_queue(&dry.progress,i+2)) ||
        (next!=NO_COPY && !qy_copy(next,true))
#ifdef QY_DYNAMIC
        || !stage_head(b,next,entry)
#endif
        ) {
        dry.failed=1;
    }
#ifdef QY_SCHEDULED
    else if (dry.progress.eof!=dry.progress.total) {
        issue_read(b,entry);
        unsigned total=esp_cpu_get_cycle_count()-entry;
        if(total>max_work) max_work=total;
        if(total>=62630) dry.failed=1;
    }
#endif
    else if (dry.progress.eof==dry.progress.total) {
        active->tail=esp_cpu_get_cycle_count()-active->origin;
        dry.done=1;
    }
    return false;
}
static bool qy_links(void) {
    unsigned at = 0;
    memset(dry.desc,0,QY_LINKS*sizeof(*dry.desc));
    // Reuse two finite read-only chains. DMA descriptor writeback is off.
    for (unsigned b=0;b<44;b++) {
        unsigned len=qy_block_rows(qy_part(b>=25),b>=25?b-25:b)*QY_STRIDE, n=0;
        while (n<len) {
            unsigned size=qy_node_size(len-n);
            if (at>=QY_LINKS || size%4) return false;
            dma_descriptor_t *cur=dry.desc+at;
            cur->buffer=dry.ram[bank_for(b)]+n;
            cur->dw0.size=cur->dw0.length=size;
            cur->dw0.owner=DMA_DESCRIPTOR_BUFFER_OWNER_DMA;
            cur->dw0.suc_eof=(n+size==len);
            if (at && !(b==25 && n==0)) dry.desc[at-1].next=cur;
            dry.last[b]=cur;
            at++;n+=size;
        }
    }
    return at==QY_LINKS && qy_copy(0,false) && qy_copy(1,false) && qy_copy(25,false);
}
static inline unsigned qy_symbol(unsigned i) {
    return 0x8000u | 461u | ((qy_ticks(i)-461u)<<16);
}
static bool qy_segment(unsigned part) {
    QyPart p=qy_part(part);
    if (p.rows+p.lead+p.trail!=p.pattern*p.loops || p.pattern>=96) return false;
    dry.base=part ? 25 : 0;
    if(loaded[bank_for(dry.base)]!=dry.base || loaded[bank_for(dry.base+1)]!=dry.base+1)
        return false;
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
    lcd_ll_set_vertical_timing(lcd.hal.dev,1,part?0:4,p.rows,p.trail+(part==0)); // LCD-only trailing slot, no extra CKV or DMA
    lcd_ll_set_hsync_position(lcd.hal.dev,1);
    lcd_ll_clear_interrupt_status(lcd.hal.dev,UINT32_MAX);
    if (gdma_reset(lcd.dma_chan)!=ESP_OK ||
        gdma_start(lcd.dma_chan,(intptr_t)(dry.desc+dry.base*4))!=ESP_OK) return false;
    if (gpio_get_level(GPIO_NUM_46)) { puts("QY,STOP,GPIO46"); return false; }
    active=&obs[part];
#ifdef QY_MARKERS
    if(!control_arm(part)) { control_errors++; return false; }
#endif
    unsigned start=esp_cpu_get_cycle_count();
    taskENTER_CRITICAL(&frame_start_spinlock);
    active->launch_us=now_us();
    lcd_ll_start(lcd.hal.dev);
    unsigned launch=esp_cpu_get_cycle_count();
    active->origin=launch;

    if (part) {
        dry.seam_now=launch-dry.seam_start;
        if (dry.seam_now>dry.seam_max) dry.seam_max=dry.seam_now;
    }
    // Candidate sync point: GDCK_STA = 34 clocks following the 18-clock latch.
    unsigned offset=part?2362:374; // 8.28us guard on second segment plus 1.56us
    while ((unsigned)(esp_cpu_get_cycle_count()-launch)<offset) {}
    active->start_tick=esp_cpu_get_cycle_count();
    rmt_compat_tx_start(RMT_CKV_CHAN);
    active->rmt_tick=esp_cpu_get_cycle_count();
    active->rmt_us=now_us()-active->launch_us;
    taskEXIT_CRITICAL(&frame_start_spinlock);
    bool clk=false,screen=false;
    while ((unsigned)(esp_cpu_get_cycle_count()-start)<240000u*25u) {
        unsigned raw=rmt_ll_tx_get_interrupt_status_raw(&RMT,QY_CHANNEL);
#ifdef QY_MARKERS
        if(!control_sample(part)) { control_errors++; dry.failed=1; break; }
#endif
        if ((raw & RMT_LL_EVENT_TX_ERROR(QY_CHANNEL)) || dry.failed) break;
        clk=(raw & (RMT_LL_EVENT_TX_DONE(QY_CHANNEL)|RMT_LL_EVENT_TX_LOOP_END(QY_CHANNEL)))!=0;
        screen=(lcd.hal.dev->lcd_user.lcd_start==0);
        if(!active->loop_tick && (raw & RMT_LL_EVENT_TX_LOOP_END(QY_CHANNEL))) {
            active->loop_tick=esp_cpu_get_cycle_count();
            active->loop_us=now_us()-active->launch_us;
        }
        if(!active->tx_us && (raw & RMT_LL_EVENT_TX_DONE(QY_CHANNEL)))
            active->tx_us=now_us()-active->launch_us;
        if(screen && !active->stop_tick) {
            active->stop_tick=esp_cpu_get_cycle_count();
            active->lcd_us=now_us()-active->launch_us;
        }
        if ((lcd.hal.dev->lc_dma_int_raw.val & LCD_LL_EVENT_VSYNC_END) && active->nv<3) {
            active->vsync[active->nv++]=now_us()-active->launch_us;
            lcd_ll_clear_interrupt_status(lcd.hal.dev,LCD_LL_EVENT_VSYNC_END);
        }
        if (clk && screen && dry.done && active->nv) break;
    }
    unsigned elapsed=esp_cpu_get_cycle_count()-start;
    active->raw_lcd=lcd.hal.dev->lc_dma_int_raw.val;
    active->raw_rmt=rmt_ll_tx_get_interrupt_status_raw(&RMT,QY_CHANNEL);
    unsigned nominal=(p.rows+p.lead+p.trail+part)*19872u/10u;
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
#ifdef QY_MARKERS
    control_init();
#endif
    gdma_channel_alloc_config_t cfg_dma={.direction=GDMA_CHANNEL_DIRECTION_TX};
    ESP_ERROR_CHECK(gdma_new_channel(&cfg_dma,&lcd.dma_chan));
    gdma_trigger_t trigger=GDMA_MAKE_TRIGGER(GDMA_TRIG_PERIPH_LCD,0);
    ESP_ERROR_CHECK(gdma_connect(lcd.dma_chan,trigger));
    gdma_tx_event_callbacks_t cb={.on_trans_eof=qy_on_eof};
    ESP_ERROR_CHECK(gdma_register_tx_event_callbacks(lcd.dma_chan,&cb,NULL));
    const unsigned flags=MALLOC_CAP_INTERNAL|MALLOC_CAP_DMA;
    dry.desc=heap_caps_calloc(QY_LINKS,sizeof(*dry.desc),flags);
    for(int j=0;j<BANKS;j++) dry.ram[j]=heap_caps_aligned_alloc(16,QY_BANK*QY_STRIDE,flags);
#ifdef QY_DYNAMIC
    const unsigned allocation=PLANES*PLANE_PITCH;
#else
    const unsigned allocation=(QY_ROWS*QY_STRIDE+63u)&~63u;
#endif
    dry.plane=heap_caps_aligned_alloc(64,allocation,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    bool ok=dry.plane && dry.desc;
    for(unsigned j=0;j<BANKS;j++) ok=ok && dry.ram[j];
    if (ok) {
#ifdef QY_DYNAMIC
        prepare_planes();
#else
        for(unsigned i=0;i<QY_ROWS;i++) {
            uint8_t *row=dry.plane+i*QY_STRIDE;
            row[0]=row[1]=0;
            for(unsigned j=2;j<QY_STRIDE;j++) row[j]=(uint8_t)(i*13u+j*19u+(i>>8));
        }
#endif
    }
    unsigned sync_ticks=0;
    if (ok) {
        // Write back only our dedicated, line-aligned PSRAM allocation. The
        // plane is generated once, immediately before the first prefill.
        unsigned t=esp_cpu_get_cycle_count();
        ok=esp_cache_msync(dry.plane,allocation,ESP_CACHE_MSYNC_FLAG_DIR_C2M |
                           ESP_CACHE_MSYNC_FLAG_TYPE_DATA)==ESP_OK;
        sync_ticks=esp_cpu_get_cycle_count()-t;
    }
    if (ok) ok=xPortGetCoreID()==0;
    // Permit both idle tasks to run periodically, without disabling watchdogs.
    esp_timer_handle_t yield_timer=NULL;
    owner_task=xTaskGetCurrentTaskHandle();
    const esp_timer_create_args_t timer_cfg={.callback=resume_scan,.name="qy_gap"};
    if(ok) ok=esp_timer_create(&timer_cfg,&yield_timer)==ESP_OK;
    unsigned completed=0,slowest=0;
    unsigned last_start=0, first_start=0, last_finish=0;
    if(ok) ok=qy_links();
    unsigned preload[3]={copies[0],copies[1],copies[25]};

    unsigned bad_obs=0;
#ifdef QY_BACKGROUND
    if(ok) ok=start_reader();
#endif
    // Record all start-to-start intervals, including scheduled idle windows.
    while(ok && completed<PHASES){
#ifdef QY_DYNAMIC
        pattern=completed%PLANES;
        column=(completed/PLANES)%COLS;
#endif
        memset(obs,0,sizeof(obs));
        memset((void *)copies,0,sizeof(copies));
        unsigned start=esp_cpu_get_cycle_count();
        ok=qy_segment(0);
        if(!ok) break;
        dry.seam_start=esp_cpu_get_cycle_count();
        ok=qy_segment(1);
        if(!ok) break;
        unsigned dt=esp_cpu_get_cycle_count()-start;
        last_finish=now_us();
#ifdef QY_MARKERS
        if (!control_record(completed)) { control_errors++; ok=false; break; }
#endif
        if (!completed) first_start=obs[0].launch_us;
        else {
            unsigned interval=obs[0].origin-last_start;
            add(&period,interval,completed,0,DEADLINE);
            if(completed%128) add(&nonidle,interval,completed,0,DEADLINE);
            add(&interphase,obs[0].rmt_tick-last_loop,completed,0,0);
        }
        last_loop=obs[1].loop_tick;
        add(&gap_ticks,obs[1].rmt_tick-obs[0].loop_tick,completed,0,0);
        add(&gap_pre,obs[1].start_tick-obs[0].loop_tick,completed,0,0);
        add(&lcd_gap_ticks,obs[1].origin-obs[0].stop_tick,completed,0,0);
        add(&refill_slack,obs[0].origin+obs[0].eof[24]-ready26,completed,26,0);
        add(&between,obs[1].origin-obs[0].origin,completed,0,0);
        last_start=obs[0].origin;
        add(&gate_gap,obs[1].launch_us+obs[1].rmt_us-obs[0].launch_us-obs[0].loop_us,completed,0,0);
        add(&vsync_gap,obs[1].launch_us-obs[0].launch_us-obs[0].lcd_us,completed,0,0);
        add(&block_span,obs[0].eof[24]-obs[0].eof[0],completed,0,0);
        add(&callback_ticks,obs[0].tail-obs[0].eof[24],completed,24,0);
        add(&active_ticks,esp_cpu_get_cycle_count()-obs[0].origin,completed,0,0);
        add(&phase_ticks,dt,completed,0,0);
        add(&seam,dry.seam_now,completed,0,0);
        for(unsigned j=0;j<2;j++) {
            Observation *m=&obs[j];
            unsigned last=j?18:24;
            if(!m->lcd_us || !m->loop_us || m->nv!=1 || !m->eof[last]) bad_obs++;
            add(&lcd_us[j],m->lcd_us,completed,j,0);
            add(&gate_us[j],m->loop_us,completed,j,0);
            add(&dma_ticks[j],m->eof[last],completed,j,0);
            add(&tail_ticks[j],m->tail,completed,j,0);
        }

        for(unsigned j=0;j<44;j++) {
            if(j==0 || j==25) { if(copies[j]) ok=false; continue; }
            if(!copies[j]) ok=false;
            add(&warm[j==43?2:1],copies[j],completed,j,45120);
        }
        if(dt>slowest) slowest=dt;
        completed++;
        if(bad_obs || (int)(obs[0].origin+obs[0].eof[24]-ready26)<=0) ok=false;
        if(ok && completed<PHASES && completed%128==0){
            unsigned t=now_us();
            ok=esp_timer_start_once(yield_timer,100)==ESP_OK &&
               ulTaskNotifyTake(pdTRUE,2)==1;
            add(&idle_time,now_us()-t,completed,0,0);
        }
    }
    lcd_ll_stop(lcd.hal.dev);

#ifdef QY_BACKGROUND
    ok=finish_reader() && ok;
#endif
    if(yield_timer) esp_timer_delete(yield_timer);
    printf("QY,psram_writeback_ticks=%u\n",sync_ticks);
#ifdef QY_DYNAMIC
    report_payload();
    ok=ok && nchecked==PHASES*QY_ROWS && checked_seam==PHASES*4 &&
       checked_tail==PHASES*28 && stripes==PHASES*32 && stale==0;
#endif
    print_results(completed);
    printf("QY,initial_0_1_25_ticks=%u/%u/%u,observer_anomalies=%u,window_us=%u,deadline_ticks=%u\n",
           preload[0],preload[1],preload[2],bad_obs,last_finish-first_start,DEADLINE);
    dump("gap_before_cmd_ticks",&gap_pre); dump("gap_after_cmd_ticks",&gap_ticks);
    dump("lcd_gap_ticks",&lcd_gap_ticks); dump("lcd_start_span_ticks",&between);
    dump("period_nonidle_ticks",&nonidle); dump("interphase_ticks",&interphase);
    dump("ready26_lead_ticks",&refill_slack);
    dump("period_ticks",&period); dump("gate_gap_us",&gate_gap);
    dump("lcd_gap_us",&vsync_gap); dump("eof_span_768_ticks",&block_span);
    dump("last_isr0_ticks",&callback_ticks); dump("idle_us",&idle_time);
    dump("refill32_ticks",&warm[1]); dump("refill28_ticks",&warm[2]);
    dump("phase_ticks",&phase_ticks); dump("scan_ticks",&active_ticks); dump("rearm_ticks",&seam);
    dump("lcd0_us",&lcd_us[0]); dump("lcd1_us",&lcd_us[1]);
    dump("rmt0_us",&gate_us[0]); dump("rmt1_us",&gate_us[1]);
    dump("last_eof0_ticks",&dma_ticks[0]); dump("last_eof1_ticks",&dma_ticks[1]);
    dump("tail0_ticks",&tail_ticks[0]); dump("tail1_ticks",&tail_ticks[1]);
#ifdef QY_MARKERS
    control_report();
#endif
    deinit_dma_trans_link();
    deinit_lcd_peripheral();
    rmt_compat_disable_clock(RMT_CKV_CHAN);
    heap_caps_free(dry.desc);
    for(int j=0;j<BANKS;j++)heap_caps_free(dry.ram[j]);
    heap_caps_free(dry.plane);
    printf("QY,phases=%u,peak_refill_ticks=%u,phase_max_ticks=%u,observed_rearm_ticks=%u\n",
           completed,dry.worst,slowest,dry.seam_max);
    printf("QY,diagnostic_complete=%u,qualification=NOT_RUN\n",ok && completed==PHASES);
    return ok && completed==PHASES;
}
