// S3 N16R8 lab application only. No board GPIO assignments, PMIC or display.
#include <stdio.h>
#include <stdbool.h>
#include "esp_psram.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
bool qy_dry_run(void);
void app_main(void) {
    if (!esp_psram_is_initialized() || esp_psram_get_size() < 8 * 1024 * 1024) {
        puts("QY,unsupported PSRAM"); return;
    }
    printf("QY,internal peripherals only, no panel, no GPIO routing\n");
    bool ok = qy_dry_run();
    printf("QY,internal_test=%s,physical_timing=NOT_TESTED\n",ok ? "OK" : "FAIL");
}

