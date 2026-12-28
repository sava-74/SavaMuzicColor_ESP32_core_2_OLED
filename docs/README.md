# Arduino-ESP32 для светомузыки

[Диагностика FFT на 6–10 кГц и настройка полос](FFT-ESP32.md) · [История версий и эксперименты с DMA](FFT-DMA.md)

Основная среда проекта — Arduino IDE 2.x, пакет плат 3.3.12, ESP32 Dev Module (`esp32:esp32:esp32`). Модуль ESP32-WROOM-32D относится к классическому ESP32. Для поиска по справке в VS Code открывайте файлы нужного столбца. Файлы RST читаются как текст.

| Материал | 3.3.12 | 4.0.0 |
|---|---|---|
| Выпуск Espressif | [Тег 3.3.12](https://github.com/espressif/arduino-esp32/releases/tag/3.3.12) | [Тег 4.0.0](https://github.com/espressif/arduino-esp32/releases/tag/4.0.0) |
| Оглавление | [Справка](vendor/arduino-esp32-3.3.12/docs/en/index.rst) | [Справка](vendor/arduino-esp32-4.0.0/docs/en/index.rst) |
| Изменения API | [2.x → 3.0](vendor/arduino-esp32-3.3.12/docs/en/migration_guides/2.x_to_3.0.rst) | [3.x → 4.0](vendor/arduino-esp32-4.0.0/docs/en/migration_guides/3.x_to_4.0.rst) |
| АЦП | [Описание](vendor/arduino-esp32-3.3.12/docs/en/api/adc.rst) · [Реализация](vendor/arduino-esp32-3.3.12/cores/esp32/esp32-hal-adc.c) | [Описание](vendor/arduino-esp32-4.0.0/docs/en/api/adc.rst) · [Реализация](vendor/arduino-esp32-4.0.0/cores/esp32/esp32-hal-adc.c) |
| Таймер выборки | [esp_timer.h](vendor/esp32-libs-3.3.12/include/esp_timer/include/esp_timer.h) | [esp_timer.h](vendor/esp32-libs-4.0.0/include/esp_timer/include/esp_timer.h) |
| OLED | [i2c_master.h](vendor/esp32-libs-3.3.12/include/esp_driver_i2c/include/driver/i2c_master.h) | [i2c_master.h](vendor/esp32-libs-4.0.0/include/esp_driver_i2c/include/driver/i2c_master.h) |
| Лента | [rmt_tx.h](vendor/esp32-libs-3.3.12/include/esp_driver_rmt/include/driver/rmt_tx.h) | [rmt_tx.h](vendor/esp32-libs-4.0.0/include/esp_driver_rmt/include/driver/rmt_tx.h) |
| Компоненты | [ESP-IDF 5.5.5, ESP-DSP 1.8.2](vendor/esp32-libs-3.3.12/versions.txt) | [ESP-IDF 6.1.1, ESP-DSP 1.8.2](vendor/esp32-libs-4.0.0/versions.txt) |

## Как восстановить справку после клонирования

Из корня проекта запустите `python docs/fetch_reference.py` (Python 3.10+). Скрипт проверяет идентификаторы коммитов в ZIP официальных тегов и извлекает документацию, исходники ядра, библиотеки, примеры и лицензию. Каталог `vendor` хранится локально и исключён из Git. В VS Code для поиска внутри него отключите фильтрацию по .gitignore.

Папки `esp32-libs-<версия>` содержат отдельные заголовки из пакета плат. Для них скопируйте из `Arduino15/packages/esp32/tools/esp32-libs/<версия>/` файлы `versions.txt`, `sdkconfig` и подкаталоги `include/{esp_timer,esp_adc,esp_driver_i2c,esp_driver_rmt,espressif__esp-dsp,freertos}` с сохранением структуры. Эти файлы не входят в ZIP исходников Arduino. Справочные копии не добавляйте в пути компилятора.

## Контрольная сборка скетча 2f42598

Arduino CLI 1.3.1, стандартный профиль ESP32 Dev Module. Обе сборки прошли без изменений скетча. Использованы одни и те же шесть установленных библиотек из [реестра](../LIBRARIES.md), включая SavaGFX_OLED 0.1.0. EEPROM взята из соответствующего ядра. На плату сборки не загружались.

| Arduino-ESP32 | Комплект esp-x32 | Flash, байт | Глобальные переменные, байт |
|---|---|---:|---:|
| 3.3.12 | 2601 | 356 140 | 30 408 |
| 4.0.0 | 2512 | 374 331 | 30 908 |

Для повторной проверки используйте команду из реестра с отдельным файлом настроек Arduino CLI и каталогом сборки для каждого ядра. Включите `--verbose` и проверьте пути компилятора, платформы и библиотек. Сочетание ядра 4.0.0 и компилятора 2601 от 3.3.12 в предварительной проверке дало ошибки флагов `-fzero-init-padding-bits=all` и `-fno-malloc-dce`. Штатная связка 4.0.0 и 2512 этих ошибок не даёт.

## Что проверить на устройстве

1. Сравнить на одной плате чтение настроек EEPROM, работу трёх кнопок и OLED по I²C на 1,2 МГц. Проверить запуск, меню и выход из него.
2. Измерить интервалы внутри блока на GPIO39 и паузы между блоками при работающих дисплее и ленте. Запрос `1000000 / 24400` даёт 40 мкс. В обоих проверенных пакетах ESP32 таймер автоматически повышает этот период до 50 мкс. Плановая частота вызовов 20 кГц, шаг 78,125 Гц при 256 точках. Подробности и способ проверки см. в [диагностике FFT](FFT-ESP32.md).
3. Сравнить реакцию полос на одинаковый тестовый сигнал, переход в тишину и возврат из неё. Проверить передачу RMT на длинной ленте и отсутствие перезапусков.

Для будущего эксперимента со сбором звука рассмотрите `adc_continuous_read` из `esp_adc/adc_continuous.h`. Для FFT нужна последовательность отсчётов. Arduino-функция `analogContinuousRead` на классическом ESP32 возвращает среднее по каждому входу за блок. Её нельзя напрямую подставить вместо массива из 256 выборок. Непрерывный режим доступен уже в 3.3.12.
