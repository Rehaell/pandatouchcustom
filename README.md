# BIGTREETECH Panda Touch — Custom ESP-IDF Firmware

An open-source **ESP-IDF v5.x + LVGL v8.4** custom firmware for the **BIGTREETECH Panda Touch** (ESP32-S3R8, 5" 800×480 RGB IPS, GT911 touch, Panda Sense AHT30), featuring full Bambu Lab LAN-Mode printer control, a mirrored Web UI dashboard, Over-The-Air (OTA) updates, and optional **Bambuddy**, **Panda Branch Plus**, and **Cam Snaps** integrations.

---

## Screenshots

| Home | Control |
| :---: | :---: |
| ![Home](docs/screenshots/home.png) | ![Control](docs/screenshots/control.png) |

| AMS | Buddy (Bambuddy) |
| :---: | :---: |
| ![AMS](docs/screenshots/ams.png) | ![Buddy](docs/screenshots/buddy.png) |

| Branch (Panda Branch Plus) | Snaps (Cam Snaps) |
| :---: | :---: |
| ![Branch](docs/screenshots/branch.png) | ![Snaps](docs/screenshots/snaps.png) |

| Printers | Settings & OTA |
| :---: | :---: |
| ![Printers](docs/screenshots/printers.png) | ![Settings & OTA](docs/screenshots/settings.png) |

---

## TODO

- [ ] Fix the Thumbnail/layer snapshot on main screen
- [x] Enable Panda Branch Plus integration via custom firmware

---

## Features

### Hardware & Core Drivers
- **800×480 16-bit RGB565 IPS Display** (`esp_lcd_panel_rgb`, DE mode, 14.8 MHz PCLK, dual PSRAM framebuffers + internal SRAM bounce buffer)
- **Goodix GT911 Capacitive Touch** on `I2C0` with automatic `0x5D` / `0x14` address detection
- **Ultrasonic 25 kHz Backlight & Idle Sleep** on `GPIO21` with adjustable active brightness (`10–100%`, persisted to NVS), configurable dim timeout (`1`, `5`, `15`, `30` min, or `Always on`, dimming to `5%`), plus screen-off idle sleep (`OFF`, `5`, `15` min) that **only triggers when the printer is truly idle** (never while printing, heating, or running a stage) with Wi-Fi modem sleep, tap-to-wake, and a responsive Web UI
- **Panda Sense (AHT30)** ambient temperature & humidity sensor on expansion `I2C1` (`GPIO3`/`GPIO4`, `0x38`) with CRC-8 verification
- **Wi-Fi STA Manager & Network Clock** with AP scanning, on-screen keyboard, NVS credential storage, SNTP time sync, and configurable UTC timezone offset

### Bambu Lab LAN-Mode & Bambuddy Integration
- **Multi-Printer Support (4 Slots)** with SSDP UDP multicast auto-discovery (`239.255.255.250:2021`) and NVS persistence
- **Bambu Lab MQTTS Client (Port 8883)** with real-time telemetry, HMS/stage notification alerts (with detail popup & error clearing), AMS + External spool management, print speed presets, motion jogging, extrusion, temperature, and fan control
- **Live Print Thumbnails**:
  - When **Buddy** is enabled: fetches the active print cover image from your Bambuddy instance (`/api/v1/printers/{id}/cover`)
  - When **Buddy** is disabled: captures per-layer live frames from the printer camera (TLS port 6000) with FTPS `.3mf` plate PNG fallback (port 990)
  - When idle or finished: displays the embedded chibi cyberpunk panda mascot
- **Optional Bambuddy Module (`Settings → Extra → Buddy`)**: displays Bambuddy fleet status, print queue, recent archives, and statistics. Disabling it reboots the device and completely unloads the Bambuddy task, buffers, and UI widgets to maximize free RAM and speed.
- **Optional Panda Branch Plus Module (`Settings → Extra → Branch Plus`)**: controls all **5× 5V USB Type-C** (`5V-OUT 1..5`) and **5× 24V MX3.0** (`24V-OUT 1..5`) power outputs with per-port overcurrent fault warnings and All ON/OFF controls, supporting both **Direct (ESP-IDF)** and **ESPHome** modes for boards flashed with [Rehaell/pandabranchcustom](https://github.com/Rehaell/pandabranchcustom). Disabling it reboots and unloads the module to save RAM.
- **Optional Cam Snaps Module (`Settings → Extra → Cam Snaps`)**: displays a direct LAN camera snapshot (`HTTP/HTTPS` JPEG/PNG) or low-bitrate **MJPEG RTSP** sub-stream (`≤ 640×480`; ESP32-S3 has no H.264 decoder) cropped-in on the Home screen, with tap-to-enlarge fullscreen lightbox and a dedicated **Snaps** configuration/preview screen. Disabling it reboots and unloads the module to save RAM.

### Touchscreen & Mirrored Web UI (`http://<device-ip>/`)
1. **Home** — Print status with horizontal progress bar, start time, layer counter, ETA & finish clock time, Pause/Resume & Stop controls, Current Layer / Idle mascot preview, Thermals & Light (clickable Nozzle/Heatbed tiles + Panda Sense Ambient/Humidity tiles + Chamber Light toggle), Filaments bar (`A1`–`A4` + `Ext` spool icons with color & material, tapping opens AMS), and Print Speed (`Silent`, `Normal`, `Fast`, `Faster`)
2. **Control** — **Toolhead** (step size, XY/Home/Z jog pad), **Extruder** (`Retract -10` / `Extrude +10`), **Heaters** (Nozzle & Heatbed with custom icons and quick +/-/Off controls), and **Fans** (Part, Aux, and Chamber fan sliders with fan icons)
3. **AMS** — 4 AMS slots + External Spool with filament color & type editor popups, Load/Unload controls, and active tray indicator
4. **Buddy** *(optional)* — Bambuddy fleet overview, queue, archives, and cog configuration modal
5. **Branch** *(optional)* — Panda Branch Plus 5V USB & 24V MX3.0 port toggles, All ON/OFF rail buttons, per-port overcurrent fault warnings, and cog configuration modal (Direct vs ESPHome)
6. **Snaps** *(optional)* — LAN camera snapshot (HTTP JPEG/PNG) or low-bitrate MJPEG RTSP stream configuration & live preview; when configured, replaces the Home screen thumbnail cropped-in and opens a full-size lightbox when tapped
7. **Printers** — Saved printer slots (Select / Edit / Delete) and live LAN SSDP discovery list
8. **Settings & OTA** — Wi-Fi scanner (dynamically compacted on the touchscreen when connected), Brightness slider (`10–100%`), Backlight Timeout (`1m` / `5m` / `15m` / `30m` / `Always on`), Device Sleep when idle (`OFF` / `5m` / `15m`), CPU & SRAM/PSRAM telemetry, Web OTA `.bin` upload, OTA slot switcher, Reboot, and **Extra** toggles (**Buddy**, **Branch Plus**, **Cam Snaps**)

---

## Project Layout

```text
.
├── docs/
│   └── HARDWARE.md                  # Hardware specs, partition table & GPIO pinout
└── firmware/
    ├── CMakeLists.txt
    ├── sdkconfig.defaults           # ESP32-S3 16MB DIO Flash + 8MB Octal PSRAM + LVGL
    ├── partitions.csv               # 16MB dual-OTA + SPIFFS partition table
    └── main/
        ├── idf_component.yml        # Pulls lvgl/lvgl ^8.4.0
        ├── board_config.h           # GPIO, LCD timing & firmware version definitions
        ├── main.c                   # Boot sequence
        ├── drivers/
        │   ├── backlight.[ch]       # Smooth LEDC backlight & debounced NVS save
        │   ├── display_rgb.[ch]     # 800x480 RGB565 panel & LVGL display task
        │   ├── touch_gt911.[ch]     # GT911 capacitive touch driver
        │   ├── sensor_aht30.[ch]    # Panda Sense AHT30 temperature/humidity driver
        │   ├── wifi_manager.[ch]    # Wi-Fi STA, AP scan & SNTP clock
        │   └── ota_server.[ch]      # Embedded HTTP Web UI, JSON API & OTA endpoint
        ├── bambu/
        │   ├── bambu_types.h        # Shared printer telemetry & AMS data structures
        │   ├── bambu_store.[ch]     # NVS multi-printer configuration store
        │   ├── bambu_discovery.[ch] # Bambu LAN SSDP discovery listener
        │   ├── bambu_mqtt.[ch]      # Bambu Lab LAN-Mode MQTTS client
        │   ├── bambu_thumb.[ch]     # Live camera / FTPS .3mf / Bambuddy thumbnails
        │   ├── bambuddy_client.[ch] # Optional Bambuddy REST API client
        │   ├── branch_client.[ch]   # Optional Panda Branch Plus Direct/ESPHome client
        │   └── cam_snaps.[ch]       # Optional LAN HTTP snapshot / RTSP MJPEG client
        ├── ui/
        │   └── ui_dashboard.[ch]    # 8-screen LVGL touchscreen interface
        └── web/
            ├── index.html           # Embedded single-page Web UI dashboard
            └── panda_idle.png       # Embedded idle mascot image
```

---

## Build & Flash with ESP-IDF v5.x

Install **ESP-IDF v5.3+** (or ESP-IDF v5.1–v5.4), then source its environment and build:

```bash
# Source your ESP-IDF installation (adjust path as needed)
source ~/esp/esp-idf/export.sh

cd firmware
idf.py set-target esp32s3
idf.py build
```

This produces `firmware/build/pandatouch_custom.bin`.

### Initial Serial Flash (USB-C)

Connect the Panda Touch via **USB-C** (power switch ON) and flash:

```bash
idf.py -p /dev/ttyUSB0 flash monitor
```

*(Press `Ctrl+]` to exit the serial monitor.)*

### Over-The-Air (OTA) Updates

Once connected to Wi-Fi, open `http://<panda-touch-ip>/` in any browser, navigate to **Settings & OTA**, select `firmware/build/pandatouch_custom.bin`, and click **Flash via OTA**. The device flashes the inactive OTA slot and reboots automatically.

---

## Troubleshooting

- **Red and Blue colors swapped?**
  In `firmware/main/drivers/display_rgb.c`, swap the `B0..B4` and `R0..R4` rows in `data_gpio_nums`.
- **Display flickering or tearing during heavy Wi-Fi activity?**
  Lower `PANDA_LCD_PCLK_HZ` in `firmware/main/board_config.h` (e.g., from `14800000` to `12000000`) or increase `PANDA_LCD_BOUNCE_LINES` to `16`.
- **Touch not responding?**
  Check the serial monitor (`idf.py monitor`) for `touch_gt911` logs. The driver automatically checks both `0x5D` and `0x14` after hardware reset.

---

## Disclaimer

- **Trademarks & Intellectual Property:** **BIQU**, **BIGTREETECH**, **Panda Touch**, **Panda Sense**, and **Panda Branch** / **Panda Branch Plus** are trademarks and property of **BIQU / BIGTREETECH**. **Bambu Lab**, **P1S**, **AMS**, and related printer names are trademarks and property of **Bambu Lab**. **Bambuddy** and all other third-party product or project names mentioned remain the intellectual property of their respective owners.
- **No Affiliation:** This is an independent, unofficial open-source project and is not affiliated with, endorsed by, or sponsored by BIQU / BIGTREETECH or Bambu Lab.
- **Research & Non-Commercial Use:** This software was created strictly for educational, hobbyist, and research purposes and is not intended to be sold or distributed commercially.
- **Use at Your Own Risk:** This firmware is provided *"as is"*, without warranty of any kind. Flashing custom firmware may void your hardware warranty, and controlling heated 3D printer components or motion systems carries inherent safety risks. Always monitor your printer during operation — the authors assume no liability for any damage, injury, or data loss resulting from the use of this software.
