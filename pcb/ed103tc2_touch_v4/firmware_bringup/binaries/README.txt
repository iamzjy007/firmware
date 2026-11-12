Low-voltage bring-up only. Built with ESP-IDF 5.3.5 for ESP32-S3.
DO NOT USE ON THE ORIGINAL SELLER BOARD. Does not enable EPD high voltage.

Files / flash offsets:
bootloader.bin       0x0000
partition-table.bin  0x8000
app.bin              0x10000

From an ESP-IDF shell in this directory, replace COMx with the CH340 port:
python -m esptool --chip esp32s3 -p COMx -b 460800 --before default_reset --after hard_reset write_flash --flash_mode dio --flash_size 16MB --flash_freq 80m 0x0 bootloader.bin 0x8000 partition-table.bin 0x10000 app.bin

No hardware flashing was performed by the design task. Firmware compile PASS
does not mean touch sensitivity, SD stability or deep-sleep current was measured.
