idf_component_register(
    SRCS "main.c" "fw_pkg.c" "fw_store.c" "net.c" "tg.c" "ble.c" "wifi_ota.c" "led.c" "cfg.c" "portal.c" "dl.c" "release.c" "nodes.c" "web.c" "lib.c" "arch.c" "intake.c" "ai.c" "jrn.c" "batch.c" "outbox.c" "chat.c" "display.c" "ui.c" "ui_text.c" "menu.c" "qrcodegen.c" "sound.c"
    INCLUDE_DIRS "."
    EMBED_TXTFILES "portal.html" "web.html" "../README.md"
    REQUIRES bt nvs_flash esp_wifi esp_netif esp_event esp_http_client
             mbedtls app_update esp_partition esp_timer
             esp_http_server esp_driver_gpio lwip
             esp_lcd esp_driver_spi esp_driver_i2c esp_driver_i2s esp_driver_ledc)
if(CONFIG_ZU_BOARD_STICKS3)
    # Имя своей прошивки: чужую не предлагать и не ставить
    target_compile_definitions(${COMPONENT_LIB} PRIVATE FW_SELF_NAME="zephcore-updater-sticks3")
endif()
