// Internal timing markers only. No I2C traffic, GPIO matrix or supply control.
// Channel 1 owns memory blocks 1 and 2 for CKV. Channels 0 and 3 each
// consume one memory block. TX_DONE is polled, never treated as an output edge.
enum { MARK_GROUP=11, MARK_ERROR=RMT_LL_EVENT_TX_ERROR(0)|RMT_LL_EVENT_TX_ERROR(3) };
static Stats mark0[2],mark3[2],mark_delta,go_offset[2];
static unsigned stamps[2][2], control_errors;

static void control_init(void) {
    for(unsigned ch=0;ch<=3;ch+=3) {
        rmt_ll_tx_set_channel_clock_div(&RMT,ch,1);
        rmt_ll_tx_set_mem_blocks(&RMT,ch,1);
        rmt_ll_tx_fix_idle_level(&RMT,ch,0,true);
        rmt_ll_tx_enable_carrier_modulation(&RMT,ch,false);
        rmt_ll_tx_enable_loop(&RMT,ch,false);
        rmt_ll_tx_enable_loop_count(&RMT,ch,false);
    }
    rmt_ll_tx_clear_sync_group(&RMT);
    rmt_ll_tx_enable_sync(&RMT,true);
    rmt_ll_tx_sync_group_add_channels(&RMT,MARK_GROUP);
}

static bool control_arm(unsigned part) {
    rmt_ll_tx_reset_channels_clock_div(&RMT,MARK_GROUP);
    for(unsigned ch=0;ch<=3;ch+=3) {
        unsigned rows=part?604:(ch?5:1);
        unsigned remaining=(rows*3312u+2u)/5u;
        unsigned n=0;
        while(remaining) {
            unsigned dc=remaining>60000?60000:remaining;
            unsigned w=0x80008000u | (dc/2u) | ((dc-dc/2u)<<16);
            if(n>=47 || dc<2) return false;
            RMTMEM.chan[ch].data32[n].val=w;
            if(RMTMEM.chan[ch].data32[n].val!=w) return false;
            remaining-=dc;
            n++;
        }
        RMTMEM.chan[ch].data32[n].val=0;
        rmt_ll_tx_reset_pointer(&RMT,ch);
        rmt_ll_clear_interrupt_status(&RMT,RMT_LL_EVENT_TX_MASK(ch)|RMT_LL_EVENT_TX_ERROR(ch));
        stamps[part][ch==3]=0;
    }
    rmt_ll_tx_start(&RMT,0);
    rmt_ll_tx_start(&RMT,3);
    return !(RMT.int_raw.val&(MARK_ERROR|RMT_LL_EVENT_TX_DONE(0)|RMT_LL_EVENT_TX_DONE(3)));
}

static inline bool control_sample(unsigned part){
    unsigned r=RMT.int_raw.val;
    if(r&MARK_ERROR) return false;
    if(!stamps[part][0] && (r&RMT_LL_EVENT_TX_DONE(0)))
        stamps[part][0]=esp_cpu_get_cycle_count()-active->origin;
    if(!stamps[part][1] && (r&RMT_LL_EVENT_TX_DONE(3)))
        stamps[part][1]=esp_cpu_get_cycle_count()-active->origin;
    return true;
}

static bool control_record(unsigned phase){
    for(unsigned i=0;i<2;i++){
        unsigned a=stamps[i][0],b=stamps[i][1];
        if (!a || !b || (!i && b<=a)) return false;
        add(&mark0[i],a,phase,i,0);
        add(&mark3[i],b,phase,i,0);
        add(&go_offset[i],obs[i].rmt_tick-obs[i].origin,phase,i,0);
    }
    add(&mark_delta,stamps[0][1]-stamps[0][0],phase,0,0);
    return true;
}
static void control_report(void){
    rmt_ll_tx_enable_sync(&RMT,false);
    rmt_ll_tx_clear_sync_group(&RMT);
    rmt_ll_tx_stop(&RMT,0);
    rmt_ll_tx_stop(&RMT,3);
    printf("QY,control_errors=%u,GPIO_route=NONE,XL9535=ABSENT\n",control_errors);
    dump("line1_ticks",&mark0[0]);
    dump("line5_ticks",&mark3[0]);
    dump("line1_to_5_ticks",&mark_delta);
    dump("end604_a_ticks",&mark0[1]);
    dump("end604_b_ticks",&mark3[1]);
    dump("rmt_offset0_ticks",&go_offset[0]);
    dump("rmt_offset1_ticks",&go_offset[1]);
}
