#pragma once

//****************************************************************************************
// --- Хранение настроек платы и звука на ядре 0 ---
//****************************************************************************************
// В Arduino-ESP32 4.0.0 имя задаёт отдельную область NVS. При возврате на main
// читаем прежнюю область eeprom, где пороги хранятся в десятых долях дБ.
static EEPROMClass linearStore("sava_linear");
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
// --- Запись настроек платы и звука в EEPROM ---
//****************************************************************************************
void saveSettings() {
  // Ставим метку, по которой при включении проверяем наличие настроек.
  currentSettings.magic_key = EEPROM_MAGIC_KEY;
  // С адреса 0 пишем настройки платы, с 24 — параметры звука и пороги шума.
  linearStore.put(0, currentSettings);

  linearStore.put(24, audio);
  dirty = !linearStore.commit();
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
  linearStore.get(0, storedSettings);

  if (storedSettings.magic_key == EEPROM_MAGIC_KEY) {
    currentSettings = storedSettings;

    // Проверяем диапазоны перед выводом меню и запуском ленты.

    currentSettings.brightness = constrain(currentSettings.brightness, 50, 100);
    if (currentSettings.currentEffect >= NUM_EFFECTS) currentSettings.currentEffect = 0;
    if (currentSettings.backgroundColor >= NUM_BG_OPTIONS) currentSettings.backgroundColor = NUM_BG_OPTIONS - 1;
    if (currentSettings.numLeds < 60 || currentSettings.numLeds > MAX_LEDS) currentSettings.numLeds = DEFAULT_LEDS;

    AudioSettings saved;
    linearStore.get(24, saved);
    bool valid = saved.key == audio.key && saved.rate <= 5 && saved.view >= 1 && saved.view <= 2 &&
                 saved.calibrated <= 1 && saved.enabled <= saved.calibrated &&
                 saved.rmsNoise >= 0.f && saved.rmsNoise <= 2048.f;
    // Проверяем все 17 порогов, включая NaN, и индексы до обращения к таблицам.
    for (auto &row : saved.threshold)
      for (float v : row) if (!(v >= 0.f && v <= 4096.f)) valid = false;
    for (int i = 0; i < NUM_BANDS; ++i) {
      const int gain = saved.gainDb[i], margin = saved.correctionDb[i];
      if (gain < -18 || gain > 18 || gain % 3 || margin > 24 || margin % 3 ||
          saved.rangeStep[i] > 12) valid = false;
    }
    if (valid) audio = saved;
    // Старый индекс оставляем ленте. В первый раз берём тот же спад для OLED.
    // При чтении новой записи проверяем метку и допустимые значения времени.
    bool knownTime = currentSettings.oledDecayMs == 960;
    for (auto ms : oledTimes) knownTime |= currentSettings.oledDecayMs == ms;
    if (currentSettings.oledKey != Settings{}.oledKey || !knownTime) {
      currentSettings.oledKey = Settings{}.oledKey;
      currentSettings.oledDecayMs = releaseMs[audio.rate];
    }
    // Запоминаем значения после проверки диапазонов.
    // В старой записи поля фона отсутствуют. Оставляем яркость 40 из 255.
    const int percent = currentSettings.backgroundPercent;
    if (currentSettings.backgroundKey != Settings{}.backgroundKey ||
        percent > 100 || (percent != 16 && percent % 5)) {
      currentSettings.backgroundKey = Settings{}.backgroundKey;
      currentSettings.backgroundPercent = Settings{}.backgroundPercent;
    }
    rememberSettings();
  } else {
    // Если метки нет, записываем начальные настройки.

    currentSettings.brightness = 100;
    currentSettings.currentEffect = 0;
    currentSettings.backgroundColor = NUM_BG_OPTIONS - 1;
    currentSettings.numLeds = DEFAULT_LEDS;

    saveSettings();
  }
}
