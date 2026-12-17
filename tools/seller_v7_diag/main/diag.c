#include "sdkconfig.h"
#if !CONFIG_APP_BUILD_TYPE_RAM || !CONFIG_IDF_TARGET_ESP32S3 || CONFIG_ESP32S3_DATA_CACHE_LINE_SIZE != 64
#error Requires seller S3 RAM configuration
#endif
// Reuse private LCD helpers without compiling the original dry-run entry.
#undef CONFIG_APP_MODE_SCAN_DRY
#include "output_lcd/lcd_driver.c"
#ifdef QY_CADENCE
#include "cadence.inc"
#else
#include "diagnostic.inc"
#endif
