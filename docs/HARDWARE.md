# BIGTREETECH Panda Touch — Hardware Reference

## SoC & Memory Specifications

| Property | Specification |
|---|---|
| **MCU** | ESP32-S3R8 (Dual-core 32-bit Xtensa LX7, up to 240 MHz) |
| **Flash** | 16 MB SPI Flash (DIO mode @ 80 MHz) |
| **PSRAM** | 8 MB Octal PSRAM (@ 80 MHz) |
| **Display** | 5.0" 800×480 IPS TFT, 16-bit Parallel RGB565 (DE mode) |
| **Touch** | Goodix GT911 Capacitive Touch (`I2C0`) |
| **Wireless** | 2.4 GHz Wi-Fi (IEEE 802.11 b/g/n) |
| **Logic Voltage** | 3.3 V |
| **Power / Battery** | USB-C 5 V input, built-in Li-Po battery (~30 min portable runtime) |

---

## Flash Partition Table (`firmware/partitions.csv`)

16 MB dual-OTA layout configured at offset `0x8000`:

| Name | Type | SubType | Offset | Size | Purpose |
|---|---|---|---|---|---|
| `nvs` | `data` | `nvs` | `0x9000` | `0x5000` (20 KB) | Non-volatile settings, Wi-Fi & printer configs |
| `otadata` | `data` | `ota` | `0xe000` | `0x2000` (8 KB) | Active OTA slot selector |
| `app0` | `app` | `ota_0` | `0x10000` | `0x480000` (4.5 MB) | OTA firmware slot 0 |
| `app1` | `app` | `ota_1` | `0x490000` | `0x480000` (4.5 MB) | OTA firmware slot 1 |
| `spiffs` | `data` | `spiffs` | `0x910000` | `0x6e0000` (6.875 MB) | SPIFFS filesystem partition |
| `coredump` | `data` | `coredump` | `0xff0000` | `0x10000` (64 KB) | Crash coredump storage |

---

## ESP32-S3 GPIO Pinout

### 1. 5" 800×480 16-bit RGB565 IPS Display (DE Mode)

| Signal | GPIO | Notes |
|---|---|---|
| `PCLK` | `GPIO 5` | 14.8 MHz pixel clock (`pclk_active_neg = 1`) |
| `DE` | `GPIO 38` | Data Enable (HSYNC/VSYNC unused in DE mode) |
| `LCD_RST` | `GPIO 46` | Active-low hardware reset |
| `BL_PWM` | `GPIO 21` | Backlight brightness via LEDC PWM (25 kHz ultrasonic, 10-bit) |
| `R0..R4` | `GPIO 6, 7, 8, 9, 10` | 5-bit Red channel |
| `G0..G5` | `GPIO 11, 12, 13, 14, 15, 16` | 6-bit Green channel |
| `B0..B4` | `GPIO 17, 18, 48, 47, 39` | 5-bit Blue channel |

### 2. Capacitive Touch Controller (Goodix GT911 — `I2C0`)

| Signal | GPIO | Notes |
|---|---|---|
| `SCL` | `GPIO 1` | 400 kHz `I2C0` |
| `SDA` | `GPIO 2` | 400 kHz `I2C0` |
| `INT` | `GPIO 40` | Interrupt / address strapping |
| `RST` | `GPIO 41` | Active-low reset |
| I2C Address | `0x5D` / `0x14` | Automatically detected by `touch_gt911.c` |

### 3. Expansion I2C Port (Panda Sense — `I2C1`)

| Signal | GPIO | Notes |
|---|---|---|
| `SCL` | `GPIO 3` | 100 kHz `I2C1` (rear 4-pin header) |
| `SDA` | `GPIO 4` | 100 kHz `I2C1` (rear 4-pin header) |
| Sensor | `AHT30` (`0x38`) | Ambient temperature & humidity with CRC-8 |

### 4. USB & Serial

| Interface | Pins / Chip | Notes |
|---|---|---|
| **USB-C** | `CH340K` → `UART0` | Serial flashing, 115200 bps console, 5 V power & charging |
| **USB-A Host** | `GPIO 19` (`D-`), `GPIO 20` (`D+`) | Native ESP32-S3 USB OTG host |
