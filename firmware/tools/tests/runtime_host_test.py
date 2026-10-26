"""Compile production reader_runtime.c with isolated deterministic SDK headers."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


class RuntimeOwnerHostTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temporary = tempfile.TemporaryDirectory(prefix="runtime-host-")
        cls.root = Path(cls.temporary.name)
        firmware = Path(__file__).resolve().parents[2]
        headers = {
            "esp_log.h": "#pragma once\n#define ESP_LOGE(tag, ...) ((void)(tag))\n#define ESP_LOGI(tag, ...) ((void)(tag))\n",
            "freertos/FreeRTOS.h": """#pragma once
#include <stdint.h>
typedef uint32_t TickType_t;
typedef int BaseType_t;
#define pdTRUE 1
#define pdFALSE 0
#define portMAX_DELAY UINT32_MAX
#define pdMS_TO_TICKS(value) ((TickType_t)(value))
""",
            "freertos/queue.h": """#pragma once
#include "FreeRTOS.h"
typedef struct RuntimeQueue* QueueHandle_t;
QueueHandle_t xQueueCreate(unsigned capacity, unsigned item_size);
void vQueueDelete(QueueHandle_t queue);
BaseType_t xQueueSend(QueueHandle_t queue, const void* item, TickType_t wait);
BaseType_t xQueueOverwrite(QueueHandle_t queue, const void* item);
BaseType_t xQueueReceive(QueueHandle_t queue, void* item, TickType_t wait);
BaseType_t xQueueReset(QueueHandle_t queue);
unsigned uxQueueMessagesWaiting(QueueHandle_t queue);
""",
            "freertos/task.h": "#pragma once\n#include \"FreeRTOS.h\"\n",
            "freertos/idf_additions.h": "#pragma once\nvoid vTaskDeleteWithCaps(void* handle);\n",
            "book_ui.h": """#pragma once
#include <stdbool.h>
bool book_ui_on_key(int button);
bool book_ui_on_long_key(int button);
bool book_ui_on_repeat(int button);
void book_ui_poll(void);
""",
        }
        for name, contents in headers.items():
            target = cls.root / name
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(contents)
        cls.binary = cls.root / "runtime-owner"
        command = [
            "cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-g",
            "-I", str(cls.root),
            "-I", str(firmware / "components/reader_runtime/include"),
            "-I", str(firmware / "components/buttons_adc/include"),
            str(firmware / "components/reader_runtime/reader_runtime.c"),
            str(firmware / "tools/tests/runtime_owner_host.c"),
            "-o", str(cls.binary),
        ]
        if os.environ.get("RUNTIME_SANITIZE") == "1":
            command += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        subprocess.run(command, check=True, capture_output=True, text=True)

    @classmethod
    def tearDownClass(cls):
        cls.temporary.cleanup()

    def run_scenario(self, scenario):
        result = subprocess.run([str(self.binary), scenario], check=True, timeout=5, capture_output=True, text=True)
        self.assertEqual(result.stdout.count("PASS:"), 1, result.stdout)
        print(result.stdout, end="")

    def test_idle_owner_polls_without_keys(self): self.run_scenario("idle")
    def test_repeat_flood_preserves_select_and_back(self): self.run_scenario("flood")
    def test_repeat_queue_coalesces(self): self.run_scenario("coalesce")
    def test_normal_command_priority_clears_stale_repeat(self): self.run_scenario("transition")
    def test_normal_queue_full_has_explicit_drop(self): self.run_scenario("full")
    def test_second_queue_oom_rolls_back_first(self): self.run_scenario("second-oom")
    def test_owner_initialization_failure_deletes_with_caps(self): self.run_scenario("owner-oom")


if __name__ == "__main__":
    unittest.main()
