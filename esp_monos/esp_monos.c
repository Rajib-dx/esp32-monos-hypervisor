#include "esp_monos.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include <fcntl.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_mac.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_clk_tree.h"
#include "esp_pm.h"
#include "esp_partition.h"
#include "esp_ota_ops.h"
#include "esp_http_server.h"
#include "lwip/sockets.h"
#include "soc/dport_reg.h"
#include "soc/gpio_reg.h"
#include "soc/rtc_cntl_reg.h"
#include "xtensa/core-macros.h"

#define MONOS_UDP_PORT 9000
#define MONOS_OTA_PORT 8080
#define MAX_WATCH_VARS 8

extern uint8_t temprature_sens_read(void);

typedef enum { WATCH_INT, WATCH_FLOAT } watch_type_t;

typedef struct {
    char name[20];
    watch_type_t type;
    void *ptr;
    bool writable;
    bool active;
} watch_entry_t;

static watch_entry_t watch_table[MAX_WATCH_VARS];
static int udp_sock = -1;
static struct sockaddr_in host_addr;
static bool host_known = false;
static volatile bool wifi_connected = false;
static bool wifi_initialized = false;
static char device_ip_str[20] = "0.0.0.0";
static char saved_ssid[33] = {0};
static char saved_pass[65] = {0};

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data);

// Unified Dual-Transport Router: Priority 1 = Wi-Fi UDP, Priority 2 = Native USB stdout
static void transport_send(const char *msg) {
    if (wifi_connected && udp_sock >= 0) {
        size_t len = strlen(msg);
        if (host_known) {
            sendto(udp_sock, msg, len, 0, (struct sockaddr *)&host_addr, sizeof(host_addr));
        } else {
            struct sockaddr_in bcast = {
                .sin_family = AF_INET,
                .sin_port = htons(MONOS_UDP_PORT),
                .sin_addr.s_addr = htonl(INADDR_BROADCAST)
            };
            sendto(udp_sock, msg, len, 0, (struct sockaddr *)&bcast, sizeof(bcast));
        }
    } else {
        printf("%s", msg);
        fflush(stdout);
    }
}

void esp_monos_log(const char *level, const char *fmt, ...) {
    char msg_buf[256];
    va_list args;
    va_start(args, fmt);
    vsnprintf(msg_buf, sizeof(msg_buf), fmt, args);
    va_end(args);

    char pkt[340];
    snprintf(pkt, sizeof(pkt), "{\"type\":\"LOG\",\"level\":\"%s\",\"msg\":\"%s\"}\n", level, msg_buf);
    transport_send(pkt);
}

void esp_monos_watch_int(const char *name, volatile int32_t *ptr, bool writable) {
    for (int i = 0; i < MAX_WATCH_VARS; i++) {
        if (!watch_table[i].active) {
            strncpy(watch_table[i].name, name, 19);
            watch_table[i].name[19] = '\0';
            watch_table[i].type = WATCH_INT;
            watch_table[i].ptr = (void *)ptr;
            watch_table[i].writable = writable;
            watch_table[i].active = true;
            return;
        }
    }
}

void esp_monos_watch_float(const char *name, volatile float *ptr, bool writable) {
    for (int i = 0; i < MAX_WATCH_VARS; i++) {
        if (!watch_table[i].active) {
            strncpy(watch_table[i].name, name, 19);
            watch_table[i].name[19] = '\0';
            watch_table[i].type = WATCH_FLOAT;
            watch_table[i].ptr = (void *)ptr;
            watch_table[i].writable = writable;
            watch_table[i].active = true;
            return;
        }
    }
}

static bool load_wifi_nvs(void) {
    nvs_handle_t h;
    if (nvs_open("monos_cfg", NVS_READONLY, &h) != ESP_OK) return false;
    size_t s_len = sizeof(saved_ssid);
    size_t p_len = sizeof(saved_pass);
    esp_err_t e1 = nvs_get_str(h, "ssid", saved_ssid, &s_len);
    esp_err_t e2 = nvs_get_str(h, "pass", saved_pass, &p_len);
    nvs_close(h);
    return (e1 == ESP_OK && e2 == ESP_OK && strlen(saved_ssid) > 0);
}

static void save_wifi_nvs(const char *ssid, const char *pass) {
    nvs_handle_t h;
    if (nvs_open("monos_cfg", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, "ssid", ssid);
        nvs_set_str(h, "pass", pass);
        nvs_commit(h);
        nvs_close(h);
    }
}

static void start_wifi_sta(void) {
    if (!wifi_initialized) {
        esp_netif_init();
        esp_event_loop_create_default();
        esp_netif_create_default_wifi_sta();

        wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
        esp_wifi_init(&cfg);
        esp_wifi_set_ps(WIFI_PS_NONE);

        esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL);
        esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL);
        esp_wifi_set_mode(WIFI_MODE_STA);
        wifi_initialized = true;
    }

    wifi_config_t wifi_config = {0};
    strncpy((char *)wifi_config.sta.ssid, saved_ssid, sizeof(wifi_config.sta.ssid) - 1);
    strncpy((char *)wifi_config.sta.password, saved_pass, sizeof(wifi_config.sta.password) - 1);
    esp_wifi_disconnect();
    esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    esp_wifi_start();
    esp_wifi_connect();
}

static void send_static_info(void) {
    esp_chip_info_t chip_info;
    esp_chip_info(&chip_info);
    uint32_t flash_size = 0;
    esp_flash_get_size(NULL, &flash_size);
    uint8_t base_mac[6];
    esp_efuse_mac_get_default(base_mac);

    const esp_partition_t *running = esp_ota_get_running_partition();
    uint32_t boot_count = REG_READ(RTC_CNTL_STORE0_REG);

    char buf[512];
    snprintf(buf, sizeof(buf),
             "{\"type\":\"STATIC\",\"rev\":%d,\"cores\":%d,\"flash_mb\":%lu,"
             "\"mac\":\"%02X:%02X:%02X:%02X:%02X:%02X\",\"ip\":\"%s\",\"link\":\"%s\","
             "\"slot\":\"%s\",\"boots\":%lu,\"reset\":%d}\n",
             chip_info.revision, chip_info.cores, flash_size / (1024 * 1024),
             base_mac[0], base_mac[1], base_mac[2], base_mac[3], base_mac[4], base_mac[5],
             device_ip_str, wifi_connected ? "WIFI" : "USB",
             running ? running->label : "unknown", boot_count, esp_reset_reason());
    transport_send(buf);
}

static void send_partition_table(void) {
    char buf[1024];
    int pos = snprintf(buf, sizeof(buf), "{\"type\":\"PARTS\",\"items\":[");
    esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, NULL);
    bool first = true;
    while (it != NULL && pos < (int)sizeof(buf) - 128) {
        const esp_partition_t *p = esp_partition_get(it);
        pos += snprintf(buf + pos, sizeof(buf) - pos,
                        "%s{\"label\":\"%s\",\"type\":%d,\"subtype\":%d,\"addr\":\"0x%06lX\",\"size\":%lu}",
                        first ? "" : ",", p->label, p->type, p->subtype, p->address, p->size);
        first = false;
        it = esp_partition_next(it);
    }
    if (it) esp_partition_iterator_release(it);
    pos += snprintf(buf + pos, sizeof(buf) - pos, "]}\n");
    transport_send(buf);
}

static esp_err_t ota_post_handler(httpd_req_t *req) {
    const esp_partition_t *update_part = esp_ota_get_next_update_partition(NULL);
    if (!update_part) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No OTA partition found");
        return ESP_FAIL;
    }

    esp_monos_log("WARN", "OTA Flashing %d bytes -> [%s]...", req->content_len, update_part->label);

    esp_ota_handle_t ota_handle = 0;
    if (esp_ota_begin(update_part, OTA_WITH_SEQUENTIAL_WRITES, &ota_handle) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "esp_ota_begin failed");
        return ESP_FAIL;
    }

    char *rx_buf = malloc(4096);
    if (!rx_buf) {
        esp_ota_abort(ota_handle);
        return ESP_ERR_NO_MEM;
    }

    int remaining = req->content_len;
    while (remaining > 0) {
        int to_read = remaining > 4096 ? 4096 : remaining;
        int recv_len = httpd_req_recv(req, rx_buf, to_read);
        if (recv_len <= 0) {
            if (recv_len == HTTPD_SOCK_ERR_TIMEOUT) continue;
            free(rx_buf);
            esp_ota_abort(ota_handle);
            esp_monos_log("ERR", "OTA stream interrupted");
            return ESP_FAIL;
        }
        if (esp_ota_write(ota_handle, rx_buf, recv_len) != ESP_OK) {
            free(rx_buf);
            esp_ota_abort(ota_handle);
            esp_monos_log("ERR", "OTA flash write error");
            return ESP_FAIL;
        }
        remaining -= recv_len;
    }
    free(rx_buf);

    if (esp_ota_end(ota_handle) != ESP_OK || esp_ota_set_boot_partition(update_part) != ESP_OK) {
        esp_monos_log("ERR", "OTA image verification failed");
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OTA verification failed");
        return ESP_FAIL;
    }

    esp_monos_log("OK", "OTA Verified! Rebooting into [%s]...", update_part->label);
    httpd_resp_sendstr(req, "OTA_OK");
    vTaskDelay(pdMS_TO_TICKS(400));
    esp_restart();
    return ESP_OK;
}

static void start_ota_server(void) {
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = MONOS_OTA_PORT;
    config.stack_size = 6144;
    httpd_handle_t server = NULL;
    if (httpd_start(&server, &config) == ESP_OK) {
        httpd_uri_t ota_uri = { .uri = "/ota", .method = HTTP_POST, .handler = ota_post_handler };
        httpd_register_uri_handler(server, &ota_uri);
    }
}

static void process_command(char *cmd) {
    char *end = cmd + strlen(cmd) - 1;
    while (end >= cmd && (*end == '\r' || *end == '\n' || *end == ' ')) *end-- = '\0';
    if (strlen(cmd) == 0) return;

    char resp[384];
    if (strcmp(cmd, "HELLO") == 0 || strcmp(cmd, "INFO") == 0) {
        send_static_info();
        send_partition_table();
    } else if (strncmp(cmd, "WIFICFG ", 8) == 0) {
        char *sp = strchr(cmd + 8, ' ');
        if (sp) {
            *sp = '\0';
            const char *new_ssid = cmd + 8;
            const char *new_pass = sp + 1;
            strncpy(saved_ssid, new_ssid, sizeof(saved_ssid) - 1);
            strncpy(saved_pass, new_pass, sizeof(saved_pass) - 1);
            save_wifi_nvs(new_ssid, new_pass);
            esp_monos_log("OK", "Saved Wi-Fi [%s] to NVS! Connecting...", new_ssid);
            start_wifi_sta();
        } else {
            esp_monos_log("ERR", "Usage: WIFICFG <SSID> <PASSWORD>");
        }
    } else if (strncmp(cmd, "PEEK ", 5) == 0) {
        uint32_t addr = (uint32_t)strtoul(cmd + 5, NULL, 16);
        if ((addr & 0x3) == 0 && addr >= 0x3FF00000 && addr <= 0x3FFFFFFF) {
            snprintf(resp, sizeof(resp), "{\"type\":\"PEEK\",\"addr\":\"0x%08lX\",\"val\":\"0x%08lX\"}\n", addr, REG_READ(addr));
            transport_send(resp);
        }
    } else if (strncmp(cmd, "POKE ", 5) == 0) {
        char *next_tok = NULL;
        uint32_t addr = (uint32_t)strtoul(cmd + 5, &next_tok, 16);
        if (next_tok && *next_tok == ' ') {
            uint32_t val = (uint32_t)strtoul(next_tok + 1, NULL, 16);
            if ((addr & 0x3) == 0 && addr >= 0x3FF44000 && addr <= 0x3FF7FFFF) {
                REG_WRITE(addr, val);
                snprintf(resp, sizeof(resp), "{\"type\":\"POKE\",\"addr\":\"0x%08lX\",\"val\":\"0x%08lX\"}\n", addr, REG_READ(addr));
                transport_send(resp);
            }
        }
    } else if (strncmp(cmd, "SETVAR ", 7) == 0) {
        char *space = strchr(cmd + 7, ' ');
        if (space) {
            *space = '\0';
            const char *vname = cmd + 7;
            const char *vval = space + 1;
            for (int i = 0; i < MAX_WATCH_VARS; i++) {
                if (watch_table[i].active && watch_table[i].writable && strcmp(watch_table[i].name, vname) == 0) {
                    if (watch_table[i].type == WATCH_INT) {
                        *(volatile int32_t *)watch_table[i].ptr = (int32_t)atoi(vval);
                    } else {
                        *(volatile float *)watch_table[i].ptr = (float)atof(vval);
                    }
                    esp_monos_log("OK", "Tuned %s -> %s", vname, vval);
                    break;
                }
            }
        }
    } else if (strncmp(cmd, "CLK ", 4) == 0) {
        int mhz = atoi(cmd + 4);
        if (mhz == 80 || mhz == 160 || mhz == 240) {
            esp_pm_config_t pm_cfg = { .max_freq_mhz = mhz, .min_freq_mhz = mhz, .light_sleep_enable = false };
            esp_pm_configure(&pm_cfg);
            esp_monos_log("OK", "PLL clock target -> %d MHz", mhz);
        }
    } else if (strcmp(cmd, "REBOOT") == 0) {
        esp_monos_log("WARN", "Warm rebooting SoC...");
        vTaskDelay(pdMS_TO_TICKS(100));
        esp_restart();
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data) {
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (strlen(saved_ssid) > 0) esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_connected = false;
        strcpy(device_ip_str, "0.0.0.0");
        if (strlen(saved_ssid) > 0) esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)data;
        snprintf(device_ip_str, sizeof(device_ip_str), IPSTR, IP2STR(&event->ip_info.ip));
        wifi_connected = true;
        send_static_info();
        send_partition_table();
    }
}

static void monos_daemon_task(void *pvParameters) {
    int stdin_flags = fcntl(STDIN_FILENO, F_GETFL, 0);
    fcntl(STDIN_FILENO, F_SETFL, stdin_flags | O_NONBLOCK);

    uint32_t boot_count = REG_READ(RTC_CNTL_STORE0_REG) + 1;
    REG_WRITE(RTC_CNTL_STORE0_REG, boot_count);

    bool net_services_started = false;

    vTaskDelay(pdMS_TO_TICKS(200));
    send_static_info();
    send_partition_table();

    TaskStatus_t task_array[20];
    uint32_t total_runtime = 0;
    static char tx_buf[2048];
    char udp_rx[256];
    char usb_line[256];
    int usb_idx = 0;

    while (1) {
        if (wifi_connected && !net_services_started) {
            udp_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
            if (udp_sock >= 0) {
                int broadcast = 1;
                setsockopt(udp_sock, SOL_SOCKET, SO_BROADCAST, &broadcast, sizeof(broadcast));

                struct sockaddr_in bind_addr = {
                    .sin_family = AF_INET,
                    .sin_port = htons(MONOS_UDP_PORT),
                    .sin_addr.s_addr = htonl(INADDR_ANY)
                };
                bind(udp_sock, (struct sockaddr *)&bind_addr, sizeof(bind_addr));
                int flags = fcntl(udp_sock, F_GETFL, 0);
                fcntl(udp_sock, F_SETFL, flags | O_NONBLOCK);
            }
            start_ota_server();
            net_services_started = true;
        }

        if (udp_sock >= 0) {
            struct sockaddr_in source_addr;
            socklen_t socklen = sizeof(source_addr);
            int ulen = recvfrom(udp_sock, udp_rx, sizeof(udp_rx) - 1, 0, (struct sockaddr *)&source_addr, &socklen);
            if (ulen > 0) {
                udp_rx[ulen] = '\0';
                host_addr = source_addr;
                host_addr.sin_port = htons(MONOS_UDP_PORT);
                host_known = true;
                process_command(udp_rx);
            }
        }

        char ch;
        while (read(STDIN_FILENO, &ch, 1) == 1) {
            if (ch == '\n' || ch == '\r') {
                if (usb_idx > 0) {
                    usb_line[usb_idx] = '\0';
                    process_command(usb_line);
                    usb_idx = 0;
                }
            } else if (usb_idx < (int)sizeof(usb_line) - 1) {
                usb_line[usb_idx++] = ch;
            }
        }

        uint32_t cpu_freq_hz = 0;
        esp_clk_tree_src_get_freq_hz(SOC_MOD_CLK_CPU, ESP_CLK_TREE_SRC_FREQ_PRECISION_CACHED, &cpu_freq_hz);
        uint32_t ccount = xthal_get_ccount();
        uint32_t dport_perip_clk = DPORT_REG_READ(DPORT_PERIP_CLK_EN_REG);

        size_t free_dram = heap_caps_get_free_size(MALLOC_CAP_8BIT);
        size_t largest_dram = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
        size_t free_iram = heap_caps_get_free_size(MALLOC_CAP_EXEC);

        uint32_t gpio_in = REG_READ(GPIO_IN_REG);
        uint32_t gpio_out = REG_READ(GPIO_OUT_REG);
        uint32_t gpio_en = REG_READ(GPIO_ENABLE_REG);

        UBaseType_t task_count = uxTaskGetSystemState(task_array, 20, &total_runtime);

        int pos = snprintf(tx_buf, sizeof(tx_buf),
            "{\"type\":\"TELEM\",\"link\":\"%s\",\"ip\":\"%s\",\"up_ms\":%lld,\"cpu_mhz\":%lu,\"ccount\":%lu,"
            "\"perip_clk\":\"0x%08lX\",\"dram_free\":%u,\"dram_max\":%u,\"iram_free\":%u,"
            "\"gpio_in\":\"0x%08lX\",\"gpio_out\":\"0x%08lX\",\"gpio_en\":\"0x%08lX\","
            "\"temp_raw\":%u,\"watch\":[",
            wifi_connected ? "WIFI" : "USB", device_ip_str,
            esp_timer_get_time() / 1000, cpu_freq_hz / 1000000, ccount,
            dport_perip_clk, free_dram, largest_dram, free_iram,
            gpio_in, gpio_out, gpio_en, temprature_sens_read());

        bool first_w = true;
        for (int i = 0; i < MAX_WATCH_VARS; i++) {
            if (watch_table[i].active) {
                if (watch_table[i].type == WATCH_INT) {
                    pos += snprintf(tx_buf + pos, sizeof(tx_buf) - pos, "%s{\"n\":\"%s\",\"v\":\"%ld\",\"w\":%d}",
                                    first_w ? "" : ",", watch_table[i].name, *(volatile int32_t *)watch_table[i].ptr, watch_table[i].writable);
                } else {
                    pos += snprintf(tx_buf + pos, sizeof(tx_buf) - pos, "%s{\"n\":\"%s\",\"v\":\"%.2f\",\"w\":%d}",
                                    first_w ? "" : ",", watch_table[i].name, *(volatile float *)watch_table[i].ptr, watch_table[i].writable);
                }
                first_w = false;
            }
        }

        pos += snprintf(tx_buf + pos, sizeof(tx_buf) - pos, "],\"tasks\":[");
        for (UBaseType_t i = 0; i < task_count && pos < (int)sizeof(tx_buf) - 128; i++) {
            float cpu_pct = (total_runtime > 0) ? (100.0f * task_array[i].ulRunTimeCounter / total_runtime) : 0.0f;
            BaseType_t raw_core = xTaskGetCoreID(task_array[i].xHandle);
            int core_id = (raw_core == tskNO_AFFINITY) ? -1 : (int)raw_core;

            char clean_name[20] = {0};
            const char *src_name = task_array[i].pcTaskName ? task_array[i].pcTaskName : "unknown";
            int k = 0;
            for (int j = 0; src_name[j] != '\0' && k < 18; j++) {
                char ch_n = src_name[j];
                if (ch_n >= 32 && ch_n <= 126 && ch_n != '"' && ch_n != '\\') clean_name[k++] = ch_n;
            }
            pos += snprintf(tx_buf + pos, sizeof(tx_buf) - pos,
                "{\"n\":\"%s\",\"c\":%d,\"p\":%u,\"hwm\":%lu,\"cpu\":%.1f}%s",
                clean_name, core_id, task_array[i].uxCurrentPriority,
                task_array[i].usStackHighWaterMark, cpu_pct,
                (i < task_count - 1) ? "," : "");
        }
        pos += snprintf(tx_buf + pos, sizeof(tx_buf) - pos, "]}\n");
        transport_send(tx_buf);

        vTaskDelay(pdMS_TO_TICKS(180));
    }
}

void esp_monos_start(void) {
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    xTaskCreatePinnedToCore(monos_daemon_task, "monos_hypervisor", 6144, NULL, 3, NULL, 1);

    if (load_wifi_nvs()) {
        start_wifi_sta();
    }
}