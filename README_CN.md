# ZX4D30CE40S-V13 — ESP32-P4 智能显示固件

[English](./README.md)

[![ESP-IDF](https://img.shields.io/badge/ESP--IDF-v6.0-blue)](https://github.com/espressif/esp-idf)
[![LVGL](https://img.shields.io/badge/LVGL-9.4-green)](https://lvgl.io/)
[![License](https://img.shields.io/badge/License-Apache%202.0-orange)](LICENSE)
[![Firmware Version](https://img.shields.io/badge/version-v0.0.1-lightgrey)](CMakeLists.txt)

基于 **ESP-IDF v6.0.1**、面向 **ESP32-P4** 的 ZX4D30CE40S-V13 智能显示模组固件。集成了 5 寸 800×480 RGB 液晶屏、LVGL 9.4 UI 框架、esp-hosted 双芯片 WiFi 方案，以及 SD 卡、LittleFS、OTA 升级、调试终端等完整外设生态。

> CMake 工程名：`lcd_layer_blending` · 固件版本：`v0.0.1`

---

## 目录

- [硬件概览](#硬件概览)
- [系统架构](#系统架构)
- [功能特性](#功能特性)
- [工程结构](#工程结构)
- [环境要求](#环境要求)
- [快速开始](#快速开始)
- [配置说明](#配置说明)
  - [LCD 显示](#lcd-显示)
  - [用户界面](#用户界面)
  - [SD 卡](#sd-卡)
  - [WiFi 与网络](#wifi-与网络)
- [分区表](#分区表)
- [协处理器（从机）固件](#协处理器从机固件)
- [调试终端](#调试终端)
- [崩溃分析](#崩溃分析)
- [依赖组件](#依赖组件)
- [问题排查](#问题排查)
- [许可声明](#许可声明)

---

## 硬件概览

| 组件 | 详情 |
|------|------|
| **主控芯片** | 乐鑫 ESP32-P4 |
| **显示屏** | 5.0 寸 TFT-LCD，800 × 480 像素 |
| **接口** | RGB 565 并口（16-bit），25 MHz 像素时钟 |
| **色深** | 16-bit（RGB 5-6-5） |
| **触摸** | 电容式，I²C 接口（CST3240 或兼容） |
| **无线协处理器** | ESP32-C61，通过 SDIO 连接（esp-hosted） |
| **存储** | Micro-SD 卡（SDMMC 4-bit 高速）、LittleFS 闪存分区 |
| **背光** | PWM 调光（GPIO 16，LEDC） |
| **USB** | TinyUSB CDC 串口 |

### RGB 数据总线布局

RGB 接口使用 **D1–D11 和 D13–D17** 共 16 根数据线。D0 和 D12 未引出至液晶模组，外部上拉至高电平，使控制器看到标准的 5-6-5 位排列：

```
R4..R0 : D5..D1     （红色 5 位）
G5..G0 : D11..D6    （绿色 6 位）
B4..B0 : D17..D13   （蓝色 5 位）
```

### 引脚映射

完整引脚定义见 [`components/custom_board/include/custom_board.h`](components/custom_board/include/custom_board.h)。

**RGB 时序信号**

| 信号 | GPIO |
|------|------|
| PCLK  | 49   |
| VSYNC | 46   |
| HSYNC | 47   |
| DE    | 45   |

**触摸（I²C）**

| 信号 | GPIO |
|------|------|
| SDA   | 14   |
| SCL   | 15   |
| INT   | 0    |
| RST   | 1    |

**SD 卡（SDMMC 4-bit）**

| 信号   | GPIO |
|--------|------|
| CLK    | 43   |
| CMD    | 44   |
| D0     | 39   |
| D1     | 40   |
| D2     | 41   |
| D3     | 42   |
| CD/DET | 17   |
| PWR EN | 18   |

**背光** GPIO 16 · **WiFi 使能** GPIO 28

---

## 系统架构

```
┌──────────────────────────────────────────────────┐
│                  ESP32-P4（主控）                  │
│                                                  │
│  ┌──────────┐  ┌──────────┐  ┌───────────────┐  │
│  │  LVGL 9  │  │ Brookesia│  │ lv_demo_bench │  │
│  │   渲染   │  │   手机   │  │     mark      │  │
│  └────┬─────┘  └────┬─────┘  └───────┬───────┘  │
│       │             │                │          │
│  ┌────▼─────────────▼────────────────▼───────┐  │
│  │          esp_lvgl_adapter                 │  │
│  │    （帧缓冲在 PSRAM + bounce buffer）      │  │
│  └──────────────────┬───────────────────────┘  │
│                     │ RGB 565 并口（16-bit）   │
│  ┌──────────────────▼───────────────────────┐  │
│  │      5.0 寸 TFT-LCD  800×480            │  │
│  └──────────────────────────────────────────┘  │
│                                                  │
│  ┌──────────┐  ┌─────────┐  ┌───────────────┐  │
│  │  SD 卡   │  │ LittleFS│  │   调试终端    │  │
│  │  (FAT)   │  │  (res)  │  │  (UART/CDC)  │  │
│  └──────────┘  └─────────┘  └───────────────┘  │
│                                                  │
│  ┌──────────────────────────────────────────┐   │
│  │    esp_hosted（SDIO 主机传输层）           │   │
│  └──────────────────┬───────────────────────┘   │
└─────────────────────┼───────────────────────────┘
                      │ SDIO
┌─────────────────────▼───────────────────────────┐
│              ESP32-C61/C5（从机）                 │
│     network_adapter 固件（esp_hosted 从机侧）     │
│    ┌──────────────────────────────────────┐      │
│    │         Wi-Fi Station / SoftAP       │      │
│    └──────────────────────────────────────┘      │
└──────────────────────────────────────────────────┘
```

**核心设计决策：**

- **双芯片 WiFi（esp-hosted）**：ESP32-P4 无内置射频，通过 SDIO 连接 ESP32-C61 协处理器处理所有 WiFi 通信。主控侧看到的仍是标准 `esp_wifi` / `esp_netif` 协议栈——传输层在驱动层以下对应用透明。
- **RGB 帧缓冲放在 PSRAM**：帧缓冲分配在外部 PSRAM 中，内部 SRAM 中的 bounce buffer（30 行 × 800 像素）解耦 DMA 突发，保障带宽稳定。
- **LVGL v9 + esp_lvgl_adapter**：适配层将 LVGL 的 flush 回调桥接到 ESP-IDF RGB 面板驱动，透明处理旋转、撕裂避免（双/三缓冲）和 PPA 硬件加速。

---

## 功能特性

### 显示与 UI

| 功能 | 说明 |
|------|------|
| **LVGL 9.4** | 完整 LVGL v9，PSRAM 分配，RGB565 SWAPPED 颜色格式 |
| **双 UI 模式** | 通过 Kconfig 在 `lv_demo_benchmark`（性能跑分）和 **esp-brookesia**（手机桌面演示）之间切换 |
| **屏幕旋转** | 硬件旋转：0°、90°、180°、270°，menuconfig 中可选 |
| **撕裂避免** | 双缓冲或三缓冲；可选 PPA 硬件混合 |
| **亮度调节** | 0–100% PWM 背光，LEDC 控制 |

### 网络连接

| 功能 | 说明 |
|------|------|
| **WiFi（esp-hosted）** | ESP32-C61 从机通过 SDIO 提供完整 TCP/IP 协议栈，应用层无感知 |
| **SoftAP 配网** | 设备创建 `QM-<MAC>` 热点，用户连入后通过网页配置 WiFi |
| **NVS 凭据存储** | WiFi 凭据持久化存储于 NVS，开机自动重连 |
| **SNTP 时间同步** | 多服务器 NTP 带故障转移（阿里云、腾讯云、国家授时中心、pool.ntp.org） |
| **HTTP 连通性探测** | 运行时通过 `connectivitycheck.gstatic.com` 检测网络健康状态 |

### 存储

| 功能 | 说明 |
|------|------|
| **SD 卡** | SDMMC 4-bit 高速模式，FAT 文件系统，CD 引脚热插拔检测 |
| **LittleFS** | 内部闪存资源分区（`res`，1 MB），用于存储素材 |
| **NVS** | 非易失性存储，用于 WiFi 凭据和运行时配置 |

### 系统功能

| 功能 | 说明 |
|------|------|
| **双 OTA** | 两个应用分区（ota_0 / ota_1，各 5 MB），支持空中升级及回滚 |
| **崩溃转储** | Core dump 写入 Flash 分区（256 KB），附带导出脚本 |
| **调试终端** | 交互式串口命令行：内存统计（`m`）、任务列表（`t`）、清除 WiFi（`e`）、HTTP 探测（`k`）、SNTP 同步（`l`） |
| **USB CDC** | TinyUSB 复合设备，暴露串口控制台 |
| **堆内存监控** | 运行时查看内部 DRAM、PSRAM 及 DMA 可用堆状态 |

---

## 工程结构

```
zx4d30ce08s-v13/
├── main/                          # 应用入口
│   ├── main.c                     # app_main()：硬件初始化 → LVGL → UI → 网络 → 终端
│   ├── CMakeLists.txt             # 组件注册
│   ├── Kconfig.projbuild          # UI / SD / 显示选项（menuconfig 可见）
│   ├── idf_component.yml          # 托管依赖声明（lvgl、esp_hosted 等）
│   ├── network/                   # WiFi 配网 + SNTP + HTTP 探测
│   │   ├── qmsd_network.c
│   │   └── qmsd_network.h
│   └── brookesia/                 # esp-brookesia 手机 UI 源码（可选）
├── components/                    # 本地（非托管）组件
│   ├── custom_board/              # 板级引脚定义（custom_board.h）
│   ├── debug_terminal/            # UART/CDC 命令行 Shell
│   ├── esp_lcd_touch_cst3240/     # CST3240 I²C 触摸驱动
│   ├── hw_init/                   # LCD RGB 初始化 + 触摸 + 背光
│   │   ├── lcd/lcd_init_rgb.c     # ESP32-P4 RGB 并口面板配置
│   │   ├── lcd/lcd_backlight.c    # LEDC PWM 背光控制
│   │   ├── input/touch_init.c     # 触摸控制器初始化 + 旋转适配
│   │   └── hw_init.h              # 公开 API（hw_lcd_init、hw_touch_init）
│   ├── qmsd_utils/                # 堆内存 / 任务调试辅助
│   ├── sdcard_custom/             # SD 卡初始化 + 热插拔监控
│   ├── storage_nvs/               # NVS 读写封装
│   └── tusb/                      # TinyUSB 复合设备（CDC）
├── components_ext/                # 外部组件（兼容路径）
│   ├── i2c_bus/                   # I²C 总线抽象
│   └── qmsd_network/              # SoftAP / BluFi 配网 + WiFi 协议栈
├── managed_components/            # IDF 组件管理器拉取的依赖
├── scripts/
│   └── read_coredump_from_flash.sh # 从 Flash 导出 core dump 并解析
├── doc/
│   └── slave_c61_20260706.bin     # 预编译的 ESP32-C61 从机固件
├── partitions.csv                 # 分区布局（nvs、ota_0/1、res、coredump）
├── sdkconfig.defaults             # ESP32-P4 默认 Kconfig
├── sdkconfig.defaults.esp32p4     # P4 专属默认配置（MIPI DSI、PSRAM 等）
├── CMakeLists.txt                 # 根工程定义 + SOFT_VERSION 宏
├── dependencies.lock              # 组件管理器锁定文件
├── README.md                      # 英文版文档
└── README_zh.md                   # 中文版文档（本文件）
```

---

## 环境要求

### 所需软件

| 工具 | 版本 | 备注 |
|------|------|------|
| **ESP-IDF** | `v6.0.1`（tag） | 必须使用精确 tag，勿用 `master` 或 `v6.0.1-dev` |
| **Python** | 3.8+ | IDF 工具链自带 |
| **CMake** | ≥ 3.16 | IDF 工具链自带 |
| **Ninja** | 最新 | IDF 工具链自带 |

### 安装 ESP-IDF v6.0.1

```bash
git clone -b v6.0.1 --recursive https://github.com/espressif/esp-idf.git
cd esp-idf
./install.sh esp32p4
. ./export.sh
```

> Windows（PowerShell）：使用 `install.ps1 esp32p4` 和 `export.ps1`。

### 激活环境

每次打开终端后需先 source（也可加入 shell 配置文件）：

```bash
. $IDF_PATH/export.sh
```

---

## 快速开始

```bash
# 1. 进入工程目录
cd /path/to/ZX4D30CE40S-V13

# 2. 设置目标芯片（会自动合并 sdkconfig.defaults.esp32p4）
idf.py set-target esp32p4

# 3. 编译
idf.py build

# 4. 烧录并监视
idf.py -p /dev/ttyACM0 flash monitor

# Windows 下：
# idf.py -p COM7 flash monitor
```

首次启动时若未保存 WiFi 凭据，设备会创建 **SoftAP 配网热点** `QM-<MAC>`。连接该热点后通过网页配置 WiFi，也可通过调试终端交互。

---

## 配置说明

运行 `idf.py menuconfig` 浏览所有选项。关键配置如下。

### LCD 显示

在 **Example Configuration** 中：

- **屏幕旋转**：`CONFIG_EXAMPLE_DISPLAY_ROTATION_0/90/180/270`
- **默认亮度**：`CONFIG_CUSTOM_BOARD_LCD_DEFAULT_BRIGHTNESS`（0–100%）

RGB 时序参数硬编码于 `components/hw_init/lcd/lcd_init_rgb.c`：

```c
#define HW_LCD_PIXEL_CLOCK_HZ   (25 * 1000 * 1000)  // 像素时钟 25 MHz
#define HW_LCD_H_RES            800                   // 水平分辨率
#define HW_LCD_V_RES            480                   // 垂直分辨率
#define HW_LCD_HSYNC            4                     // 水平同步脉宽
#define HW_LCD_HBP              8                     // 水平后肩
#define HW_LCD_HFP              8                     // 水平前肩
#define HW_LCD_VSYNC            4                     // 垂直同步脉宽
#define HW_LCD_VBP              8                     // 垂直后肩
#define HW_LCD_VFP              8                     // 垂直前肩
```

### 用户界面

lv_demo_benchmark LVGL 性能跑分（默认）

### LVGL 文件系统支持

如需使用 `LV_USE_FS_FATFS`，请在 LVGL 的私有依赖中添加 `fatfs`。编辑文件：

```
managed_components/lvgl__lvgl/env_support/cmake/esp.cmake
```

约第 70 行，将：
```cmake
PRIV_REQUIRES ${IDF_COMPONENTS}
```
改为：
```cmake
PRIV_REQUIRES ${IDF_COMPONENTS} fatfs
```

### SD 卡

| 设置项 | 默认值 | 说明 |
|--------|--------|------|
| 总线宽度 | 4-bit | `EXAMPLE_SDMMC_BUS_WIDTH_4` |
| 速度 | 高速（50 MHz） | `EXAMPLE_SDMMC_SPEED_HS` |
| 热插拔检测 | 已启用 | `EXAMPLE_SD_CD_ENABLE=y`，GPIO 17 |
| 片上 LDO | 已启用 | `EXAMPLE_SD_PWR_CTRL_LDO_INTERNAL_IO=y`，LDO 通道 4 |

### WiFi 与网络

WiFi 协议栈运行在 **ESP32-C61 协处理器**上，通过 esp-hosted SDIO 传输层与主控通信：

- **主控侧**：`esp_hosted_init()` 在 `app_main()` 中尽早调用。SDMMC 主机由 esp-hosted 传输层和 SD 卡文件系统共享。
- **从机侧**：将预编译的 `doc/slave_c61_20260706.bin` 烧录到 ESP32-C61 的 `0x0` 偏移地址。

**配网流程**（P4 侧）：SoftAP 模式——设备创建 `QM-<MAC_ID>` 热点，用户通过网页输入 WiFi 凭据，设备切换为 STA 模式连接路由器。凭据存入 NVS。

**网络任务配置**：
- 任务核心亲和性：`CONFIG_ESP_HOSTED_TASK_CORE_AFFINITY=1`（默认）
- 栈大小：4 KB
- 优先级：5

---

## 分区表

```
# 名称      类型   子类型   偏移      大小      说明
nvs          data    nvs       0xA000    0x6000    非易失性存储
otadata      data    ota                 0x2000    OTA 数据
phy_init     data    phy                0x1000    PHY 初始化
res          data    littlefs            1M        资源 / 素材
ota_0        app     ota_0               5M        当前应用
ota_1        app     ota_1               5M        更新槽位
coredump     data    coredump            256K      崩溃转储
```

双 OTA 布局支持空中固件升级及回滚。

---

## 协处理器（从机）固件

ESP32-C61 从机运行专用的 `network_adapter` 固件（esp-hosted 从机角色），处理所有 WiFi 操作。主控（ESP32-P4）通过 SDIO 与其通信。

### 烧录从机固件

预编译固件位于 `doc/slave_c61_20260706.bin`，偏移地址为 `0x0`：

**使用 esptool（命令行）：**
```bash
esptool -p COM7 -b 115200 --no-stub load-ram doc/slave_c61_20260706.bin
```

**使用 Flash Download Tool（GUI 工具，推荐新手使用）：**
从 [乐鑫 Flash 下载工具](https://docs.espressif.com/projects/esp-test-tools/zh_CN/latest/esp32/production_stage/tools/flash_download_tool.html) 下载，选择固件文件，偏移设为 `0x0`，点击烧录。

> 从机固件与主机 esp-hosted 协议栈版本需匹配。更新 esp-hosted 组件时，请同步重新编译两侧固件。

---

## 调试终端

通过 UART（也可通过 USB CDC 访问）提供交互式命令行。波特率 115200，支持以下单字符命令：

| 按键 | 命令 | 说明 |
|------|------|------|
| `m` | 内存 | 打印内部 DRAM、PSRAM 及 DMA 可用堆统计 |
| `t` | 任务 | 列出所有 FreeRTOS 任务及其栈使用情况 |
| `e` | 清除 WiFi | 擦除 NVS 中的 WiFi 凭据并重启 |
| `k` | HTTP 探测 | 触发对 `connectivitycheck.gstatic.com` 的连通性检测 |
| `l` | SNTP 同步 | 强制执行 NTP 时间同步 |

调试终端运行在独立的 FreeRTOS 任务中（栈：12 KB，优先级：3）。

---

## 崩溃分析

固件崩溃时，core dump 会写入 `coredump` Flash 分区（需启用 `CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH=y`）。

### 导出 Dump

```bash
./scripts/read_coredump_from_flash.sh /dev/ttyACM0 coredump_raw.bin
```

### 用 espcoredump 解析

```bash
python "$IDF_PATH/components/espcoredump/espcoredump.py" \
    info_corefile -t raw -c coredump_raw.bin \
    build/lcd_layer_blending.elf
```

---

## 依赖组件

通过 **IDF 组件管理器**（`main/idf_component.yml`）管理。关键依赖如下（精确版本见 `dependencies.lock`）：

| 组件 | 版本 | 用途 |
|------|------|------|
| `lvgl/lvgl` | 9.4.0 | 图形库 |
| `espressif/esp_lvgl_adapter` | 0.4.3 | LVGL ↔ ESP-IDF 显示桥接 |
| `espressif/esp_hosted` | — | 基于 SDIO 的 WiFi 协处理器传输层 |
| `espressif/esp_brookesia` | 0.6.0-beta2 | 手机桌面风格 UI 演示 |
| `espressif/esp_tinyusb` | 1.7.6 | USB 协议栈（CDC） |
| `espressif/esp_wifi_remote` | 1.5.1 | esp-hosted WiFi 远程控制 |
| `espressif/esp_lcd_touch` | 1.2.1 | 触摸控制器抽象层 |
| `joltwallet/littlefs` | 1.20.4 | ESP-IDF 版 LittleFS |
| `espressif/esp_serial_slave_link` | 1.1.2 | SDIO 从机链路传输 |

首次编译共拉取 **44 个托管组件**。

---

## 问题排查

### 切换 UI 模式后编译失败

```bash
idf.py fullclean
idf.py build
```

### "dependencies.lock is out of date" 错误

```bash
rm dependencies.lock
idf.py reconfigure
idf.py build
```

### 烧录后白屏 / 黑屏

1. 确认 `sdkconfig.defaults.esp32p4` 已合并（`CONFIG_IDF_TARGET="esp32p4"`、PSRAM 设置等）。
2. 检查 `LV_MEM_SIZE`——Brookesia 等大型演示需要 ≥ 128 KB。
3. 确保 D0 和 D12 外部上拉为高电平——PCB 硬件已处理，但可用万用表确认。
4. 背光 GPIO（16）应输出 PWM。初始化序列会将亮度设为配置的默认值。

### WiFi 无法连接

1. ESP32-C61 从机必须已烧录正确的固件（`doc/slave_c61_20260706.bin`）。
2. 检查 `WIFI_EN_PIN`（GPIO 28）是否被 `esp_hosted` 拉高。
3. 确认 SDIO 引脚与 SD 卡槽不冲突（两者共享 SDMMC 主机但使用不同 GPIO 组——传输层用专用 SDIO slot 2 引脚）。
4. 使用调试终端命令 `e` 清除凭据后重新配网。

### LVGL 字体问题

部分 UI 演示需要 `CONFIG_LV_FONT_MONTSERRAT_18=y`（`sdkconfig.defaults` 中已默认启用）。如需更多字号，在 menuconfig 中手动启用。

### 网络探测时触发中断看门狗超时

这是已知问题：当 `CONFIG_ESP_HOSTED_SDIO_GPIO_RESET_SLAVE` 设为 `-1`（无硬件复位线）时，esp-hosted 传输层无法在 SDIO 链路不稳定时恢复。将复位 GPIO 设为连接到从机 EN 引脚的有效引脚即可解决。

---

## 许可声明

主应用程序代码基于 **Apache 2.0** 许可（源文件头部含 SPDX 标识）。IDF 组件管理器拉取的第三方组件遵循各自的许可证——请参阅各组件的 `LICENSE` 文件。

---

*基于 [ESP-IDF](https://github.com/espressif/esp-idf)、[LVGL](https://lvgl.io/) 和 [esp-brookesia](https://github.com/espressif/esp-brookesia) 构建。*
