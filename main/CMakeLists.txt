if(NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/secrets.h")
    message(FATAL_ERROR "Нет main/secrets.h: скопируй main/secrets.example.h и заполни")
endif()
idf_component_register(
    SRCS "main.c" "fw_pkg.c" "fw_store.c" "net.c" "tg.c" "ble.c" "wifi_ota.c" "led.c"
    INCLUDE_DIRS "."
    REQUIRES bt nvs_flash esp_wifi esp_netif esp_event esp_http_client
             mbedtls app_update esp_partition esp_timer)
