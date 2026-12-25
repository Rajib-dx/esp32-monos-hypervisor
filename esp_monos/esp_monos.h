#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Start ESP-MonOS (NVS Wi-Fi + UDP/USB Auto-Failover Telemetry + HTTP OTA Server).
 *        No Wi-Fi credentials needed in code; provision via GUI or 'WIFICFG <ssid> <pass>'.
 */
void esp_monos_start(void);

/**
 * @brief Bind live C variables to the GUI Watchpoint table for real-time inspection & tuning.
 */
void esp_monos_watch_int(const char *name, volatile int32_t *ptr, bool writable);
void esp_monos_watch_float(const char *name, volatile float *ptr, bool writable);

/**
 * @brief Emit a log line to the active transport (Wi-Fi UDP if connected, else USB UART0).
 */
void esp_monos_log(const char *level, const char *fmt, ...);

#ifdef __cplusplus
}
#endif