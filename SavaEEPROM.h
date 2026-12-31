#pragma once

//****************************************************************************************
// --- Хранение настроек платы и звука на ядре 0 ---
//****************************************************************************************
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
                 saved.legacyGain >= -18 && saved.legacyGain <= 18 && saved.legacyGain%3 == 0 &&
                 saved.calibrated <= 1 && saved.enabled <= saved.calibrated;
    for (auto &row : saved.threshold)
      for (int v : row) if (v < -1200 || v > 200) valid = false;
    if (valid) {
      // Сохраняем калибровку полос, даже если общий шум ещё не измеряли.
      if (!saved.calibrated || saved.rmsKey != RMS_KEY || saved.rmsNoise < -1200 || saved.rmsNoise > 0) {
        saved.rmsKey = 0;
        saved.rmsNoise = 0;
      }
      // Для старой настройки 0 выбираем режим «Пик».
      if (saved.view == 0) saved.view = 1;
      // В старой записи байты 88…95 свободны, а в порогах уже учтены 3 дБ.
      // Вычитаем их при чтении, чтобы повторно не прибавлять к измеренному фону.
      bool fixedMargin = true;
      for (auto v : saved.correctionDb) fixedMargin &= v == 0xFF;
      if (fixedMargin && saved.calibrated)
        for (auto &row : saved.threshold)
          for (auto &v : row) v = std::max(-1200, v - 30);

      // Если записи восьми полос ещё нет, повторяем прежнее усиление на каждой.
      // Сохраняем исходную шкалу 47 дБ, чтобы после обновления яркость не прыгнула.
      const bool oldFormat = saved.bandsKey != audio.bandsKey;
      for (int i = 0; i < NUM_BANDS; ++i) {
        const int margin = saved.correctionDb[i];
        // У старой калибровки оставляем прежний запас, чтобы сохранить порог открытия.
        if (fixedMargin && saved.calibrated) saved.correctionDb[i] = 3;
        else if (margin > 24 || margin % 3) saved.correctionDb[i] = audio.correctionDb[i];
        const int gain = saved.gainDb[i], span = saved.spanDb[i];
        if (oldFormat || gain < -18 || gain > 18 || gain % 3)
          saved.gainDb[i] = saved.legacyGain;
        if (oldFormat || span < 12 || span > 48 || (span != 47 && span % 3))
          saved.spanDb[i] = 47;
      }
      saved.bandsKey = audio.bandsKey;
      audio = saved;
    }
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
    currentSettings.numLeds = 60;

    saveSettings();
  }
}
