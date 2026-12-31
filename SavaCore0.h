#pragma once

//****************************************************************************************
// --- ЯДРО 0. Дисплей, кнопки, меню и EEPROM ---
//****************************************************************************************
static Spectrum spectrum;
static AudioSettings audio; // Параметры звука для меню на ядре 0
static bool measuring;
static uint32_t revision;

static bool dirty;

//****************************************************************************************
// --- Передача команды и настроек на ядро 1 ---
//****************************************************************************************
static void sendCommand(CommandType type) {
  Command cmd = {type, currentSettings, audio};
  xQueueSend(commands, &cmd, portMAX_DELAY);
}

#include "SavaMenu.h"
#include "SavaEEPROM.h"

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
  static uint32_t resultStart;
  static bool showResult;
  if (showResult && millis() - resultStart >= 3000) showResult = false;
  if (xQueueReceive(spectra, &spectrum, 0) == pdTRUE) {
#if SAVA_SERIAL && SAVA_RMS_DEBUG
    // Печатаем с ядра дисплея, чтобы не задерживать чтение DMA.
    const auto &r = spectrum.rms;
    if (r.samples) {
      Serial.printf("RMS dBFS=%.1f..%.1f cal=%d filter=%d ", r.low, r.high, r.calibrated, r.enabled);
      if (r.calibrated) Serial.printf("noise=%.1f gate=%.1f ", r.noise / 10.0, r.limit / 10.0);
      Serial.printf("pass=%d/%d level=%d..%d floor=%d ", r.passed, r.samples, r.minLevel, r.maxLevel, r.floorLevel);
      if (r.frames) Serial.printf("bg=%d..%d ", r.minBg, r.maxBg);
      else Serial.print("bg=-- ");
      Serial.printf("master=%d%% idle=%d\n", r.brightness, spectrum.idle);
    }
#endif
  }
  if (measuring && xQueueReceive(calibration, &audio, 0) == pdTRUE) {
    measuring = false;
    // Пока показываем пороги, ядро 1 уже обрабатывает музыку.
    resultStart = millis();
    showResult = true;
    currentMenuMode = MENU_MODE_LIST;
    dirty = true;
  }
  const bool pressed = !measuring && !showResult && buttonsH();
  const bool menu = menuTimeoutTimer.TOF(MENU_TIMEOUT, pressed || measuring || showResult);
#if SAVA_PERF
  Perf::service(menu);
#endif
  // Включаем заливку только внутри настройки. Снимаем её до записи EEPROM.
  static CommandType activePreview = END_PREVIEW;
  CommandType preview = END_PREVIEW;
  if (menu && currentMenuMode == MENU_MODE_SETTINGS) {
    const auto item = settingsMenu.id();
    if (item == MENU_BRIGHTNESS) preview = BEGIN_BRIGHTNESS;
    else if (item == MENU_BACKGROUND || item == MENU_BACKGROUND_BRIGHTNESS) preview = BEGIN_BACKGROUND;
  }
  if (preview != activePreview) {
    sendCommand(preview);
    activePreview = preview;
  }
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
    if (measuring || showResult) drawNoise(measuring);
    else if (menu) Menu_OLED();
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
