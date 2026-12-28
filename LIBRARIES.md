# Библиотеки светомузыки ESP32 OLED

Скетч версии 2.0.0. Пути на рабочем компьютере взяты из локальных репозиториев и настроек Arduino IDE 2 (`C:\Users\sava\.arduinoIDE\arduino-cli.yaml`).

- `D:\GitHub\<имя>\src` — исходники в локальном репозитории каждой библиотеки.
- `D:\arduino_Sketch\libraries\<имя>\src` — установленная копия Arduino IDE. В папке `libraries` находятся и другие библиотеки, которые скетч не использует.

| Имя папки | Версия в Arduino | Назначение | Сравнение исходников |
|---|---|---|---|
| SavaOLED_ESP32 | 1.1.1 | OLED 128×64, I²C, текст и шрифты | Код совпадает. В Arduino есть дополнительные файлы редактора шрифтов |
| SavaGFX_OLED | 0.1.0 | Эквалайзер на OLED, зависит от SavaOLED_ESP32 | В репозитории подготовлена 0.2.0 с equalizer8() |
| SavaLED_ESP32 | 2.1.1 | Лента, эффекты, передача через RMT | Различаются комментарии и пробелы |
| SavaButton | 2.0.1 | Кнопки «−», OK и «+» | Совпадают |
| SavaTime | 1.0.3 | Таймеры меню, индикации и эффектов | Совпадают |
| SavaTrig | 1.0.1 | Обнаружение фронтов сигналов | Совпадают |

Исходники SavaGFX_OLED в Arduino совпали с коммитом `d57e7a7` на GitHub. Он уже содержит эквалайзер. Для проверки локальной версии добавьте к команде сборки `--library D:\GitHub\SavaGFX_OLED`.

Шрифты `SF_Font_P8.h` и `SF_Font_x2_P16.h` лежат в `SavaOLED_ESP32/src/Fonts`.

## Платформа

Установлен Arduino-ESP32 3.3.12 в `C:\Users\sava\AppData\Local\Arduino15\packages\esp32`. В имени проекта есть `core_2`, поэтому при переносе ориентируйтесь на проверенную версию пакета плат.

Пакет предоставляет EEPROM, ESP-DSP (`esp_dsp.h`, FFT), ESP Timer, FreeRTOS и драйверы I²C и RMT. Заголовки `math.h` и `memory` входят в стандартные библиотеки C/C++. Отдельно устанавливать эти зависимости через менеджер библиотек не требуется.

Контрольная сборка из корня проекта прошла с Arduino CLI 1.3.1 и профилем ESP32 Dev Module. Физическая плата не проверялась.

```powershell
arduino-cli compile --config-file "$HOME/.arduinoIDE/arduino-cli.yaml" --fqbn esp32:esp32:esp32 .
```

Если CLI отсутствует в PATH, укажите полный путь к arduino-cli.exe. На этом компьютере для проверки использован `C:\Users\sava\AppData\Local\Programs\open-plc-editor\resources\bin\arduino-cli.exe`.
