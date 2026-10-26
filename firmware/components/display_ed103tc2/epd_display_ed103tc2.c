/**
 * @file epd_display_ed103tc2.c
 * @brief ED103TC2 屏定义，参数来源：
 *   - 分辩率 / 总线宽度：E Ink ED103TC2 规格（1872x1404，2ch 8bit = 16bit，40pin FPC）
 *   - bus_speed：与官方 ED103MC2 / ED078KC1（同分辩率 16bit）一致取 11 MHz
 *   - 波形：由 Kconfig 选择（默认借用 epdiy_ED097TC2）
 */
#include <sdkconfig.h>

#include "epdiy.h"
#include "epd_display.h"
#include "epd_internals.h"

#include "display_ed103tc2.h"

#if CONFIG_ED103TC2_WAVEFORM_CUSTOM
// 由 inkwave + epdiy/scripts/waveform_hdrgen.py epdiy_ED103TC2 生成，
// 放到本组件目录 waveforms/epdiy_ED103TC2.h。
#include "waveforms/epdiy_ED103TC2.h"
#define ED103TC2_WAVEFORM (&epdiy_ED103TC2)
#define ED103TC2_WAVEFORM_NAME "epdiy_ED103TC2 (custom .wbf)"
#elif CONFIG_ED103TC2_WAVEFORM_ED047TC2
#define ED103TC2_WAVEFORM (&epdiy_ED047TC2)
#define ED103TC2_WAVEFORM_NAME "epdiy_ED047TC2 (borrowed from ED078KC1)"
#elif CONFIG_ED103TC2_WAVEFORM_ED133UT2
#define ED103TC2_WAVEFORM (&epdiy_ED133UT2)
#define ED103TC2_WAVEFORM_NAME "epdiy_ED133UT2 (borrowed)"
#else
#define ED103TC2_WAVEFORM (&epdiy_ED097TC2)
#define ED103TC2_WAVEFORM_NAME "epdiy_ED097TC2 (borrowed, seller hint)"
#endif

// Kconfig 的 bool 未选中时宏不存在，只能用 #ifdef 拼 display_type
#ifdef CONFIG_ED103TC2_MIRRORED
#define ED103TC2_FLAG_MIRROR DISPLAY_TYPE_HORIZONTAL_MIRRORED
#else
#define ED103TC2_FLAG_MIRROR DISPLAY_TYPE_GENERIC
#endif

#ifdef CONFIG_ED103TC2_UPSEQ_MC2
#define ED103TC2_FLAG_UPSEQ DISPLAY_UPSEQ_MC2
#else
#define ED103TC2_FLAG_UPSEQ DISPLAY_TYPE_GENERIC
#endif

#define ED103TC2_DISPLAY_TYPE ((enum EpdDisplayType)(ED103TC2_FLAG_MIRROR | ED103TC2_FLAG_UPSEQ))

const EpdDisplay_t ED103TC2 = {
    .width = 1872,
    .height = 1404,
    .bus_width = 16,
    .bus_speed = CONFIG_ED103TC2_BUS_SPEED_MHZ,
    .default_waveform = ED103TC2_WAVEFORM,
    .display_type = ED103TC2_DISPLAY_TYPE,
};

const char* ed103tc2_waveform_name(void) {
    return ED103TC2_WAVEFORM_NAME;
}
