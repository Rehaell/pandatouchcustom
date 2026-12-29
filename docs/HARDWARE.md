# BIGTREETECH Panda Touch — Hardware & Stock Firmware Notes

## Stock Firmware Inspection (`panda_touch-v1.0.8.1.bin`)

Extracted via `esptool --chip esp32s3 image-info panda_touch-v1.0.8.1.bin`:

| Property | Value |
|---|---|
| **Chip** | ESP32-S3 (`Chip ID: 9`, rev `v0.0–v0.99`) |
| **Flash Config** | 16 MB, DIO mode, 80 MHz |
| **Project Name** | `pandatouch` |
| **App Version** | `v1.0.8-b0000-107-g03a6bd4f-dirt` |
| **ESP-IDF Version** | `v5.1.7` |
| **Entry Point** | `0x4037926c` |
| **Segments** | 5 (DROM `0xfcfd0`, DRAM `0x3020`, IROM `0x1892dc`, DRAM `0x1ec0`, IRAM `0x1b5f8`) |
| **UI Framework** | LVGL (with SPIFFS `/spiffs` config storage and USB MSC `/usb`) |

`en-GB.img` (5.72 MB) is the external language/UI asset partition image paired with the stock application.

---

## Verified ESP32-S3 GPIO Pinout

### 1. 5" 800×480 16-bit RGB565 IPS Display (DE Mode)

| Signal | GPIO | Notes |
|---|---|---|
| `PCLK` | `GPIO 5` | 14.8 MHz pixel clock (`pclk_active_neg = 1`) |
| `DE` | `GPIO 38` | Data Enable (HSYNC/VSYNC unused in DE mode) |
| `LCD_RST` | `GPIO 46` | Active-low hardware reset |
| `BL_PWM` | `GPIO 21` | Backlight brightness via LEDC PWM |
| `R0..R4` | `GPIO 6, 7, 8, 9, 10` | 5-bit Red channel |
| `G0..G5` | `GPIO 11, 12, 13, 14, 15, 16` | 6-bit Green channel |
| `B0..B4` | `GPIO 17, 18, 48, 47, 39` | 5-bit Blue channel |

### 2. Capacitive Touch Controller (Goodix GT911 — `I2C0`)

| Signal | GPIO | Notes |
|---|---|---|
| `SCL` | `GPIO 1` | 400 kHz I2C0 |
| `SDA` | `GPIO 2` | 400 kHz I2C0 |
| `INT` | `GPIO 40` | Interrupt / address strapping |
| `RST` | `GPIO 41` | Active-low reset |
| I2C Address | `0x5D` / `0x14` | Auto-probed by `touch_gt911.c` |

### 3. Expansion I2C Port (Panda Sense — `I2C1`)

| Signal | GPIO | Notes |
|---|---|---|
| `SCL` | `GPIO 3` | 100 kHz I2C1 (rear 4-pin header) |
| `SDA` | `GPIO 4` | 100 kHz I2C1 (rear 4-pin header) |
| Sensor | `AHT30` (`0x38`) | Temperature & humidity with CRC-8 |

### 4. USB & Serial

| Interface | Pins / Chip | Notes |
|---|---|---|
| **USB-C** | `CH340K` → `UART0` | Flashing, 115200 bps serial console, 5V power/charging |
| **USB-A Host** | `GPIO 19` (`D-`), `GPIO 20` (`D+`) | Native ESP32-S3 USB OTG host for FAT32 drives |
