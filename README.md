```markdown
# ESP-MonOS: Hybrid Wi-Fi/USB Monitoring OS & Wireless OTA Framework for ESP32

**ESP-MonOS** (*Monitoring Operating System*) is a lightweight, drop-in remote telemetry, live variable tuning, register inspection, and wireless Over-The-Air (OTA) firmware update framework built on **ESP-IDF 6.0.1** and paired with a native **Python Tkinter** desktop dashboard.

Rather than replacing FreeRTOS, ESP-MonOS runs as a non-intrusive hypervisor daemon on **Core 1** alongside your real-time application tasks on **Core 0**—eliminating recompiles for parameter tuning and removing USB cable bottlenecks during testing.

---

## Key Features

* **Automatic Dual-Transport Failover (Wi-Fi UDP + USB-UART):**
  * Streams live JSON telemetry over **Wi-Fi UDP (`port 9000`)** when connected to an Access Point.
  * Automatically fails over to **USB-UART (`115200` baud)** via non-blocking VFS console I/O whenever Wi-Fi is unavailable—so local boot diagnostics never stall.
* **Zero-Code NVS Wi-Fi Provisioning:**
  * Store or update 2.4 GHz Wi-Fi credentials directly from the desktop dashboard into Non-Volatile Storage (`monos_cfg` namespace) without hardcoding SSIDs or passwords in source files.
* **Wireless HTTP OTA Flashing (`POST /ota`):**
  * Uses a custom 4 MB dual-slot partition table (`ota_0` and `ota_1`) to stream compiled `.bin` firmware images wirelessly over HTTP (`port 8080`), verify image integrity, switch boot partitions, and warm-reboot into the updated slot.
* **Live C Variable Watchpoints (`SETVAR`):**
  * Bind `volatile int32_t` or `volatile float` firmware variables to the dashboard for real-time inspection and on-the-fly modification without halting execution.
* **Direct Silicon & Peripheral Register Access (`PEEK` / `POKE` & GPIO Matrix):**
  * Read and write 32-bit memory-mapped hardware registers (`0x3FF00000`–`0x3FF7FFFF`) with alignment and boundary guards.
  * Interactive 32-pin **GPIO Matrix** visualizing real physical pin states (`GPIO_IN_REG`), output enables (`GPIO_ENABLE_REG`), and direct bit manipulation (`GPIO_OUT_REG`).
* **Real-Time RTOS, Clock & Memory Forensics:**
  * **FreeRTOS Dual-Core Scheduler:** Monitors every running task across Core 0 and Core 1, including priority, remaining stack high-water mark (bytes), and CPU utilization percentage.
  * **Clock & Power Scaling (`CLK`):** Dynamically switches Xtensa PLL CPU frequency (`80 MHz`, `160 MHz`, `240 MHz`), reads cycle counters (`CCOUNT`), tracks active peripheral clock gates (`DPORT_PERIP_CLK_EN_REG`), and monitors DRAM/IRAM heap fragmentation.

---

## System Architecture

```text
+-----------------------------------------------------------------------+
|                        ESP32 DevKit V1 (4MB)                          |
|                                                                       |
|  [User Application Tasks]            [ESP-MonOS Hypervisor Daemon]    |
|   └─ motor_pwm_task (Core 0)          └─ monos_hypervisor (Core 1)    |
|       └─ volatile watchpoints ──────►     ├─ FreeRTOS Task Stats      |
|                                           ├─ DPORT / GPIO Registers   |
|  [Custom 4MB Flash Layout]                ├─ NVS Wi-Fi Manager        |
|   ├─ nvs      (20 KB)                     └─ HTTP OTA Server (:8080)  |
|   ├─ otadata  (8 KB)                               │                  |
|   ├─ ota_0    (1472 KB)              ┌─────────────┴─────────────┐    |
|   ├─ ota_1    (1472 KB)              ▼                           ▼    |
|   └─ storage  (1024 KB)        [Wi-Fi UDP :9000]         [USB 115200] |
+--------------------------------------┼───────────────────────────┼----+
                                       │     (Auto-Failover)       │
                                       ▼                           ▼
+-----------------------------------------------------------------------+
|                Python Tkinter Hybrid Dashboard (Host)                 |
|  ├─ Live Watchpoint Tuner (SETVAR)    ├─ Dual-Core Task Table         |
|  ├─ Interactive 32-Pin GPIO Matrix    ├─ OTA Partition Map Viewer     |
|  ├─ Peripheral Clock Gate Decoder     ├─ Raw PEEK/POKE CLI Console    |
|  └─ One-Click Wireless OTA Flasher (.bin)                             |
+-----------------------------------------------------------------------+

```

---

## Repository Structure

```text
.
├── esp_monos/                     # Reusable ESP-IDF component (e.g., C:/esp_libs/esp_monos)
│   ├── CMakeLists.txt             # Component build dependencies (ESP-IDF 6.0.1)
│   ├── esp_monos.h                # Public C API (start, watchpoints, logging)
│   ├── esp_monos.c                # Core hypervisor daemon, dual-transport router, OTA server
│   └── partitions.csv             # Custom 4MB dual-slot OTA + 1MB storage partition map
├── src/
│   ├── CMakeLists.txt             # Application component registration
│   └── main.c                     # Example firmware (LEDC hardware PWM motor/LED driver)
├── CMakeLists.txt                 # Root CMake project file referencing EXTRA_COMPONENT_DIRS
├── platformio.ini                 # PlatformIO configuration (ESP-IDF framework, 115200 baud)
├── sdkconfig.defaults             # FreeRTOS runtime stats, power management & partition flags
├── esp_dashboard.py        # Host Python desktop dashboard
├── .gitignore
└── LICENSE                        # MIT License

```

---

## Hardware & Software Prerequisites

* **Hardware:** ESP32 DevKit V1 (4 MB Flash) + USB data cable
* **Firmware Toolchain:** [PlatformIO](https://platformio.org/) with **ESP-IDF 6.0.1**
* **Host Python Environment:** Python 3.9+ with `pyserial` and `tkinter`
```bash
pip install pyserial

```



---

## Quick Start Guide

### 1. Place the Reusable Component

Copy the `esp_monos/` folder to a shared library directory (e.g., `C:/esp_libs/esp_monos`), or update `EXTRA_COMPONENT_DIRS` in the root `CMakeLists.txt` to match your local path:

```cmake
cmake_minimum_required(VERSION 3.16.0)
set(EXTRA_COMPONENT_DIRS "src" "C:/esp_libs")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp_monos_demo)

```

### 2. Configure Serial Port & Flash Firmware

1. Update `upload_port` and `monitor_port` in `platformio.ini` to match your ESP32's COM port (e.g., `COM5` or `/dev/ttyUSB0`).
2. Delete any stale `sdkconfig.<env>` file on your first build so `sdkconfig.defaults` is applied cleanly.
3. Build and flash over USB:
```bash
pio run -t upload

```


*(Close any open serial monitor terminal so the COM port is free for the dashboard.)*

### 3. Launch the Desktop Hypervisor Dashboard

1. Update `USB_PORT` at the top of `esp_monos_hybrid_gui.py` if needed (default: `"COM5"`, `115200` baud).
2. Run the dashboard:
```bash
python esp_monos_hybrid_gui.py

```


3. The status bar switches to **`ACTIVE LINK: [USB]`** and streams live telemetry immediately.

### 4. Provision Wi-Fi & Test Wireless OTA

1. Enter your 2.4 GHz Wi-Fi **SSID** and **Password** in the **NVS Wi-Fi Provisioning** bar and click **Save to ESP32 NVS**.
2. Once connected, the dashboard automatically switches to **`ACTIVE LINK: [WIFI]`** and displays the ESP32's IP address.
3. Edit `src/main.c`, compile with `pio run`, and click **`FLASH OTA (.bin)`** in the dashboard to select `.pio/build/esp32dev/firmware.bin` and update the ESP32 wirelessly.

---

## Integrating ESP-MonOS into Your Own Firmware

Add three lines to any existing ESP-IDF project:

```c
#include "esp_monos.h"

volatile int32_t target_rpm = 1500;
volatile float pid_kp = 1.25f;

void app_main(void) {
    // 1. Start background hypervisor daemon on Core 1
    esp_monos_start();

    // 2. Expose live C variables to the dashboard (writable = true/false)
    esp_monos_watch_int("target_rpm", &target_rpm, true);
    esp_monos_watch_float("pid_kp", &pid_kp, true);

    // 3. Stream structured logs over active transport (Wi-Fi UDP or USB)
    esp_monos_log("INFO", "Motor controller initialized");
}

```

---

## Interactive CLI Commands (`HYBRID-OS >`)

Send direct commands from the bottom console bar over either Wi-Fi UDP or USB:

| Command | Description | Example |
| --- | --- | --- |
| `HELLO` | Request static chip info & flash partition table | `HELLO` |
| `WIFICFG <ssid> <pass>` | Save Wi-Fi credentials to NVS and connect | `WIFICFG MyLabWiFi secret123` |
| `SETVAR <name> <val>` | Modify a registered `R/W` C variable live | `SETVAR pwm_duty 750` |
| `CLK <80|160|240>` | Scale CPU PLL frequency dynamically (MHz) | `CLK 240` |
| `PEEK <hex_addr>` | Read a 32-bit peripheral register | `PEEK 0x3FF4403C` |
| `POKE <hex_addr> <val>` | Write a 32-bit value to a GPIO/peripheral register | `POKE 0x3FF44004 0x00000004` |
| `REBOOT` | Trigger a clean warm software reset | `REBOOT` |

---
```
