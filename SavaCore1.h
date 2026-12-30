#pragma once

//****************************************************************************************
// --- ЯДРО 1. Запуск, АЦП, DMA, FFT и управление лентой ---
//****************************************************************************************
// В ESP32 Dev Module выполняем setup() и loop() на ядре 1. Задачу меню запускаем на ядре 0.
static_assert(ARDUINO_RUNNING_CORE == 1, "Arduino loop must run on core 1");

//****************************************************************************************
// --- Функции эффектов ленты ---
//****************************************************************************************
void ColorMuzik(BandData* band_data);                       // эффект ЦветМузыка
void effect_Stroboscope(BandData* band_data);               // эффект Стробоскоп
void effect_VuMeter_Gradient(BandData* band_data);          // эффект VU-Метр Градиент
void spawnSparks(BandData* band_data);                      // Создание искр для «Танцы+»
void effect_DanceParty();                                   // эффект Танцы+
void spawnStars(BandData* band_data);                       // Создание звёзд
void effect_Stars();                                        // эффект Звезды

//****************************************************************************************
// --- Создание очередей и запуск задачи на ядре 0 ---
//****************************************************************************************
static inline __attribute__((always_inline)) void setupCore1() {
#if SAVA_SERIAL
#if SAVA_PERF
  // Выделяем буфер на один минутный отчёт.
  Serial.setTxBufferSize(2048);
  Perf::reports = xQueueCreate(1, sizeof(Perf::Report));
#endif
  Serial.begin(115200);
#if SAVA_PERF
  Analyzer::check(Perf::reports ? ESP_OK : ESP_ERR_NO_MEM, "PERF queue");
  Serial.println("PERF ON 60s / B = reset");
#endif
  Serial.printf("DMA / FFT / LED: core %d\n", xPortGetCoreID());
#endif
  commands = xQueueCreate(4, sizeof(Command));
  spectra = xQueueCreate(1, sizeof(Spectrum));
  calibration = xQueueCreate(1, sizeof(AudioSettings));
  paused = xSemaphoreCreateBinary();
  Analyzer::check(commands && spectra && calibration && paused ? ESP_OK : ESP_ERR_NO_MEM, "queues");
  Analyzer::check(xTaskCreatePinnedToCore(taskCore0, "UI", 8192, nullptr, 1,
                  nullptr, 0) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM, "UI task");
}

// В начале каждого замера один раз гасим ленту.
static bool blackFramePending;
static bool activeAudio;

//****************************************************************************************
// --- Обработка команд с ядра 0 ---
//****************************************************************************************
// При настройке длины ленты АЦП ещё не запущен.
static void handleCommand(const Command &cmd) {
  if (cmd.type == PAUSE_DMA) {
#if SAVA_PERF
    // Считаем паузу от остановки DMA до первых готовых уровней после записи.
    Perf::pauseStart = uint32_t(esp_timer_get_time());
    Perf::saving = true;
#endif
    Analyzer::stopAudio();
    activeAudio = false;
    xSemaphoreGive(paused);
    return;
  }
  if (cmd.type == START_AUDIO) {
    activeAudio = true;
    return;
  }
  ledSettings = cmd.settings;
  if (cmd.type == PREVIEW_LENGTH) {
    while (!strip.canShow()) vTaskDelay(1);
    // В предпросмотре передаём 600 пикселей, чтобы при уменьшении длины
    // погасить лишние светодиоды. После перезагрузки используем выбранную длину.
    if (NUM_LEDS != MAX_LEDS) {
      Analyzer::check(strip.begin(MAX_LEDS, LED_PIN) ? ESP_OK : ESP_FAIL, "RMT");
      NUM_LEDS = MAX_LEDS;
      strip.setGammaCorrection(true);
      strip.setBrightness(map(ledSettings.brightness, 50, 100, 127, 255));
    }
    // Первые N пикселей зажигаем синим, остальные гасим.
    strip.clear();
    for (uint16_t i = 0; i < ledSettings.numLeds; ++i)
      strip.setPixelColor(i, BLUE, 160);
    strip.show();
    return;
  }
  // Сравниваем параметры звука до замены настроек.
  // При смене эффекта, яркости, фона или скорости спада сохраняем уровни.
  const int gainDelta = cmd.sound.gain - Analyzer::audio.gain;
  const bool viewChanged = Analyzer::audio.view != cmd.sound.view;
  const bool gateChanged = Analyzer::audio.enabled != cmd.sound.enabled;
  Analyzer::audio = cmd.sound;
  if (cmd.type == INIT_DEVICE) {
    Analyzer::initAudio();
    NUM_LEDS = ledSettings.numLeds;
    Analyzer::check(strip.begin(NUM_LEDS, LED_PIN) ? ESP_OK : ESP_FAIL, "RMT");
    strip.setGammaCorrection(true);
    strip.clear();
    strip.show();
  }
  strip.setBrightness(map(ledSettings.brightness, 50, 100, 127, 255));
  Analyzer::gate.enabled = cmd.sound.enabled;
  if (cmd.type == LEARN_NOISE) {
    blackFramePending = true;
    Analyzer::learning = true;
    Analyzer::gate.collected = Analyzer::musicSteps = 0;
  }
  if (cmd.type != APPLY_SETTINGS)
    Analyzer::resetLevels();
  // При смене режима или шумопорога начинаем отсчёт с нового уровня.
  // Первый перепад за удар не принимаем.
  else if (viewChanged || gateChanged)
    Analyzer::restartScale();
  else if (gainDelta)
    Analyzer::changeGain(gainDelta);
}

//****************************************************************************************
// --- Основной цикл ядра 1. Обработка звука и вывод кадра на ленту ---
//****************************************************************************************
// До запуска и на время записи EEPROM ждём команду с ядра 0.
// Во время работы проверяем очередь без задержки перед чтением DMA.
static inline __attribute__((always_inline)) void loopCore1() {
  static BandData band_data_copy[NUM_BANDS] = {};
  static Spectrum frame = {};
  static uint32_t lastScreen;
  Command cmd;
  if (xQueueReceive(commands, &cmd, activeAudio ? 0 : portMAX_DELAY) == pdTRUE) {
    handleCommand(cmd);
    if (!activeAudio) return;
  }
#if SAVA_PERF
  Perf::tick(NUM_LEDS);
  const bool calibrationBlock = Analyzer::learning;
#endif
  if (!Analyzer::nextBlock()) return;
  if (Analyzer::learning) {
    memset(band_data_copy, 0, sizeof(band_data_copy));
    if (Analyzer::learnBlock()) xQueueOverwrite(calibration, &Analyzer::audio);
  } else {
    // Перед первым расчётом с новыми настройками сбрасываем старые максимумы ленты и OLED.
    if (Analyzer::rebase) {
      memset(band_data_copy, 0, sizeof(band_data_copy));
      memset(frame.levels, 0, sizeof(frame.levels));
    }
    Analyzer::update(band_data_copy);
  }
#if SAVA_PERF
  Perf::levelsDone(calibrationBlock);
#endif
  // За 40 мс выбираем максимум каждой полосы, чтобы на OLED был виден
  // короткий удар между обновлениями экрана.
  for (int i = 0; i < NUM_BANDS; ++i)
    frame.levels[i] = std::max(frame.levels[i], band_data_copy[i].level);
  if (millis()-lastScreen >= 40) {
    lastScreen = millis();
    frame.idle = FlagIDLE;
    frame.progress = Analyzer::learning ? Analyzer::gate.collected : 0;
    xQueueOverwrite(spectra, &frame);
    memset(frame.levels, 0, sizeof(frame.levels));
  }
  if (Analyzer::learning) {
    // Пока RMT занят предыдущим кадром, не блокируем чтение DMA и расчёт FFT.
    // После отправки чёрного кадра до конца замера ленту не обновляем.
    if (blackFramePending && strip.canShow()) {
      strip.clear();
      strip.show();
      // Если RMT свободен сразу после show(), повторяем отправку на следующей порции DMA.
      blackFramePending = strip.canShow();
    }
    return;
  }
  // Пока RMT занят, накапливаем максимумы для следующего кадра ленты.
  if (!strip.canShow()) return;
#if SAVA_PERF
  const uint32_t frameBegin = uint32_t(esp_timer_get_time());
#endif
  int totalLevelForIdleCheck = 0;
  for (int i = 0; i < NUM_BANDS; i++) {
    totalLevelForIdleCheck += band_data_copy[i].level;
  }

  // Суммируем восемь уровней (0…2040). При сумме выше 50 продлеваем работу эффекта.
  const int IDLE_LEVEL_THRESHOLD = 50;
  bool soundPresent = (totalLevelForIdleCheck > IDLE_LEVEL_THRESHOLD);
  static uint8_t auto_effect_index = 0;
  uint8_t effect_to_draw;

  if (ledSettings.currentEffect == 5) { // 5 - это "Авто"
    if (autoCycleTimer.Gen(TIMERAUTOCYCLE)) {
        // Через 30 с переключаем эффект.
        auto_effect_index = (auto_effect_index + 1) % 5; // Переключаем по кругу пять эффектов
    }
    effect_to_draw = auto_effect_index;
  } else {
    effect_to_draw = ledSettings.currentEffect;
    // При следующем входе в «Авто» начинаем с первого эффекта.
    autoCycleTimer.Reset();
    auto_effect_index = 0;
  }

  // После 20 с тишины переходим на кометы.
  if (idleTimer.TOF(IDLE_TIMEOUT, soundPresent)) {
    FlagIDLE = false;
    strip.fillColor(backgr_colors[ledSettings.backgroundColor], BACKGROUND_BRIGHTNESS);
    switch(effect_to_draw){
        case 0:
          ColorMuzik(band_data_copy);
        break;
        case 1:
          effect_Stroboscope(band_data_copy);
        break;
        case 2:
          effect_VuMeter_Gradient(band_data_copy);
        break;
        case 3:
          spawnSparks(band_data_copy);
          effect_DanceParty();
        break;
        case 4:
          spawnStars(band_data_copy);
          effect_Stars();
        break;
    }

    strip.show();
#if SAVA_PERF
    Perf::sent(frameBegin, FlagIDLE, effect_to_draw);
#endif
  }else {
    FlagIDLE = true;
    uint32_t comets_bg_color = strip.Color(
      ((uint16_t)backgr_colors_rgb[ledSettings.backgroundColor][0] * BACKGROUND_BRIGHTNESS) >> 8, // R
      ((uint16_t)backgr_colors_rgb[ledSettings.backgroundColor][1] * BACKGROUND_BRIGHTNESS) >> 8, // G
      ((uint16_t)backgr_colors_rgb[ledSettings.backgroundColor][2] * BACKGROUND_BRIGHTNESS) >> 8  // B
    );
    strip.runCometsEffect(
      5,                        // количество комет
      10,                       // длина хвоста комет
      channel_colors,           // цвета комет (используем цвета каналов)
      NUM_BANDS,                // количество каналов
      comets_bg_color,          // цвет фона (из настроек)
      1500                      // интервал появления новых комет в мс
      );
    strip.show();
#if SAVA_PERF
    Perf::sent(frameBegin, FlagIDLE, effect_to_draw);
#endif
  }

  for (auto &band : band_data_copy) {
    band.level = 0; // Следующий максимум начинаем с новой порции DMA.
    band.attack = 0;
    band.isNewPeak = false;
  }
}
