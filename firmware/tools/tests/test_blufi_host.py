"""Run production BluFi event/scan logic against deterministic SDK and queue stubs."""
from pathlib import Path
import subprocess
import tempfile
import unittest


class BlufiHostTest(unittest.TestCase):
    def test_callback_lifecycle_and_low_memory(self):
        tests = Path(__file__).resolve().parent
        firmware = tests.parents[1]
        with tempfile.TemporaryDirectory(prefix="blufi-host-") as temporary:
            root = Path(temporary)
            for name in ["esp_err.h", "esp_blufi_api.h", "esp_event.h", "esp_log.h", "esp_mac.h",
                         "esp_netif.h", "esp_timer.h", "esp_wifi.h", "esp_blufi.h", "esp_heap_caps.h",
                         "freertos/FreeRTOS.h", "freertos/task.h", "freertos/queue.h"]:
                header = root / name
                header.parent.mkdir(parents=True, exist_ok=True)
                header.write_text('#include "sdk_stubs.h"\n')
            binary = root / "blufi"
            subprocess.run([
                "cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-sign-compare",
                "-I", str(root), "-I", str(tests / "blufi"),
                "-I", str(firmware / "components/net_blufi/include"),
                str(tests / "blufi/protocol_host_test.c"), "-o", str(binary),
            ], check=True)
            result = subprocess.run([str(binary)], check=True, text=True, capture_output=True)
            self.assertEqual(result.stdout.count("PASS:"), 12, result.stdout)
            print(result.stdout, end="")

    def test_host_task_failure_and_stop_timeout(self):
        tests = Path(__file__).resolve().parent
        firmware = tests.parents[1]
        with tempfile.TemporaryDirectory(prefix="blufi-lifecycle-") as temporary:
            root = Path(temporary)
            for name in ["esp_err.h", "esp_blufi_api.h", "esp_log.h", "esp_bt.h", "esp_blufi.h",
                         "freertos/FreeRTOS.h", "freertos/task.h", "freertos/event_groups.h",
                         "nimble/nimble_port.h", "host/ble_hs.h", "host/ble_hs_stop.h",
                         "host/util/util.h", "services/gap/ble_svc_gap.h", "services/gatt/ble_svc_gatt.h",
                         "btc/btc_task.h"]:
                header = root / name
                header.parent.mkdir(parents=True, exist_ok=True)
                header.write_text('#include "lifecycle_stubs.h"\n')
            binary = root / "lifecycle"
            subprocess.run([
                "cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                "-Wno-unused-variable", "-I", str(root), "-I", str(tests / "blufi"),
                "-I", str(firmware / "components/net_blufi/include"),
                str(tests / "blufi/lifecycle_host_test.c"), "-o", str(binary),
            ], check=True)
            for scenario in ["normal", "task", "btc", "profile", "timeout"]:
                result = subprocess.run([str(binary), scenario], check=True, text=True, capture_output=True)
                self.assertEqual(result.stdout.count("PASS:"), 1, result.stdout)
                print(result.stdout, end="")

    def test_security_context_concurrent_teardown(self):
        tests = Path(__file__).resolve().parent
        firmware = tests.parents[1]
        with tempfile.TemporaryDirectory(prefix="blufi-security-") as temporary:
            root = Path(temporary)
            for name in ["esp_err.h", "esp_blufi_api.h", "esp_log.h", "esp_bt.h", "esp_system.h",
                         "esp_wifi.h", "esp_event.h", "nvs_flash.h", "esp_random.h", "esp_crc.h",
                         "freertos/FreeRTOS.h", "freertos/task.h", "freertos/event_groups.h",
                         "freertos/semphr.h", "mbedtls/aes.h", "mbedtls/dhm.h", "mbedtls/md5.h"]:
                header = root / name
                header.parent.mkdir(parents=True, exist_ok=True)
                header.write_text('#include "security_stubs.h"\n')
            binary = root / "security"
            subprocess.run([
                "cc", "-std=gnu11", "-pthread", "-Wall", "-Wextra", "-Werror",
                "-Wno-unused-function", "-Wno-unused-variable", "-Wno-unused-parameter",
                "-I", str(root), "-I", str(tests / "blufi"),
                "-I", str(firmware / "components/net_blufi/include"),
                str(tests / "blufi/security_host_test.c"), "-o", str(binary),
            ], check=True)
            result = subprocess.run([str(binary)], check=True, text=True, capture_output=True, timeout=10)
            self.assertEqual(result.stdout.count("PASS:"), 3, result.stdout)
            print(result.stdout, end="")


if __name__ == "__main__":
    unittest.main()
