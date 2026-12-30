#pragma once

//****************************************************************************************
// --- ЯДРО 0. Дисплей, кнопки, меню и EEPROM ---
//****************************************************************************************
static Spectrum spectrum;
static AudioSettings audio; // Параметры звука для меню на ядре 0
static bool measuring;
static uint32_t revision;

//****************************************************************************************
// --- Выбор эффекта и режим настройки ---
//****************************************************************************************
enum MenuMode {
  MENU_MODE_EFFECT,                                           // Режим выбора эффекта (по умолчанию)
  MENU_MODE_SETTINGS                                          // Режим настроек (вход по длинному OK)
};
MenuMode currentMenuMode = MENU_MODE_EFFECT;                  // Текущий режим меню

//****************************************************************************************
// --- Пункты меню настроек ---
//****************************************************************************************
enum MenuItem {
  MENU_BRIGHTNESS,                                            // Яркость
  MENU_GAIN,                                           // Усиление
  MENU_BACKGROUND,                                            // Фон
  MENU_VIEW, MENU_RELEASE, MENU_GATE, MENU_LEARN
};
// После последнего пункта переходим к первому.
constexpr int MENU_COUNT = MENU_LEARN + 1;
MenuItem currentMenuItem = MENU_BRIGHTNESS;                   // Текущий пункт меню

static bool dirty;
// Для сравнения берём значения после загрузки или успешной записи.
static Settings savedSettings;
static AudioSettings savedAudio;
static bool snapshotValid;

//****************************************************************************************
// --- Запоминаем настройки для сравнения при выходе из меню ---
//****************************************************************************************
static void rememberSettings() {
  savedSettings = currentSettings;
  savedAudio = audio;
  snapshotValid = true;
}

//****************************************************************************************
// --- Функции меню и сохранения настроек ---
//****************************************************************************************
void IDLE_OLED();                                           // отрисовка экрана IDLE на OLED
bool buttonsH();                                            // обработка кнопок
void saveSettings();                                        // сохранение настроек в EEPROM
void loadSettings();                                        // загрузка настроек из EEPROM

//****************************************************************************************
// --- Передача команды и настроек на ядро 1 ---
//****************************************************************************************
static void sendCommand(CommandType type) {
  Command cmd = {type, currentSettings, audio};
  xQueueSend(commands, &cmd, portMAX_DELAY);
}

//****************************************************************************************
// --- Вывод восьми полос на OLED ---
//****************************************************************************************
// Уровни 0…255, скорость падения пиков 10.
void Vizual_OLED() {
  gfx.equalizer8(spectrum.levels, true, 10);
}

//****************************************************************************************
// --- Вывод эффекта и настроек на OLED ---
//****************************************************************************************
void Menu_OLED() {

    static uint32_t shownRevision;
    bool anyButtonReset = shownRevision != revision;
    shownRevision = revision;
    oled.font(SF_Font_x2_P16);                            // Крупный шрифт 16px

    // Выбор эффекта
    if (currentMenuMode == MENU_MODE_EFFECT) {            // Режим выбора эффекта
        oled.cursor(0, 8, StrCenter);                     // Позиция для текста
        oled.print("Эффект");                             // Заголовок
        oled.drawPrint();                                 // Переносим текст в буфер OLED

        oled.cursor(0, 40, StrScroll);                    // Позиция для текста эффекта
        const char* effectNames[] = { "Цвето-Музыка", "Стробоскоп", "VU-Метр", "Живые искры", "Звезды", "Авто-Переключение"};
        oled.scroll(true, anyButtonReset);                // Включаем скроллинг, если нет нажатий кнопок
        oled.print(effectNames[currentSettings.currentEffect]); // Название эффекта
        oled.drawPrint();
    }

    // Настройки
    else if (currentMenuMode == MENU_MODE_SETTINGS) {
        oled.cursor(0, 8, StrCenter);

        switch (currentMenuItem) {
            case MENU_BRIGHTNESS:   oled.print("Яркость");    break;

            case MENU_GAIN:    oled.print("Усиление"); break;
            case MENU_VIEW:    oled.print("Сигнал"); break;
            case MENU_RELEASE: oled.print("Спад"); break;
            case MENU_GATE:    oled.print("Шумопорог"); break;
            case MENU_LEARN:   oled.print("Замер шума"); break;
            case MENU_BACKGROUND:   oled.print("Фон");        break;
        }
        oled.drawPrint();

        oled.cursor(0, 40, StrCenter);

        switch (currentMenuItem) {
            case MENU_BRIGHTNESS:
                oled.print(currentSettings.brightness);
                oled.print("%");
                break;

            case MENU_GAIN:
              if (audio.gain > 0) oled.print("+");
              oled.print(audio.gain);
              oled.print(" дБ");
              break;
            case MENU_VIEW:
              oled.print(audio.view == 2 ? "Энергия" : "Пик");
              break;
            case MENU_RELEASE:
              oled.print(releaseMs[audio.rate]);
              oled.print(" мс");
              break;
            case MENU_GATE:
              oled.print(audio.enabled ? "Вкл." : audio.calibrated ? "Выкл." : "Нет замера");
              break;
            case MENU_LEARN: oled.print("+ Старт"); break;
            case MENU_BACKGROUND: {
                if (currentSettings.backgroundColor < 4) {
                    const char* backgroundNames[] = { "Зеленый", "Красный", "Синий", "Белый" };
                    oled.print(backgroundNames[currentSettings.backgroundColor]);
                } else {
                    oled.print("Выкл.");
                }
                break;
            }
        }
        oled.drawPrint();
    }

}

//****************************************************************************************
// --- Экран «Тишина» ---
//****************************************************************************************
void IDLE_OLED(){
    oled.font(SF_Font_x2_P16);                        // Крупный шрифт 16px
    oled.cursor(0, 22, StrCenter);                    // Позиция для текста
    oled.print("ЧЁ МОЛЧИМ?");
    oled.drawPrint();                                 // Переносим надпись в буфер OLED
}

//****************************************************************************************
// --- Обработка кнопок и выбор пункта меню ---
//****************************************************************************************
bool buttonsH(){

  // Читаем кнопки
  bool butMinus = trigRT_minus.RT(btn_minus.read());        // Минус → уменьшение значения
  bool butPlus = trigRT_plus.RT(btn_plus.read());           // Плюс → увеличение значения

  // Длинное нажатие OK (1 с) открывает настройки.
  uint8_t okEvent = btn_ok.readLong();                      // OK → короткое/длинное нажатие
  bool butOkShort = (okEvent == BTN_CLICK);                 // Короткое нажатие
  bool butOkLong = (okEvent == BTN_LONG);                   // Длинное нажатие

  bool anyButton = butMinus || butPlus || butOkShort || butOkLong;  // Любая кнопка нажата

  if (anyButton) ++revision;

  if (anyButton) {
    // На границе диапазона продлеваем показ меню.
    // Если значение осталось прежним, команду на ядро 1 не отправляем.
    const Settings before = currentSettings;
    const AudioSettings soundBefore = audio;

    // Выбор эффекта
    if (currentMenuMode == MENU_MODE_EFFECT) {

      // Сразу включаем следующий эффект.
      if (butPlus) {
        currentSettings.currentEffect = (currentSettings.currentEffect + 1) % NUM_EFFECTS;
      }

      // Переходим к предыдущему эффекту.
      if (butMinus) {
        if (currentSettings.currentEffect > 0) currentSettings.currentEffect--;
        else currentSettings.currentEffect = NUM_EFFECTS - 1;
      }

      // Коротким нажатием OK вызываем меню без смены эффекта.

      if (butOkLong) {
        currentMenuMode = MENU_MODE_SETTINGS;
        currentMenuItem = MENU_BRIGHTNESS; // Начинаем с яркости
      }
    }

    // Настройки
    else if (currentMenuMode == MENU_MODE_SETTINGS) {

      // OK короткое → следующий пункт настроек
      if (butOkShort) {

        currentMenuItem = (MenuItem)((currentMenuItem + 1) % MENU_COUNT);
      }
      // Кнопками «+» и «−» меняем выбранный параметр.
      if (butPlus != butMinus) {
        const int step = butPlus ? 1 : -1;
        switch (currentMenuItem) {
          case MENU_BRIGHTNESS:
            currentSettings.brightness = constrain(currentSettings.brightness+5*step, 50, 100);
            break;
          case MENU_BACKGROUND:
            currentSettings.backgroundColor = (currentSettings.backgroundColor+step+NUM_BG_OPTIONS)%NUM_BG_OPTIONS;
            break;
          case MENU_GAIN: audio.gain = constrain(audio.gain+3*step, -18, 18); break;
          case MENU_VIEW: audio.view = audio.view == 2 ? 1 : 2; break;
          case MENU_RELEASE: audio.rate = constrain(audio.rate+step, 0, 5); break;
          case MENU_GATE:
            // При выключении сохраняем пороги. Если замера ещё нет, запускаем калибровку.
            if (butMinus || audio.calibrated) {
              audio.enabled = butPlus;
              break;
            }
            [[fallthrough]];
          case MENU_LEARN:
            if (butPlus) {

              measuring = true;
              spectrum.progress = 0;
            }
            break;
        }
      }
    }

    const bool changed = currentSettings.currentEffect != before.currentEffect ||
                         currentSettings.brightness != before.brightness ||
                         currentSettings.backgroundColor != before.backgroundColor ||
                         audio.gain != soundBefore.gain || audio.view != soundBefore.view ||
                         audio.rate != soundBefore.rate || audio.enabled != soundBefore.enabled;
    // Повторный замер запускаем и без изменения настроек.
    // Новые пороги сохраняем после получения результата с ядра 1.
    if (measuring) {
      sendCommand(LEARN_NOISE);
    } else if (changed) {
      dirty = true;
      sendCommand(APPLY_SETTINGS);
    }
  }

  return anyButton;  // Возвращаем флаг нажатия любой кнопки
}

//****************************************************************************************
// --- Запись настроек платы и звука в EEPROM ---
//****************************************************************************************
void saveSettings() {
  // Ставим метку, по которой при включении проверяем наличие настроек.
  currentSettings.magic_key = EEPROM_MAGIC_KEY;
  // С адреса 0 пишем настройки платы, с 24 — параметры звука и пороги шума.
  EEPROM.put(0, currentSettings);

  EEPROM.put(24, audio);
  dirty = !EEPROM.commit();
  // После ошибки оставляем запрос на запись до следующего выхода из меню.
  if (dirty) snapshotValid = false;
  else rememberSettings();
#if SAVA_SERIAL
  if (dirty) Serial.println("EEPROM write failed");
#endif
}

//****************************************************************************************
// --- Чтение и проверка настроек при включении ---
//****************************************************************************************
void loadSettings() {
  Settings storedSettings;
  EEPROM.get(0, storedSettings);

  if (storedSettings.magic_key == EEPROM_MAGIC_KEY) {
    currentSettings = storedSettings;

    // Проверяем диапазоны перед выводом меню и запуском ленты.

    currentSettings.brightness = constrain(currentSettings.brightness, 50, 100);
    if (currentSettings.currentEffect >= NUM_EFFECTS) currentSettings.currentEffect = 0;
    if (currentSettings.backgroundColor >= NUM_BG_OPTIONS) currentSettings.backgroundColor = NUM_BG_OPTIONS - 1;
    if (currentSettings.numLeds < 60 || currentSettings.numLeds > MAX_LEDS) currentSettings.numLeds = 60;

    AudioSettings saved;
    EEPROM.get(24, saved);
    bool valid = saved.key == audio.key && saved.rate <= 5 && saved.view <= 2 &&
                 saved.gain >= -18 && saved.gain <= 18 && saved.gain%3 == 0 &&
                 saved.calibrated <= 1 && saved.enabled <= saved.calibrated;
    for (auto &row : saved.threshold)
      for (int v : row) if (v < -1200 || v > 200) valid = false;
    if (valid) {
      // Для старой настройки 0 выбираем режим «Пик».
      if (saved.view == 0) saved.view = 1;
      audio = saved;
    }
    // Запоминаем значения после проверки диапазонов.
    rememberSettings();
  } else {
    // Если метки нет, записываем начальные настройки.

    currentSettings.brightness = 100;
    currentSettings.currentEffect = 0;
    currentSettings.backgroundColor = NUM_BG_OPTIONS - 1;
    currentSettings.numLeds = 60;

    saveSettings();
  }
}

//****************************************************************************************
// --- Подготовка дисплея, кнопок и настроек при включении ---
//****************************************************************************************
static void setupCore0() {
  oled.init(400000, 21, 22);                       // I²C 400 кГц, SDA — GPIO21, SCL — GPIO22
  oled.clear();
  oled.scrollSpeed(5);                            // Скорость скроллинга

  oled.font(SF_Font_P8);
  oled.cursor(0, 0, StrLeft);
  btn_minus(BTN_MINUS_PIN, PLUS);                 // GPIO13, подтяжка к плюсу
  btn_ok(BTN_OK_PIN, PLUS);                       // GPIO15, подтяжка к плюсу
  btn_plus(BTN_PLUS_PIN, PLUS);                   // GPIO5, подтяжка к плюсу
  btn_ok.setLong(1000);                           // Длинное нажатие 1000 мс
  oled.print("Настройка кнопок...");
  oled.drawPrint();
  oled.display();
  delay(500);

  Analyzer::check(EEPROM.begin(EEPROM_SIZE) ? ESP_OK : ESP_FAIL, "EEPROM");
  oled.cursor(0, 9, StrLeft);
  oled.print("Подключение памяти...");
  oled.drawPrint();
  oled.display();
  delay(500);

  loadSettings();                                 // Загрузка настроек из EEPROM
  oled.cursor(0, 18, StrLeft);
  oled.print("Загрузка настроек...");
  oled.drawPrint();
  oled.display();
  delay(500);

  // Передаём на ядро 1 настройки АЦП и ленты. Сбор звука запустим после заставки.
  sendCommand(INIT_DEVICE);
  oled.cursor(0, 27, StrLeft);
  oled.print("Настройка АЦП...");
  oled.drawPrint();
  oled.display();
  delay(500);

  oled.cursor(0, 36, StrLeft);
  oled.print("Подключаем LED ленту...");
  oled.drawPrint();
  oled.display();
  delay(500);

  //****************************************************************************************
  // --- Настройка длины ленты при включении с нажатой кнопкой OK ---
  //****************************************************************************************
  if (digitalRead(BTN_OK_PIN) == LOW) {
#if SAVA_SERIAL
    Serial.println("--- НАСТРОЙКА LED ---");
#endif

    uint16_t tempNumLeds = currentSettings.numLeds;
    bool local_last_state_plus = false, local_last_state_minus = false;
    while (digitalRead(BTN_OK_PIN) == LOW) { delay(10); }
    uint16_t previewLength = 0;
    while(true){

      // Обновляем ленту только при изменении длины.
      if (previewLength != tempNumLeds) {
        previewLength = currentSettings.numLeds = tempNumLeds;
        sendCommand(PREVIEW_LENGTH);
      }
      oled.clear();
      oled.cursor(0, 0, StrCenter);
      oled.font(SF_Font_P8);
      oled.print("--- НАСТРОЙКА LED ---");
      oled.drawPrint();
      oled.cursor(0, 10, StrCenter);
      oled.print("Кол-во пикселей:");
      oled.drawPrint();
      oled.cursor(0, 20, StrCenter);
      oled.font(SF_Font_x2_P16);
      oled.print(tempNumLeds);
      oled.drawPrint();
      oled.cursor(0, 55, StrCenter);
      oled.font(SF_Font_P8);
      oled.print("+/-: 4 | OK: Сохр.");
      oled.drawPrint();
      oled.display();
      // Кнопками «+» и «−» меняем длину одной ленты с шагом 4 пикселя.
      bool c_plus = (digitalRead(BTN_PLUS_PIN) == LOW);
      if (c_plus && !local_last_state_plus) { tempNumLeds += 4; }
        local_last_state_plus = c_plus;
      bool c_minus = (digitalRead(BTN_MINUS_PIN) == LOW);
        if (c_minus && !local_last_state_minus) { tempNumLeds -= 4; }
        local_last_state_minus = c_minus;
      tempNumLeds = constrain(tempNumLeds, 60, MAX_LEDS);
      bool c_ok = (digitalRead(BTN_OK_PIN) == LOW);
      if(c_ok) {
        EEPROM.put(offsetof(Settings, numLeds), tempNumLeds);
        EEPROM.put(offsetof(Settings, magic_key), EEPROM_MAGIC_KEY);
        EEPROM.commit();                                                  // Сохраняем настройки в EEPROM
#if SAVA_SERIAL
        Serial.print("Новое кол-во пикселей: "); Serial.println(tempNumLeds);
#endif
        oled.clear();
        oled.cursor(0, 0, StrCenter);
        oled.font(SF_Font_P8);
        oled.print("--- НАСТРОЙКА LED ---");
        oled.drawPrint();
        oled.cursor(0, 10, StrCenter);
        oled.print("СОХРАНЕНО");
        oled.drawPrint();
        oled.cursor(0, 20, StrCenter);
        oled.font(SF_Font_x2_P16);
        oled.print(tempNumLeds);
        oled.drawPrint();
        oled.cursor(0, 55, StrCenter);
        oled.font(SF_Font_P8);
        oled.print("ПЕРЕЗАГРУЗКА");
        oled.drawPrint();
        oled.display();
        delay(2000);
        ESP.restart();
      }
    }

  }
#if SAVA_SERIAL
  Serial.println("Setup complete.");
#endif

  //****************************************************************************************
  // --- Заставка SavaLab и запуск анализа звука ---
  //****************************************************************************************
  oled.cursor(0, 54, StrCenter);
  oled.print("Загрузка завершена!");
  oled.drawPrint();
  oled.display();
  delay(500);
  oled.clear();
  oled.rectR(0, 0, 127, 63, 3, REPLACE); // Прямоугольник со скруглением r=3
  oled.font(SF_Font_x2_P16);                      // Высота шрифта 16 пикселей
  oled.cursor(0, 22, StrCenter);
  oled.drawMode(ADD_UP);                          // Режим наложения
  oled.print("SavaLab");
  oled.drawPrint();
  oled.font(SF_Font_P8);
  oled.cursor(0, 39, StrCenter);
  oled.print("Эксклюзивно");
  oled.drawPrint();
  oled.cursor(0, 48, StrCenter);
  oled.print("для А.С.Бердюгина");
  oled.drawPrint();
  oled.display();
  delay(500);
  oled.clear();

  sendCommand(START_AUDIO);
}

//****************************************************************************************
// --- Задача ядра 0. Опрос кнопок, обновление OLED и сохранение настроек ---
//****************************************************************************************
// Опрашиваем кнопки и при отсутствии данных от АЦП.
// Пороги шума принимаем по отдельной очереди.
static inline __attribute__((always_inline)) void loopCore0(uint32_t &lastDraw) {
  xQueueReceive(spectra, &spectrum, 0);
  if (measuring && xQueueReceive(calibration, &audio, 0) == pdTRUE) {
    measuring = false;
    currentMenuItem = MENU_GATE;
    dirty = true;
  }
  const bool pressed = !measuring && buttonsH();
  const bool menu = menuTimeoutTimer.TOF(MENU_TIMEOUT, pressed || measuring);
#if SAVA_PERF
  Perf::service(menu);
#endif
  if (menuExitTrigger.FT(menu)) {
    currentMenuMode = MENU_MODE_EFFECT;
    // Вернули исходные значения — пропускаем запись и паузу DMA.
    if (dirty && snapshotValid && currentSettings == savedSettings && audio == savedAudio)
      dirty = false;
    if (dirty) {
      // Перед записью ждём подтверждения остановки DMA.
      sendCommand(PAUSE_DMA);
      xSemaphoreTake(paused, portMAX_DELAY);
      saveSettings();
      sendCommand(START_AUDIO);
    }
  }
  if (millis()-lastDraw >= 40) {
    lastDraw = millis();
    oled.clear();
    if (measuring) {
      oled.font(SF_Font_x2_P16);
      oled.cursor(0, 8, StrCenter);
      oled.print("Тишина");
      oled.drawPrint();
      if (spectrum.progress) oled.rect(0, 40, 128*spectrum.progress/150, 16, ADD_UP, FILL);
    } else if (menu) Menu_OLED();
    else if (spectrum.idle) IDLE_OLED();
    else Vizual_OLED();
    oled.display();

  }
  vTaskDelay(pdMS_TO_TICKS(5)); // Уступаем процессор между опросами кнопок.
}

//****************************************************************************************
// --- Запуск интерфейса и основной цикл задачи ядра 0 ---
//****************************************************************************************
static void taskCore0(void *) {
#if SAVA_SERIAL
  Serial.printf("OLED / buttons / EEPROM: core %d\n", xPortGetCoreID());
#endif
  setupCore0();
  uint32_t lastDraw = 0;
  for (;;) {
    loopCore0(lastDraw);
  }
}
