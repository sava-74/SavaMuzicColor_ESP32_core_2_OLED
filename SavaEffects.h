#pragma once

//****************************************************************************************
// --- Звёзды на ленте ---
//****************************************************************************************
#define MAX_STARS 40                                          // Максимальное число звёзд на ленте

struct Star {
  bool active;                                                // Активна ли звезда?
  int position;                                               // Позиция на ленте
  int brightness;                                             // Текущая яркость (0-255)
  uint32_t color;                                             // Цвет звезды
};

Star starPool[MAX_STARS]; // Состояние звёзд

//****************************************************************************************
// --- Настройки эффекта «Цветомузыка» ---
//****************************************************************************************
#define COLOR_MUSIC_THRESHOLD 30    // Порог 0–255. До порога включительно оставляем фон.
#define COLOR_MUSIC_BASE_PERCENT 25 // Базовое свечение, 0–100% от уровня энергии.
constexpr int COLOR_BASE_MS = 160;  // Полный спад базы, мс. Шаг анализа 4 мс.
constexpr int COLOR_ACCENT_MS = 80; // Полный спад акцента, мс. Шаг анализа 4 мс.
static_assert(COLOR_MUSIC_THRESHOLD >= 0 && COLOR_MUSIC_THRESHOLD <= 255);
static_assert(COLOR_MUSIC_BASE_PERCENT >= 0 && COLOR_MUSIC_BASE_PERCENT <= 100);
static_assert(COLOR_BASE_MS > 0 && COLOR_ACCENT_MS > 0);

//****************************************************************************************
// --- Рассчитываем уменьшение яркости за 4 мс звука ---
//****************************************************************************************
static void setupColorDecay() {
  colorBase.drop = 255.0f * 4 / COLOR_BASE_MS;
  colorAccent.drop = 255.0f * 4 / COLOR_ACCENT_MS;
}

//****************************************************************************************
// --- Эффект «Цветомузыка» ---
//****************************************************************************************
void ColorMuzik() {
  const uint32_t background = backgr_colors[ledSettings.backgroundColor];
  for (int band = 0; band < NUM_BANDS; ++band) {
    const int base = (colorBase.maximum[band] * COLOR_MUSIC_BASE_PERCENT + 50) / 100;
    const int level = std::max(base, int(colorAccent.maximum[band]));
    // Выше порога полностью заменяем фон цветом канала.
    const bool active = level > COLOR_MUSIC_THRESHOLD;
    const uint32_t color = active ? channel_colors[band] : background;
    const uint8_t brightness = active ? level : backgroundBrightness;
    for (int i = band; i < NUM_LEDS; i += NUM_BANDS)
      strip.setPixelColor(i, color, brightness);
  }
}

//****************************************************************************************
// --- Настройки стробоскопа ---
//****************************************************************************************
// Справа налево выбираем каналы 1–8. Например, 0b00000101 — первый и третий.
#define BEAT_CHANNELS   0b00000111 // Маска 1–255, сейчас слушаем первые три канала.
#define BEAT_HISTORY_MS 100        // История за 4–2000 мс, шаг 4 мс.
#define BEAT_THRESHOLD  25         // Минимальный рост над средним, 1–255.
#define BEAT_MIN_LEVEL  40         // Минимальный уровень энергии, 0–255.
#define BEAT_PAUSE_MS   120        // Пауза между ударами, 0–65535 мс, округляем вверх до шага анализа.
#define STROBE_FLASH_ENABLED 0 // 0 — только фон, 1 — фон с белыми вспышками.
#define STROBE_FLASH_MS 40  // Белая вспышка, мс. Отсчитываем от первого белого кадра.
#define STROBE_DECAY_MS 160 // Полный спад фона, мс. Шаг 4 мс, 0 отключает спад.
static_assert(STROBE_FLASH_ENABLED == 0 || STROBE_FLASH_ENABLED == 1);
#define STROBE_BASE_PERCENT 100 // Доля уровня RMS для яркости фона, 0–100%.
#define STROBE_THRESHOLD    0   // Порог RMS после спада, 0–255. До порога оставляем яркость из меню.
static_assert(STROBE_FLASH_MS > 0 && STROBE_DECAY_MS >= 0);
static_assert(STROBE_BASE_PERCENT >= 0 && STROBE_BASE_PERCENT <= 100);
static_assert(STROBE_THRESHOLD >= 0 && STROBE_THRESHOLD <= 255);
static Analyzer::BeatDetector<BEAT_CHANNELS, BEAT_HISTORY_MS, BEAT_THRESHOLD,
                              BEAT_MIN_LEVEL, BEAT_PAUSE_MS> strobeBeat;
static uint32_t flashStarted;
static bool flashActive;
static float strobeLevel;

//****************************************************************************************
// --- Обновляем яркость фона каждые 4 мс, в том числе во время вспышки ---
//****************************************************************************************
static void updateStrobeBackground(uint8_t rms) {
  constexpr float drop = STROBE_DECAY_MS ? 255.f * Analyzer::beatStepMs / STROBE_DECAY_MS : 255.f;
  strobeLevel = fmaxf(rms, strobeLevel - drop);
}

//****************************************************************************************
// --- Гасим вспышку и настраиваем спад фона ---
//****************************************************************************************
static void resetStrobe() {
  flashActive = false;
  strobeLevel = 0;
}

//****************************************************************************************
// --- Эффект «Стробоскоп» ---
//****************************************************************************************
void effect_Stroboscope() {
  const uint32_t now = millis();
  if (strobeBeat.getBeat()) {
    flashStarted = now;
    flashActive = true;
  }
  if (STROBE_FLASH_ENABLED && flashActive && now - flashStarted < STROBE_FLASH_MS) {
    strip.fill(WHITE);
    return;
  }
  flashActive = false;
  // После вспышки возвращаемся к текущей громкости. Яркость из меню задаёт минимум.
  const uint8_t level = lroundf(strobeLevel);
  const uint8_t music = level > STROBE_THRESHOLD ? (level * STROBE_BASE_PERCENT + 50) / 100 : 0;
  const uint8_t brightness = std::max(music, backgroundBrightness);
  strip.fillColor(backgr_colors[ledSettings.backgroundColor], brightness);
}

//****************************************************************************************
// --- Настройки VU-метра ---
//****************************************************************************************
#define VU_SENSITIVITY 125    // Чувствительность VU-метра, 50…300 %. При 100 % оставляем исходный уровень RMS.
#define VU_REPEATS 2          // Число шкал на ленте, 1…30 при минимальной длине 60.
#define VU_DECAY_MS 320       // Спад шкалы от 255 до 0, мс. При 0 повторяем RMS.
#define VU_PEAK_HOLD_MS 300   // Удержание максимума, мс. При 0 отключаем отметку.
#define VU_PEAK_DECAY_MS 320  // Спад отметки от 255 до 0, мс. При 0 сразу возвращаем к шкале.
#define VU_PEAK_COLOR WHITE   // Цвет отметки за пределами градиента.
static_assert(VU_SENSITIVITY >= 50 && VU_SENSITIVITY <= 300);
static_assert(VU_REPEATS >= 1 && VU_REPEATS <= 30);
static_assert(VU_DECAY_MS >= 0 && VU_PEAK_HOLD_MS >= 0 && VU_PEAK_DECAY_MS >= 0);

// При сборке учитываем чувствительность в коэффициенте RMS до округления уровня.
constexpr float vuRmsScale = Analyzer::rmsScale * (VU_SENSITIVITY / 100.f);

static struct {
  float level, peak;
  uint32_t holdMs;
  uint8_t maximum;
} vu;

//****************************************************************************************
// --- Геометрия шкал VU-метра в пикселях ---
//****************************************************************************************
static uint16_t vuHalfSegment;
static uint16_t vuCenters[VU_REPEATS];

//****************************************************************************************
// --- Инициализация шкал VU-метра при запуске ---
//****************************************************************************************
static void setupVuGeometry(uint16_t numLeds) {
  // Длину ленты меняем с перезагрузкой, поэтому центры рассчитываем один раз.
  const int segmentLength = numLeds / VU_REPEATS;
  vuHalfSegment = segmentLength / 2;
  for (int r = 0; r < VU_REPEATS; ++r)
    vuCenters[r] = r * segmentLength + vuHalfSegment;
}

//****************************************************************************************
// --- Обновление шкалы и отметки по общей громкости каждые 4 мс ---
//****************************************************************************************
static void updateVu(uint8_t rms) {
  constexpr int step = Analyzer::beatStepMs;
  constexpr float drop = VU_DECAY_MS ? 255.f * step / VU_DECAY_MS : 255.f;
  constexpr float peakDrop = VU_PEAK_DECAY_MS ? 255.f * step / VU_PEAK_DECAY_MS : 255.f;
  vu.level = fmaxf(rms, vu.level - drop);
  // Пока RMT передаёт кадр, сохраняем даже короткий всплеск RMS.
  vu.maximum = std::max(vu.maximum, (uint8_t)lroundf(vu.level));
  if (VU_PEAK_HOLD_MS == 0) return;
  if (rms >= vu.peak) {
    vu.peak = rms;
    vu.holdMs = VU_PEAK_HOLD_MS;
  } else if (vu.holdMs >= step) {
    vu.holdMs -= step;
  } else {
    vu.holdMs = 0;
    vu.peak = fmaxf(vu.level, vu.peak - peakDrop);
  }
}

//****************************************************************************************
// --- Эффект «VU-метр». Раскрываем плавающий градиент от центра каждой шкалы ---
//****************************************************************************************
void effect_VuMeter_Gradient() {
    const uint8_t max_level = vu.maximum;

    // Переводим уровень 0…255 в длину половины шкалы.
    const int displayLength = map(max_level, 0, 255, 0, vuHalfSegment);
    const int peakLength = map(lroundf(vu.peak), 0, 255, 0, vuHalfSegment);

    // Поверх фона рисуем заполненную часть шкалы.

    for (const uint16_t centerPixel : vuCenters) {
        // Рисуем правую половину градиента
        strip.rainbowStatic(
            centerPixel,        // Начальный пиксель
            displayLength,      // Текущая "видимая" длина
            false,              // Направление: вперед
            255,                // Яркость
            170,                // Начальный тон (бирюзовый)
            0                   // Конечный тон (красный)
        );

        // Рисуем левую половину градиента
        strip.rainbowStatic(
            centerPixel,    // Начальный пиксель
            displayLength,      // Текущая "видимая" длина
            true,               // Направление: назад
            255,                // Яркость
            170,                // Начальный тон (бирюзовый)
            0                   // Конечный тон (красный)
        );

        // Обе половины начинаются с одного пикселя. Не перекрываем край градиента.
        if (peakLength > displayLength) {
            const int offset = peakLength - 1;
            strip.setPixelColor(centerPixel + offset, VU_PEAK_COLOR, 255);
            if (offset) strip.setPixelColor(centerPixel - offset, VU_PEAK_COLOR, 255);
        }
    }
}

//****************************************************************************************
// --- Настройки эффекта «Живые искры» ---
//****************************************************************************************
#define N_SPARKS 30             // Число одновременно летящих пар, 1…300.
#define SPARK_MIN_LEVEL 80      // Минимальный пик канала, 0…255.
#define SPARK_MIN_RISE 30       // Минимальный прирост пика за 4 мс, 1…255.
#define SPARK_TAIL 3            // Длина хвоста, 0…30 пикселей. При 0 хвост отключаем.
#define SPARK_SPEED_BONUS 25    // Прибавка к скорости при максимальном пике, 0…255 пикселей/с.
// Скорости каналов 1…8, 1…255 пикселей/с. Бас движется медленнее высоких частот.
constexpr uint8_t sparkSpeed[NUM_BANDS] = {20, 25, 30, 40, 45, 50, 55, 60};
static_assert(N_SPARKS >= 1 && N_SPARKS <= 300);
static_assert(SPARK_MIN_LEVEL >= 0 && SPARK_MIN_LEVEL <= 255);
static_assert(SPARK_MIN_RISE >= 1 && SPARK_MIN_RISE <= 255);
static_assert(SPARK_TAIL >= 0 && SPARK_TAIL <= 30);
static_assert(SPARK_SPEED_BONUS >= 0 && SPARK_SPEED_BONUS <= 255);

//****************************************************************************************
// --- Состояние пар искр и пиков восьми каналов ---
//****************************************************************************************
struct Spark {
  uint32_t started;
  uint16_t speed;
  uint8_t band;
  uint8_t level; // При нуле место свободно.
};
static Spark sparks[N_SPARKS];
static uint8_t sparkPrevious[NUM_BANDS], sparkPending[NUM_BANDS];
static bool sparksRunning;
static int sparkLeft, sparkRight, sparkRadius;

//****************************************************************************************
// --- Инициализация эффекта «Живые искры» по длине ленты ---
//****************************************************************************************
static void setupSparkGeometry(int count) {
  // При нечётной длине обе искры начинаем с общего центрального пикселя.
  sparkLeft = (count - 1) / 2;
  sparkRight = count / 2;
  sparkRadius = sparkLeft;
}

//****************************************************************************************
// --- Сброс искр при выходе из эффекта и перезапуске анализа ---
//****************************************************************************************
static void resetSparks() {
  memset(sparks, 0, sizeof(sparks));
  memset(sparkPending, 0, sizeof(sparkPending));
  sparksRunning = false;
}

//****************************************************************************************
// --- Отбор пиков для искр каждые 4 мс ---
//****************************************************************************************
static void collectSparkPeaks(const uint8_t *peak, uint8_t rebase) {
  for (int i = 0; i < NUM_BANDS; ++i) {
    // После смены масштаба запоминаем первый уровень без запуска искры.
    if (!sparksRunning || (rebase & (1u << i))) sparkPending[i] = 0;
    else if (peak[i] >= SPARK_MIN_LEVEL && peak[i] - sparkPrevious[i] >= SPARK_MIN_RISE) {
      // Пока RMT занят, сохраняем самый сильный подходящий пик каждой полосы.
      sparkPending[i] = std::max(sparkPending[i], peak[i]);
    }
    sparkPrevious[i] = peak[i];
  }
  sparksRunning = true;
}

//****************************************************************************************
// --- Запуск пар искр по пикам каналов перед отправкой кадра ---
//****************************************************************************************
static void spawnSparks(uint32_t now) {
  int slot = 0;
  for (int i = 0; i < NUM_BANDS; ++i) {
    const uint8_t level = sparkPending[i];
    if (!level) continue;
    sparkPending[i] = 0;
    while (slot < N_SPARKS && sparks[slot].level) ++slot;
    if (slot == N_SPARKS) continue;
    Spark &s = sparks[slot++];
    s.started = now;
    s.band = i;
    s.level = level;
    s.speed = sparkSpeed[i] + (level * SPARK_SPEED_BONUS + 127) / 255;
  }
}

//****************************************************************************************
// --- Живые искры с затухающим хвостом от центра к краям ---
//****************************************************************************************
static void effectSparks() {
  const uint32_t now = millis();
  spawnSparks(now);
  // При пересечении оставляем более яркую искру. Хвост не перекрывает яркую точку.
  static uint8_t brightest[(MAX_LEDS + 1) / 2];
  memset(brightest, 0, sparkRadius + 1);
  for (auto &s : sparks) {
    if (!s.level) continue;
    // Отсчитываем путь по времени, чтобы скорость не зависела от частоты кадров.
    const int pos = (now - s.started) * s.speed / 1000;
    if (pos > sparkRadius + SPARK_TAIL) {
      s.level = 0;
      continue;
    }
    for (int t = 0; t <= SPARK_TAIL && t <= pos; ++t) {
      const int distance = pos - t;
      if (distance > sparkRadius) continue;
      // К краю оставляем около 12 % начальной яркости. Хвост гасим по длине.
      const int fade = 255 - 225 * distance / sparkRadius;
      const uint8_t light = s.level * fade * (SPARK_TAIL + 1 - t) / (255 * (SPARK_TAIL + 1));
      if (light <= brightest[distance]) continue;
      brightest[distance] = light;
      strip.setPixelColor(sparkLeft - distance, channel_colors[s.band], light);
      strip.setPixelColor(sparkRight + distance, channel_colors[s.band], light);
    }
  }
}

//****************************************************************************************
// --- Зажигаем звёзды в случайных точках ленты ---
//****************************************************************************************
void spawnStars(BandData* band_data) {
  const uint8_t SPAWN_THRESHOLD = 40; // Порог атаки для рождения звезды

  for (int i = 0; i < NUM_BANDS; i++) {
    if (band_data[i].isNewPeak && band_data[i].attack > SPAWN_THRESHOLD) {

      // На один пик в полосе зажигаем одну звезду.
      for (int j = 0; j < MAX_STARS; j++) {
        if (!starPool[j].active) {
          starPool[j].active = true;
          starPool[j].position = random(NUM_LEDS);
          // Зажигаем звезду с полной яркостью.
          starPool[j].brightness = 255;
          starPool[j].color = channel_colors[i];

          break;
        }
      }
    }
  }
}

//****************************************************************************************
// --- Эффект «Звёзды». Отрисовка и плавное гашение ---
//****************************************************************************************
void effect_Stars() {

  const int FADE_SPEED = 5; // Скорость затухания (чем больше, тем быстрее)

  for (int i = 0; i < MAX_STARS; i++) {
    if (starPool[i].active) {

      // Рисуем звезду поверх фона.
      strip.setPixelColor(starPool[i].position, starPool[i].color, starPool[i].brightness);

      // Уменьшаем яркость к следующему кадру.
      if (starPool[i].brightness > FADE_SPEED) {
        starPool[i].brightness -= FADE_SPEED;
      } else {
        starPool[i].brightness = 0; // Погасла
      }

      // Освобождаем место для следующей звезды.
      if (starPool[i].brightness == 0) {
        starPool[i].active = false;
      }
    }
  }
}
