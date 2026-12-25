idf_component_register(SRCS "esp_monos.c"
                    INCLUDE_DIRS "."
                    REQUIRES spi_flash esp_wifi esp_event esp_netif nvs_flash esp_pm esp_partition app_update esp_http_server lwip esp_timer)