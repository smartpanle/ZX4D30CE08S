# ZX4D30CE40S-V13 — ESP32-P4 Smart Display Firmware

[中文版本](./README_CN.md)

[![ESP-IDF](https://img.shields.io/badge/ESP--IDF-v6.0.1-blue)](https://github.com/espressif/esp-idf)
[![LVGL](https://img.shields.io/badge/LVGL-9.4-green)](https://lvgl.io/)
[![License](https://img.shields.io/badge/License-Apache%202.0-orange)](LICENSE)
[![Firmware Version](https://img.shields.io/badge/version-v0.0.1-lightgrey)](CMakeLists.txt)

A production-ready firmware for the **ZX4D30CE40S-V13** smart display module, built on **ESP-IDF v6.0.1** targeting the **ESP32-P4**. Combines a vibrant 5-inch 800×480 RGB LCD, LVGL 9.4 UI framework, esp-hosted dual-chip WiFi, and a rich peripheral ecosystem — SD card, LittleFS, OTA updates, and a debug terminal — into a single, configurable codebase.

> **Project name** in CMake: `lcd_layer_blending` · **Firmware version**: `v0.0.1`

---

## Table of Contents

- [Hardware Overview](#hardware-overview)
- [Architecture](#architecture)
- [Features](#features)
- [Project Structure](#project-structure)
- [Prerequisites](#prerequisites)
- [Quick Start](#quick-start)
- [Configuration](#configuration)
  - [LCD and Display](#lcd-and-display)
  - [User Interface](#user-interface)
  - [SD Card](#sd-card)
  - [WiFi and Networking](#wifi-and-networking)
- [Partition Table](#partition-table)
- [Co-Processor (Slave) Firmware](#co-processor-slave-firmware)
- [Debug Terminal](#debug-terminal)
- [Crash Analysis](#crash-analysis)
- [Dependencies](#dependencies)
- [Troubleshooting](#troubleshooting)
- [License](#license)

---

## Hardware Overview

| Component | Detail |
|-----------|--------|
| **Main SoC** | Espressif ESP32-P4 |
| **Display** | 5.0 inch TFT-LCD, 800 × 480 pixels |
| **Interface** | RGB 565 parallel (16-bit), 25 MHz pixel clock |
| **Color depth** | 16-bit (RGB 5-6-5) |
| **Touch** | Capacitive, I2C (CST3240 / compatible) |
| **Wireless Co-Processor** | ESP32-C61 via SDIO (esp-hosted) |
| **Storage** | Micro-SD card (SDMMC 4-bit HS), LittleFS flash partition |
| **Backlight** | PWM-controlled (GPIO 16, LEDC) |
| **USB** | TinyUSB CDC serial |

### RGB Data Bus Layout

The RGB interface uses **D1–D11 and D13–D17** for the 16 data lines. D0 and D12 are not bonded and are pulled high externally so the controller sees the standard 5-6-5 bit packing:

```
R4..R0 : D5..D1     (5 bits)
G5..G0 : D11..D6    (6 bits)
B4..B0 : D17..D13   (5 bits)
```

### Pin Map

Full pin definitions live in [`components/custom_board/include/custom_board.h`](components/custom_board/include/custom_board.h).

**RGB Timing Signals**

| Signal | GPIO |
|--------|------|
| PCLK   | 49   |
| VSYNC  | 46   |
| HSYNC  | 47   |
| DE     | 45   |

**Touch (I2C)**

| Signal | GPIO |
|--------|------|
| SDA    | 14   |
| SCL    | 15   |
| INT    | 0    |
| RST    | 1    |

**SD Card (SDMMC 4-bit)**

| Signal | GPIO |
|--------|------|
| CLK    | 43   |
| CMD    | 44   |
| D0     | 39   |
| D1     | 40   |
| D2     | 41   |
| D3     | 42   |
| CD/DET | 17   |
| PWR EN | 18   |

**Backlight** on GPIO 16 · **WiFi Enable** on GPIO 28

---

## Architecture

```
┌──────────────────────────────────────────────────┐
│                  ESP32-P4 (Host)                  │
│                                                  │
│  ┌──────────┐  ┌──────────┐  ┌───────────────┐  │
│  │  LVGL 9  │  │ Brookesia│  │ lv_demo_bench │  │
│  │  render  │  │   phone  │  │    mark       │  │
│  └────┬─────┘  └────┬─────┘  └───────┬───────┘  │
│       │             │                │          │
│  ┌────▼─────────────▼────────────────▼───────┐  │
│  │          esp_lvgl_adapter                 │  │
│  │  (frame buffer in PSRAM + bounce buffer)  │  │
│  └──────────────────┬───────────────────────┘  │
│                     │ RGB 565 parallel (16-bit)│
│  ┌──────────────────▼───────────────────────┐  │
│  │     5.0 inch TFT-LCD  800x480           │  │
│  └──────────────────────────────────────────┘  │
│                                                  │
│  ┌──────────┐  ┌─────────┐  ┌───────────────┐  │
│  │ SD Card  │  │ LittleFS│  │ Debug Terminal│  │
│  │ (FAT)    │  │ (res)   │  │ (UART/CDC)    │  │
│  └──────────┘  └─────────┘  └───────────────┘  │
│                                                  │
│  ┌──────────────────────────────────────────┐   │
│  │     esp_hosted (SDIO host transport)      │   │
│  └──────────────────┬───────────────────────┘   │
└─────────────────────┼───────────────────────────┘
                      │ SDIO
┌─────────────────────▼───────────────────────────┐
│             ESP32-C61/C5 (Slave)                 │
│    network_adapter firmware (esp_hosted slave)   │
│    ┌──────────────────────────────────────┐      │
│    │        Wi-Fi Station / SoftAP        │      │
│    └──────────────────────────────────────┘      │
└──────────────────────────────────────────────────┘
```

**Key design decisions:**

- **Dual-chip WiFi via esp-hosted**: The ESP32-P4 lacks an integrated radio, so an ESP32-C61 co-processor handles all WiFi traffic over SDIO. The host sees a standard `esp_wifi` / `esp_netif` stack — the transport is transparent above the driver layer.
- **RGB frame buffer in PSRAM**: The frame buffer lives in external PSRAM. A bounce buffer in internal SRAM (30 lines × 800 px) decouples DMA bursts to keep bandwidth stable.
- **LVGL v9 + esp_lvgl_adapter**: The adapter bridges LVGL's flush callback to the ESP-IDF RGB panel driver, handling rotation, tear-avoidance (double/triple buffering), and PPA offload transparently.

---

## Features

### Display and UI

| Feature | Description |
|---------|-------------|
| **LVGL 9.4** | Full LVGL v9 with PSRAM allocation, RGB565 swapped color format |
| **Dual UI mode** | Switch between `lv_demo_benchmark` (performance profiling) and **esp-brookesia** phone-style demo via Kconfig |
| **Rotation** | Hardware rotation: 0, 90, 180, 270 degrees selectable in menuconfig |
| **Tear avoidance** | Double or triple frame buffer; PPA hardware blending when enabled |
| **Brightness** | 0–100 percent PWM backlight via LEDC |

### Connectivity

| Feature | Description |
|---------|-------------|
| **WiFi (esp-hosted)** | ESP32-C61 slave over SDIO — full TCP/IP stack, transparent to application code |
| **SoftAP provisioning** | Zero-input WiFi setup via SoftAP + HTTP captive portal |
| **NVS credential store** | WiFi credentials persisted in NVS; auto-reconnect on boot |
| **SNTP time sync** | Multi-server NTP with fallback pool (Aliyun, Tencent, NTS, pool.ntp.org) |
| **HTTP connectivity probe** | Runtime network health check via `connectivitycheck.gstatic.com` |

### Storage

| Feature | Description |
|---------|-------------|
| **SD card** | SDMMC 4-bit High Speed, FAT filesystem, hotplug detection via CD pin |
| **LittleFS** | Internal flash resource partition (`res`, 1 MB) for assets |
| **NVS** | Non-volatile storage for WiFi credentials and runtime config |

### System

| Feature | Description |
|---------|-------------|
| **Dual OTA** | Two application slots (ota_0 / ota_1, 5 MB each) for over-the-air updates |
| **Crash dump** | Core dump to flash partition (256 KB); export script included |
| **Debug terminal** | Interactive UART shell: memory stats (`m`), task list (`t`), WiFi erase (`e`), HTTP probe (`k`), SNTP sync (`l`) |
| **USB CDC** | TinyUSB composite device exposing a serial console |
| **Heap monitoring** | Internal DRAM, PSRAM, and DMA-capable heap stats at runtime |

---

## Project Structure

```
zx4d30ce40s-v13/
├── main/                          # Application entry point
│   ├── main.c                     # app_main(): hw init -> LVGL -> UI -> network -> terminal
│   ├── CMakeLists.txt             # Component registration
│   ├── Kconfig.projbuild          # UI, SD, display options in menuconfig
│   ├── idf_component.yml          # Managed dependencies (lvgl, esp_hosted, etc.)
│   ├── network/                   # WiFi provision + SNTP + HTTP probe
│   │   ├── qmsd_network.c
│   │   └── qmsd_network.h
│   └── brookesia/                 # esp-brookesia phone UI source (optional)
├── components/                    # Local (non-managed) components
│   ├── custom_board/              # Board pin definitions (custom_board.h)
│   ├── debug_terminal/            # UART/CDC command-line shell
│   ├── esp_lcd_touch_cst3240/     # CST3240 I2C touch driver
│   ├── hw_init/                   # LCD RGB init + touch init + backlight
│   │   ├── lcd/lcd_init_rgb.c     # ESP32-P4 RGB parallel panel setup
│   │   ├── lcd/lcd_backlight.c    # LEDC PWM backlight control
│   │   ├── input/touch_init.c     # Touch controller init + rotation
│   │   └── hw_init.h              # Public API (hw_lcd_init, hw_touch_init)
│   ├── qmsd_utils/                # Heap/task debug helpers
│   ├── sdcard_custom/             # SD card init + hotplug monitor
│   ├── storage_nvs/               # NVS read/write wrappers
│   └── tusb/                      # TinyUSB composite (CDC)
├── components_ext/                # External components (legacy path)
│   ├── i2c_bus/                   # I2C bus abstraction
│   └── qmsd_network/              # SoftAP / BluFi provisioning + WiFi stack
├── managed_components/            # IDF Component Manager dependencies
├── scripts/
│   └── read_coredump_from_flash.sh # Export core dump from flash to ELF analysis
├── doc/
│   └── slave_c61_20260706.bin     # Pre-built ESP32-C61 slave firmware
├── partitions.csv                 # Partition layout (nvs, ota_0/1, res, coredump)
├── sdkconfig.defaults             # Default Kconfig for ESP32-P4
├── sdkconfig.defaults.esp32p4     # P4-specific defaults (MIPI DSI, PSRAM, etc.)
├── CMakeLists.txt                 # Root project definition + SOFT_VERSION
├── dependencies.lock              # Component Manager lock file
└── README.md                      # This file
```

---

## Prerequisites

### Required Software

| Tool | Version | Notes |
|------|---------|-------|
| **ESP-IDF** | `v6.0.1` (tag) | Use the exact tag, not `master` or `v6.0.1-dev` |
| **Python** | 3.8+ | Included with IDF toolchain |
| **CMake** | >= 3.16 | Included with IDF toolchain |
| **Ninja** | latest | Included with IDF toolchain |

### Install ESP-IDF v6.0.1

```bash
git clone -b v6.0.1 --recursive https://github.com/espressif/esp-idf.git
cd esp-idf
./install.sh esp32p4
. ./export.sh
```

> On Windows (PowerShell): use `install.ps1 esp32p4` and `export.ps1`.

### Activate the Environment

Source the IDF environment before every session (or add it to your shell profile):

```bash
. $IDF_PATH/export.sh
```

---

## Quick Start

```bash
# 1. Navigate to the project
cd /path/to/ZX4D30CE40S-V13

# 2. Set the target chip (merges sdkconfig.defaults.esp32p4)
idf.py set-target esp32p4

# 3. Build
idf.py build

# 4. Flash and monitor
idf.py -p /dev/ttyACM0 flash monitor

# On Windows:
# idf.py -p COM7 flash monitor
```

On first boot with no saved WiFi credentials, the device starts a **SoftAP provisioning** hotspot named `QM-<MAC>`. Connect to it and follow the captive portal to configure your WiFi network, or use the debug terminal to interact with the device.

---

## Configuration

Run `idf.py menuconfig` to explore all options. Key settings follow.

### LCD and Display

All in **Example Configuration**:

- **Display rotation**: `CONFIG_EXAMPLE_DISPLAY_ROTATION_0/90/180/270`
- **Default brightness**: `CONFIG_CUSTOM_BOARD_LCD_DEFAULT_BRIGHTNESS` (0–100 percent)

The RGB timing parameters are hardcoded in `components/hw_init/lcd/lcd_init_rgb.c`:

```c
#define HW_LCD_PIXEL_CLOCK_HZ   (25 * 1000 * 1000)
#define HW_LCD_H_RES            800
#define HW_LCD_V_RES            480
#define HW_LCD_HSYNC            4
#define HW_LCD_HBP              8
#define HW_LCD_HFP              8
#define HW_LCD_VSYNC            4
#define HW_LCD_VBP              8
#define HW_LCD_VFP              8
```

### Slave Chip Type Configuration
```bash
(Top) → Component config → Wi-Fi Remote → Enable Wi-Fi Remote component → choose slave target
```

### User Interface

lv_demo_benchmark LVGL performance benchmark (default) 

### LVGL Filesystem Support

If using `LV_USE_FS_FATFS`, add `fatfs` to LVGL's private requirements. Edit **line ~70** of:

```
managed_components/lvgl__lvgl/env_support/cmake/esp.cmake
```

Change:
```cmake
PRIV_REQUIRES ${IDF_COMPONENTS}
```
to:
```cmake
PRIV_REQUIRES ${IDF_COMPONENTS} fatfs
```

### SD Card

| Setting | Default | Description |
|---------|---------|-------------|
| Bus width | 4-bit | `EXAMPLE_SDMMC_BUS_WIDTH_4` |
| Speed | High Speed (50 MHz) | `EXAMPLE_SDMMC_SPEED_HS` |
| Hotplug detect | Enabled | `EXAMPLE_SD_CD_ENABLE=y`, GPIO 17 |
| On-chip LDO | Enabled | `EXAMPLE_SD_PWR_CTRL_LDO_INTERNAL_IO=y`, LDO channel 4 |

### WiFi and Networking

The WiFi stack runs on the **ESP32-C61 co-processor** via esp-hosted SDIO transport:

- **Host-side**: `esp_hosted_init()` is called early in `app_main()`. The SDMMC host is shared between the esp-hosted transport and the SD card filesystem.
- **Slave-side**: Flash the pre-built `doc/slave_c61_20260706.bin` at offset `0x0` on the ESP32-C61.

**Provisioning flow** (on P4): SoftAP captive portal — the user connects to `QM-<MAC_ID>`, enters WiFi credentials via a web page, and the device switches to STA mode. Credentials are stored in NVS.

**Network task configuration**:
- Task core affinity: `CONFIG_ESP_HOSTED_TASK_CORE_AFFINITY=1` (by default)
- Stack size: 4 KB
- Priority: 5

---

## Partition Table

```
# Name       Type    SubType   Offset    Size      Flags
nvs          data    nvs       0xA000    0x6000
otadata      data    ota                 0x2000
phy_init     data    phy                0x1000
res          data    littlefs            1M         (assets / resources)
ota_0        app     ota_0               5M         (active application)
ota_1        app     ota_1               5M         (update slot)
coredump     data    coredump            256K       (crash dump storage)
```

The dual OTA layout supports over-the-air firmware updates with rollback capability.

---

## Co-Processor (Slave) Firmware

The ESP32-C61 slave runs a dedicated `network_adapter` firmware (esp-hosted slave role) that handles all WiFi operations. The host (ESP32-P4) communicates with it over SDIO.

### Flashing the Slave

The pre-built binary is at `doc/slave_c61_20260706.bin`. Flash it at offset `0x0`:

**Using esptool (command line):**
```bash
esptool -p COM7 -b 115200 --no-stub load-ram doc/slave_c61_20260706.bin
```

**Using Flash Download Tool (GUI — recommended for beginners):**
Download from [Espressif Flash Download Tool](https://docs.espressif.com/projects/esp-test-tools/zh_CN/latest/esp32/production_stage/tools/flash_download_tool.html), select the binary, set offset to `0x0`, and program.

> The slave firmware and host esp-hosted stack are version-locked. Rebuild both sides when updating the esp-hosted component.

---

## Debug Terminal

An interactive shell is available over UART (also exposed as USB CDC). Connect at 115200 baud and type single-character commands:

| Key | Command | Description |
|-----|---------|-------------|
| `m` | Memory | Print internal DRAM, PSRAM, and DMA-capable heap stats |
| `t` | Tasks | List all FreeRTOS tasks with stack usage |
| `e` | Erase WiFi | Clear stored WiFi credentials from NVS and reboot |
| `k` | HTTP Probe | Trigger a connectivity check to `connectivitycheck.gstatic.com` |
| `l` | SNTP Sync | Force an NTP time synchronization |

The terminal runs in its own FreeRTOS task (stack: 12 KB, priority: 3).

---

## Crash Analysis

When the firmware crashes, a core dump is written to the `coredump` flash partition (if `CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH=y`).

### Export the Dump

```bash
./scripts/read_coredump_from_flash.sh /dev/ttyACM0 coredump_raw.bin
```

### Analyze with espcoredump

```bash
python "$IDF_PATH/components/espcoredump/espcoredump.py" \
    info_corefile -t raw -c coredump_raw.bin \
    build/lcd_layer_blending.elf
```

---

## Dependencies

Managed by the **IDF Component Manager** (`main/idf_component.yml`). Key dependencies (see `dependencies.lock` for exact versions):

| Component | Version | Purpose |
|-----------|---------|---------|
| `lvgl/lvgl` | 9.4.0 | Graphics library |
| `espressif/esp_lvgl_adapter` | 0.4.3 | LVGL <-> ESP-IDF display bridge |
| `espressif/esp_hosted` | — | SDIO-based WiFi co-processor transport |
| `espressif/esp_brookesia` | 0.6.0-beta2 | Phone home-screen UI demo |
| `espressif/esp_tinyusb` | 1.7.6 | USB stack (CDC) |
| `espressif/esp_wifi_remote` | 1.5.1 | WiFi remote control for esp-hosted |
| `espressif/esp_lcd_touch` | 1.2.1 | Touch controller abstraction |
| `joltwallet/littlefs` | 1.20.4 | LittleFS for ESP-IDF |
| `espressif/esp_serial_slave_link` | 1.1.2 | SDIO slave link transport |

A total of **44 managed components** are pulled on first build.

---

## Troubleshooting

### Build fails after switching UI mode

```bash
idf.py fullclean
idf.py build
```

### "dependencies.lock is out of date"

```bash
rm dependencies.lock
idf.py reconfigure
idf.py build
```

### White / black screen after flash

1. Verify `sdkconfig.defaults.esp32p4` is merged (`CONFIG_IDF_TARGET="esp32p4"`, PSRAM settings).
2. Check the `LV_MEM_SIZE` setting — demos with Brookesia need >= 128 KB.
3. Ensure D0 and D12 are pulled high — the hardware PCB handles this, but verify with a multimeter.
4. Backlight GPIO (16) should output PWM. The init sequence sets brightness to the configured default.

### WiFi not connecting

1. The ESP32-C61 slave must be flashed with the correct firmware (`doc/slave_c61_20260706.bin`).
2. Check `WIFI_EN_PIN` (GPIO 28) is driven high by `esp_hosted`.
3. Verify SDIO pins are not in conflict with the SD card slot (they share the host, but use different GPIO sets — the transport uses dedicated SDIO slot 2 pins, not the SDMMC peripheral pins).
4. Use terminal command `e` to erase credentials and re-provision.

### LVGL font issues

Some UI demos require `CONFIG_LV_FONT_MONTSERRAT_18=y` (enabled by default in `sdkconfig.defaults`). Enable additional font sizes in menuconfig if needed.

### Interrupt watchdog timeout near network probe

This is a known issue when `CONFIG_ESP_HOSTED_SDIO_GPIO_RESET_SLAVE` is set to `-1` (no hardware reset line). Without a physical reset, the esp-hosted transport cannot recover from SDIO link instability. Set the reset GPIO to a valid pin connected to the slave's EN line.

---

## License

The main application code is licensed under **Apache 2.0** (SPDX headers in source files). Third-party components pulled by the IDF Component Manager carry their own licenses — refer to each component's `LICENSE` file.

---

*Built with [ESP-IDF](https://github.com/espressif/esp-idf), [LVGL](https://lvgl.io/), and [esp-brookesia](https://github.com/espressif/esp-brookesia).*
