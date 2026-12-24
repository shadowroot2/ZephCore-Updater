idf_component_register(
    SRCS "main.c" "fw_pkg.c" "fw_store.c" "net.c" "tg.c" "ble.c" "wifi_ota.c" "led.c" "cfg.c" "portal.c" "dl.c" "release.c" "nodes.c" "web.c" "lib.c" "ai.c" "jrn.c" "batch.c" "outbox.c"
    INCLUDE_DIRS "."
    EMBED_TXTFILES "portal.html" "web.html" "../README.md"
    REQUIRES bt nvs_flash esp_wifi esp_netif esp_event esp_http_client
             mbedtls app_update esp_partition esp_timer
             esp_http_server esp_driver_gpio lwip)
