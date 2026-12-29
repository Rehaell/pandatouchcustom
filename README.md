# BIGTREETECH Panda Touch — Custom ESP-IDF Firmware

An open-source **ESP-IDF v5.x + LVGL v8.4** hardware bring-up and starter dashboard firmware for the **BIGTREETECH Panda Touch** (ESP32-S3R8, 5" 800×480 RGB IPS, GT911 touch, Panda Sense AHT30).

---

## Features

- **800×480 16-bit RGB565 IPS Display** (`esp_lcd_panel_rgb`, DE mode, 14.8 MHz PCLK, double PSRAM framebuffers + internal SRAM bounce buffer for tear-free rendering)
- **Goodix GT911 Capacitive Touch** on `I2C0` with automatic `0x5D` / `0x14` address probing and LVGL pointer registration
- **LEDC PWM Backlight Control** on `GPIO21` (5 kHz, 10-bit) with persistent NVS brightness storage
- **Panda Sense (AHT30) Driver** on expansion `I2C1` (`GPIO3`/`GPIO4`, `0x38`) with CRC-8 verification, hot-plug tolerance, and an interactive **I2C1 bus scanner**
- **Wi-Fi STA Manager** with AP scanning, on-screen LVGL keyboard for password entry, NVS credential persistence, and live IP/RSSI status
- **4-Tab Starter Dashboard**:
  1. **Overview** — Hardware/SDK summary, live SRAM/PSRAM heap stats, Panda Sense temperature & humidity, GT911 diagnostics, and quick brightness slider
  2. **Display & Touch** — Backlight slider + presets, RGB565 Red/Green/Blue/White channel verification swatches, and an interactive touch crosshair test pad
  3. **Wi-Fi** — 2.4 GHz network scanner and on-screen password connect modal
  4. **System** — Verified GPIO pinout reference and software reboot

---

## Project Layout

```text
.
├── SKILLS.md                    # Original hardware notes & links
├── panda_touch-v1.0.8.1.bin     # Stock BTT firmware (ESP-IDF v5.1.7)
├── en-GB.img                    # Stock BTT language/UI asset image
├── docs/
│   └── HARDWARE.md              # Verified pinout & stock image analysis
└── firmware/
    ├── CMakeLists.txt
    ├── sdkconfig.defaults       # ESP32-S3 16MB DIO Flash + 8MB Octal PSRAM + LVGL
    ├── partitions.csv           # 16MB OTA + SPIFFS partition table
    └── main/
        ├── idf_component.yml    # Pulls lvgl/lvgl ^8.4.0
        ├── board_config.h       # All Panda Touch GPIO & timing definitions
        ├── main.c               # Boot sequence
        ├── drivers/
        │   ├── backlight.[ch]
        │   ├── display_rgb.[ch]
        │   ├── touch_gt911.[ch]
        │   ├── sensor_aht30.[ch]
        │   └── wifi_manager.[ch]
        └── ui/
            └── ui_dashboard.[ch]
```

---

## 1. Back Up Stock Flash First (Recommended)

Before flashing custom firmware, back up your Panda Touch's full 16 MB flash over the USB-C port (CH340K bridge) using `esptool`:

```bash
esptool --chip esp32s3 --port /dev/ttyUSB0 --baud 921600 read-flash 0x0 0x1000000 panda_touch_full_backup.bin
```

To restore the full backup later:

```bash
esptool --chip esp32s3 --port /dev/ttyUSB0 --baud 921600 write-flash 0x0 panda_touch_full_backup.bin
```

---

## 2. Build & Flash with ESP-IDF v5.x

Install **ESP-IDF v5.1.7+** (matching the stock firmware's SDK version) or any ESP-IDF v5.1–v5.4 release, then source its environment:

```bash
# Source your ESP-IDF installation (adjust path as needed)
source ~/esp/esp-idf/export.sh

cd firmware
idf.py set-target esp32s3
idf.py build
```

Connect the Panda Touch via **USB-C** (power switch ON) and flash:

```bash
idf.py -p /dev/ttyUSB0 flash monitor
```

*(Press `Ctrl+]` to exit the serial monitor.)*

---

## Troubleshooting

- **Red and Blue colors swapped on the Display & Touch tab?**
  In `firmware/main/drivers/display_rgb.c`, swap the `B0..B4` and `R0..R4` rows in `data_gpio_nums`.
- **Display flickering or tearing during Wi-Fi activity?**
  Lower `PANDA_LCD_PCLK_HZ` in `firmware/main/board_config.h` (e.g., from `14800000` to `12000000`) or increase `PANDA_LCD_BOUNCE_LINES` to `16`.
- **Touch not responding?**
  Check the serial monitor (`idf.py monitor`) for `touch_gt911` logs. The driver automatically probes both `0x5D` and `0x14` after hardware reset.
