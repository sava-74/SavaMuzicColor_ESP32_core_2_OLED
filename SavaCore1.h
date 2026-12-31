#pragma once

//****************************************************************************************
// --- ЯДРО 1. Запуск, АЦП, DMA, FFT и управление лентой ---
//****************************************************************************************
// В ESP32 Dev Module выполняем setup() и loop() на ядре 1. Задачу меню запускаем на ядре 0.
static_assert(ARDUINO_RUNNING_CORE == 1, "Arduino loop must run on core 1");

//****************************************************************************************
// --- Яркость фона для эффектов и комет ---
//****************************************************************************************
static uint8_t backgroundBrightness = 40;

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
// --- Независимый спад цветомузыки, фона стробоскопа, VU-метра и контроля тишины ---
//****************************************************************************************
struct EffectDecay {
  float level[NUM_BANDS];
  uint8_t maximum[NUM_BANDS];
  float drop;
};
static EffectDecay colorBase, colorAccent, vuDecay, idleDecay;
static EffectDecay* const envelopes[] = {&colorBase, &colorAccent, &vuDecay, &idleDecay};

#include "SavaEffects.h"

//****************************************************************************************
// --- Подготовка спада ленты при запуске и сброс при смене шкалы ---
//****************************************************************************************
static void resetEffects(int ms) {
  // Один шаг соответствует 128 отсчётам при 32 кГц, то есть 4 мс звука.
  for (auto *env : envelopes) {
    *env = {};
    env->drop = ms ? 255.0f * 4 / ms : 255.0f;
  }
  setupColorDecay();
  resetStrobe();
}

//****************************************************************************************
// --- Сохраняем максимум за время передачи предыдущего кадра ленты ---
//****************************************************************************************
static void accumulateLevel(EffectDecay &env, int i, uint8_t value) {
  env.level[i] = fmaxf(value, env.level[i] - env.drop);
  env.maximum[i] = std::max(env.maximum[i], (uint8_t)lroundf(env.level[i]));
}

//****************************************************************************************
// --- Накопление уровней до готовности RMT ---
//****************************************************************************************
static void accumulateEffects(const Analyzer::AudioLevels &levels, const bool *peaks, BandData *bands,
                              bool colorActive) {
  const auto *raw = levels.peak;
  for (int i = 0; i < NUM_BANDS; ++i) {
    // Короткий удар сохраняем до отправки кадра, даже если он занял одну порцию DMA.
    bands[i].isNewPeak |= peaks[i];
    bands[i].attack = std::max(bands[i].attack, raw[i]);
    accumulateLevel(vuDecay, i, raw[i]);
    accumulateLevel(idleDecay, i, raw[i]);
    if (colorActive) {
      accumulateLevel(colorBase, i, levels.energy[i]);
      accumulateLevel(colorAccent, i, peaks[i] ? raw[i] : 0);
    }
  }
}

//****************************************************************************************
// --- Предпросмотр яркости и фона, отсчёт времени в режиме «Авто» ---
//****************************************************************************************
static CommandType previewMode = END_PREVIEW;
static uint32_t previewStarted;
static uint32_t autoStarted;
static bool autoRunning;
static uint8_t autoEffect;

//****************************************************************************************
// --- Обработка команд с ядра 0 ---
//****************************************************************************************
// При настройке длины ленты АЦП ещё не запущен.
static void handleCommand(const Command &cmd) {
  if (cmd.type == BEGIN_BACKGROUND || cmd.type == BEGIN_BRIGHTNESS) {
    if (previewMode == END_PREVIEW) previewStarted = millis();
    previewMode = cmd.type;
    return;
  }
  if (cmd.type == END_PREVIEW) {
    // Сдвигаем начало интервала на время просмотра, сохраняем остаток до смены эффекта.
    if (autoRunning) autoStarted += millis() - previewStarted;
    previewMode = END_PREVIEW;
    return;
  }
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
  const int percent = ledSettings.backgroundPercent;
  backgroundBrightness = percent == 16 ? 40 : (percent * 255 + 50) / 100;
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
  // Новый масштаб меняет только свою полосу. Остальные атаки и максимумы сохраняем.
  for (int i = 0; i < NUM_BANDS; ++i) {
    const bool marginChanged = cmd.sound.correctionDb[i] != Analyzer::audio.correctionDb[i];
    if (marginChanged) {
      // Новый порог проверяем без гистерезиса предыдущего кадра.
      for (auto &row : Analyzer::gate.opened) row[i] = false;
    }
    if ((!marginChanged || !cmd.sound.enabled) && cmd.sound.gainDb[i] == Analyzer::audio.gainDb[i] &&
        cmd.sound.spanDb[i] == Analyzer::audio.spanDb[i]) continue;
    Analyzer::rebase |= 1u << i;
    for (auto *env : envelopes) {
      env->level[i] = 0;
      env->maximum[i] = 0;
    }
  }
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
  if (cmd.type != APPLY_SETTINGS || gateChanged)
    resetEffects(releaseMs[cmd.sound.rate]);
  if (cmd.type != APPLY_SETTINGS)
    Analyzer::resetLevels();
  // После переключения шумоподавления первый перепад за удар не принимаем.
  else if (gateChanged)
    Analyzer::restartScale();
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
    const auto oldView = Analyzer::audio.view;
    handleCommand(cmd);
    if (oldView != Analyzer::audio.view) {
      // Начинаем новый кадр OLED, сохраняя оба порога для ленты.
      memset(frame.levels, 0, sizeof(frame.levels));
    }
    if (!activeAudio) return;
  }
#if SAVA_PERF
  Perf::tick(NUM_LEDS);
  const bool calibrationBlock = Analyzer::learning;
#endif
  // Выбираем эффект до FFT, чтобы на первом кадре «Цветомузыки» уже была энергия.
  const bool previewActive = previewMode != END_PREVIEW;
  uint8_t effect_to_draw = ledSettings.currentEffect;
  if (effect_to_draw == 5) {
    const uint32_t now = millis();
    if (!autoRunning) {
      autoRunning = true;
      autoStarted = previewActive ? previewStarted : now;
      autoEffect = 0;
    } else if (!previewActive && now - autoStarted >= TIMERAUTOCYCLE) {
      autoEffect = (autoEffect + 1) % 5;
      autoStarted = now;
    }
    effect_to_draw = autoEffect;
  } else {
    autoRunning = false;
  }
  const bool colorActive = effect_to_draw == 0;
  static bool wasColorActive;
  if (wasColorActive && !colorActive) {
    colorBase = {{}, {}, colorBase.drop};
    colorAccent = {{}, {}, colorAccent.drop};
  }
  wasColorActive = colorActive;
  const bool strobeActive = effect_to_draw == 1 && !previewActive && !Analyzer::learning;
  static bool wasStrobeActive;
  if (strobeActive != wasStrobeActive) {
    resetStrobe();
    strobeBeat.resetBeat();
  } else if (strobeActive && (Analyzer::rebase & BEAT_CHANNELS)) {
    strobeBeat.resetBeat();
  }
  wasStrobeActive = strobeActive;
  const bool needRms = strobeActive && backgr_colors[ledSettings.backgroundColor] != BLACK;
  if (Analyzer::needRms && !needRms) {
    Analyzer::gate.rmsOpen = false;
    strobeLevel = 0;
  }
  Analyzer::needRms = needRms;
  const bool needEnergy = colorActive || strobeActive || Analyzer::audio.view == 2;
  if (Analyzer::needEnergy && !needEnergy) {
    auto &energy = Analyzer::gate.opened[1];
    memset(energy, 0, sizeof(energy));
  }
  Analyzer::needEnergy = needEnergy;
  if (!Analyzer::nextBlock()) return;
  if (Analyzer::learning) {
    memset(band_data_copy, 0, sizeof(band_data_copy));
    if (Analyzer::learnBlock()) xQueueOverwrite(calibration, &Analyzer::audio);
  } else {
    // Перед первым расчётом с новыми настройками сбрасываем старые максимумы ленты и OLED.
    if (Analyzer::rebase) {
      for (int i = 0; i < NUM_BANDS; ++i) {
        if (!(Analyzer::rebase & (1u << i))) continue;
        band_data_copy[i] = {};
        frame.levels[i] = 0;
      }
    }
    Analyzer::AudioLevels levels;
    bool peaks[NUM_BANDS];
    Analyzer::update(levels, peaks);
    if (strobeActive) strobeBeat.updateBeat(levels.energy);
    if (needRms) updateStrobeBackground(levels.rms);
#if SAVA_SERIAL && SAVA_RMS_DEBUG
    if (needRms) {
      auto &r = rmsReport;
      ++r.samples;
      r.low = std::min(r.low, Analyzer::rmsDb);
      r.high = std::max(r.high, Analyzer::rmsDb);
      r.minLevel = std::min(r.minLevel, levels.rms);
      r.maxLevel = std::max(r.maxLevel, levels.rms);
      r.passed += !Analyzer::gate.enabled || Analyzer::gate.rmsOpen;
    } else if (rmsReport.samples) rmsReport = {};
#endif
    const auto *screen = Analyzer::audio.view == 2 ? levels.energy : levels.peak;
    // Для дисплея выбираем максимумы за 40 мс прямо из FFT после шумопорога
    // и усиления. Спад каждого столбика рассчитываем на ядре 0 в SavaGFX_OLED.
    for (int i = 0; i < NUM_BANDS; ++i)
      frame.levels[i] = std::max(frame.levels[i], screen[i]);
    accumulateEffects(levels, peaks, band_data_copy, colorActive);
  }
#if SAVA_PERF
  Perf::levelsDone(calibrationBlock);
#endif
  if (millis()-lastScreen >= 40) {
    lastScreen = millis();
    frame.idle = FlagIDLE;
    frame.progress = Analyzer::learning ? Analyzer::gate.collected : 0;
    // Берём последний полный кадр замера до сортировки выборки.
    if (frame.progress) {
      for (int m = 0; m < 2; ++m)
        for (int i = 0; i < NUM_BANDS; ++i)
          frame.noise[m][i] = Analyzer::gate.noise[m][i][frame.progress - 1];
    }
#if SAVA_SERIAL && SAVA_RMS_DEBUG
    frame.rms.samples = 0;
    if (needRms && rmsReport.samples >= 125) {
      frame.rms = rmsReport;
      auto &r = frame.rms;
      r.calibrated = Analyzer::audio.rmsKey == RMS_KEY;
      r.enabled = Analyzer::gate.enabled;
      r.noise = Analyzer::audio.rmsNoise;
      r.limit = r.noise + 10 * RMS_NOISE_CORRECTION_DB;
      r.floorLevel = backgroundBrightness;
      r.brightness = ledSettings.brightness;
      rmsReport = {};
    } else if (!needRms) rmsReport = {};
#endif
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
    totalLevelForIdleCheck += idleDecay.maximum[i];
  }

  // Суммируем восемь уровней (0…2040). При сумме выше 50 продлеваем работу эффекта.
  const int IDLE_LEVEL_THRESHOLD = 50;
  bool soundPresent = (totalLevelForIdleCheck > IDLE_LEVEL_THRESHOLD);

  // У искр и звёзд своё движение и гашение. Для них достаточно атаки и признака пика.
  const EffectDecay *selected = effect_to_draw == 2 ? &vuDecay : nullptr;
  for (int i = 0; i < NUM_BANDS; ++i)
    band_data_copy[i].level = selected ? selected->maximum[i] : band_data_copy[i].attack;

  // После 20 с тишины переходим на кометы.
  FlagIDLE = !idleTimer.TOF(IDLE_TIMEOUT, soundPresent);
  // Пока идут кометы, не переносим удар на следующий кадр стробоскопа.
  if (FlagIDLE && strobeActive) strobeBeat.getBeat();
  if (previewMode == BEGIN_BRIGHTNESS) {
    // Общую яркость применяем один раз в show(). Цвет и яркость фона не учитываем.
    strip.fill(WHITE);
  } else if (previewMode == BEGIN_BACKGROUND) {
    // Показываем только фон. При выборе «Выкл.» в палитре уже стоит чёрный.
    strip.fillColor(backgr_colors[ledSettings.backgroundColor], backgroundBrightness);
  } else if (!FlagIDLE) {
    if (effect_to_draw > 1)
      strip.fillColor(backgr_colors[ledSettings.backgroundColor], backgroundBrightness);
    switch(effect_to_draw){
        case 0:
          ColorMuzik();
        break;
        case 1:
          effect_Stroboscope();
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

  } else {
    uint32_t comets_bg_color = strip.Color(
      ((uint16_t)backgr_colors_rgb[ledSettings.backgroundColor][0] * backgroundBrightness) >> 8, // R
      ((uint16_t)backgr_colors_rgb[ledSettings.backgroundColor][1] * backgroundBrightness) >> 8, // G
      ((uint16_t)backgr_colors_rgb[ledSettings.backgroundColor][2] * backgroundBrightness) >> 8  // B
    );
    strip.runCometsEffect(
      5,                        // количество комет
      10,                       // длина хвоста комет
      channel_colors,           // цвета комет (используем цвета каналов)
      NUM_BANDS,                // количество каналов
      comets_bg_color,          // цвет фона (из настроек)
      1500                      // интервал появления новых комет в мс
      );
  }
  strip.show();
#if SAVA_PERF
  // В отчёте отделяем кадры предпросмотра (бит 6) от эффектов и комет.
  Perf::sent(frameBegin, FlagIDLE && !previewActive, previewActive ? 6 : effect_to_draw);
#endif

  // После кадра сбрасываем только максимумы. Спад продолжаем со следующей порции.
  for (auto *env : envelopes) memset(env->maximum, 0, sizeof(env->maximum));
  for (auto &band : band_data_copy) {
    band.level = 0; // Следующий максимум начинаем с новой порции DMA.
    band.attack = 0;
    band.isNewPeak = false;
  }
}
