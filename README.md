# ZephCore Updater

ESP32-S3-N16R8, который питается от USB роутера, принимает прошивку в Telegram и заливает её
в узел ZephCore, стоящий в той же квартире.

| Узел | Файл | Как |
|---|---|---|
| nRF52 (любая роль) | `…-OTA-….zip` | BLE DFU загрузчика OTAFIX |
| ESP32-репитер | `…-update.bin` | WiFi-точка `ZephCore-OTA` |
| ESP32-компаньон | - | пока не поддерживается (нужна BLE-привязка) |

Узлам на nRF52 нужен загрузчик [OTAFIX](https://github.com/oltaco/Adafruit_nRF52_Bootloader_OTAFIX/releases/latest)
(для ThinkNode M8 - из [релиза ShadoW](https://github.com/shadowroot2/ZephCore/releases/tag/shadow-v20261222.1)),
строго для своей платы.

## Установка
1. Создать отдельного бота у @BotFather и отправить ему `/start`.
2. Заполнить `main/secrets.h` (образец - `main/secrets.example.h`).
3. Подключить S3 по USB:
   ```sh
   . ~/.espressif/tools/activate_idf_v6.0.1.sh
   idf.py flash monitor
   ```

## Работа
1. Прислать боту файл и дождаться «Файл проверен».
2. Отправить узлу `start ota` по удалённому CLI.
3. `/scan`, выбрать узел, подтвердить.

`/name 2 Репитер балкон` подписывает узел из последнего поиска (по MAC).
«Вернуть без прошивки» выводит nRF52 из DFU на старую прошивку, если заливка не начиналась.
Сам обновлятор обновляется файлом `build/zephcore-updater.bin`, присланным боту.

## Светодиод
| Цвет | Что происходит |
|---|---|
| жёлтый мигает | нет WiFi или Telegram |
| зелёный, вспышка раз в 3 с | на связи, ждёт команд |
| голубой плавно | скачивает файл |
| синий плавно | ищет узлы |
| фиолетовый мигает | заливает, не выключать |
| зелёный 10 с / красный 10 с | успех / ошибка |

## Тест разбора пакетов
```sh
cc -Wall -Wextra -I main test/fw_pkg_test.c main/fw_pkg.c -o test/fw_pkg_test
test/fw_pkg_test ../ZephCore/firmware/*OTA*.zip
```
