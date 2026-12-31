#pragma once
#include <esp_adc/adc_continuous.h>
#include <algorithm>

//****************************************************************************************
// --- Настройки звука и пороги шума в EEPROM ---
//****************************************************************************************
// С адреса 24 храним настройки звука и пороги каждой полосы.
// Метку и порог RMS размещаем в прежних байтах выравнивания.
constexpr uint8_t RMS_KEY = 0xA7;
struct AudioSettings {
  // Сравнение по полям включает оба набора порогов всех восьми полос.
  bool operator==(const AudioSettings&) const = default;
  uint32_t key = 0x53415631;
  int8_t legacyGain = 0;      // Прежнее общее усиление для чтения старой EEPROM
  uint8_t view = 1;           // OLED: 1 — пик, 2 — энергия.
  uint8_t rate = 4;           // Сохранённый индекс спада ленты (0…5). Меню OLED его не меняет.
  uint8_t enabled = 0;
  uint8_t calibrated = 0;
  uint8_t rmsKey = 0;
  int16_t threshold[2][8] = {}; // Фон до прибавки запаса, десятые доли дБFS.
  int16_t rmsNoise = 0;         // Фон RMS без коррекции, десятые доли дБFS.
  // Первые 44 байта сохраняем на прежних местах. Новые поля идут после порогов.
  uint32_t bandsKey = 0x53423801;
  int8_t gainDb[8] = {-12, -12, -9, -6, 0, 3, 9, 12};  // Усиление каждой полосы, −18…+18 дБ.
  uint8_t spanDb[8] = {30, 30, 30, 30, 30, 30, 30, 30}; // 50 % на шкале диапазона.
  uint8_t correctionDb[8] = {12, 12, 12, 12, 12, 12, 12, 12}; // Запас 0…24 дБ с шагом 3 дБ.

  //****************************************************************************************
  // --- Порог открытия в десятых долях дБFS ---
  //****************************************************************************************
  int openingLimit(int mode, int band) const {
    return threshold[mode][band] + 10 * correctionDb[band];
  }
  //****************************************************************************************
  // --- Высота полосы на основном экране и при замере шума ---
  //****************************************************************************************
  uint8_t bandLevel(int band, float db) const {
    // При усилении 0 дБ отсчитываем от −48 дБFS до верхней границы полосы.
    const float span = spanDb[band];
    const float h = constrain(db + gainDb[band] + 48, 0.f, span);
    return lroundf(h * (255.f / span));
  }
};
static_assert(sizeof(AudioSettings) == 72 && offsetof(AudioSettings, rmsKey) == 9);
static_assert(offsetof(AudioSettings, threshold) == 10 && offsetof(AudioSettings, rmsNoise) == 42);
static_assert(offsetof(AudioSettings, bandsKey) == 44 && offsetof(AudioSettings, correctionDb) == 64);
constexpr int releaseMs[] = {0, 80, 160, 320, 640, 960};

//****************************************************************************************
// --- ЯДРО 1. Анализ звука с микрофона ---
//****************************************************************************************
namespace Analyzer {
static AudioSettings audio; // Копия параметров только для ядра 1.
// GPIO39, ESP32, Arduino-ESP32 4.0.0. Окно 16 мс, шаг 4 мс.
// В буфере DMA помещается 12 порций по 128 отсчётов.
constexpr int N = 512, HOP = 128, FS = 32000, DEPTH = 12;
constexpr int BYTES = HOP * SOC_ADC_DIGI_RESULT_BYTES;
static adc_continuous_handle_t adc;
static QueueHandle_t ready;
static volatile uint32_t lostMarks, overflows;
alignas(4) static uint8_t raw[BYTES];
static adc_continuous_data_t samples[HOP];
static uint16_t signalData[N];
alignas(16) static float fft[2*N];
static float hann[N], powerScale;

//****************************************************************************************
// --- Границы восьми частотных полос ---
//****************************************************************************************
// Верхнюю границу включаем в полосу. Следующую полосу начинаем со следующего бина.
// 250, 500, 1000, 2000, 3000, 5000, 8000, 12000 Гц при шаге 62,5 Гц.
constexpr int musicLast[] = {4, 8, 16, 32, 48, 80, 128, 192};
// Бин 192 соответствует 12 кГц при частоте выборки 32 кГц.
constexpr int lastMusicBin = musicLast[sizeof(musicLast) / sizeof(musicLast[0]) - 1];
static_assert(lastMusicBin < N/2, "Music bands must stay below Nyquist");
//****************************************************************************************
// --- Пик и энергия по каждой полосе ---
//****************************************************************************************
struct MusicFrame {
  float peak[8], energy[8];
};

static MusicFrame currentMusic, heldMusic;
static int musicSteps;
static bool learning;
static bool needEnergy;

//****************************************************************************************
// --- Общая громкость RMS до частотного анализа ---
//****************************************************************************************
#define RMS_NOISE_CORRECTION_DB 12 // Запас над измеренным шумом, дБ.
#define RMS_GAIN_DB              0 // Усиление после шумопорога, дБ.
#define RMS_RANGE_DB            30 // Ширина шкалы от −48 дБFS, дБ.
static_assert(RMS_RANGE_DB > 0);
static bool needRms;
static float rmsDb, heldRmsDb;

//****************************************************************************************
// --- Расчёт пика и энергии полосы в дБFS ---
//****************************************************************************************
// Из комплексных бинов FFT берём мощность Re² + Im². Бин 0 пропускаем.
// Нормируем максимум и сумму один раз на полосу.
// После окна Ханна тон в центре бина даёт суммарную мощность
// 1 + 0,25 + 0,25 = 1,5, если все три бина попали в полосу.
// Делим сумму на 1,5, чтобы для такого тона пик и энергия совпадали.
template<bool peak, bool energy>
static void measureBands() {
  int k = 1;
  for (int b = 0; b < 8; ++b) {
    float maxPower = 0, sumPower = 0;
    for (; k <= musicLast[b]; ++k) {
      const float re = fft[2*k], im = fft[2*k+1];
      const float power = re*re + im*im;
      if constexpr (peak) maxPower = fmaxf(maxPower, power);
      if constexpr (energy) sumPower += power;
    }
    if constexpr (peak) currentMusic.peak[b] = 10*log10f(fmaxf(maxPower * powerScale, 1e-12f));
    if constexpr (energy) currentMusic.energy[b] = 10*log10f(fmaxf(sumPower * powerScale / 1.5f, 1e-12f));
  }
}

//****************************************************************************************
// --- Выбор расчёта перед обходом бинов FFT ---
//****************************************************************************************
static void measureMusic() {
  // Для OLED, эффекта и замера шума собираем энергию за тот же проход.
  if (learning || needEnergy) measureBands<true, true>();
  else measureBands<true, false>();
}

//****************************************************************************************
// --- Калибровка и фильтрация фонового шума ---
//****************************************************************************************
// Собираем по 150 значений для каждой полосы в обоих режимах.
// Храним уровни в десятых долях дБFS вне стека задачи.
struct MusicGate {
  static constexpr int count = 150;
  int16_t noise[2][8][count];
  int16_t rmsNoise[count];
  bool rmsOpen = false;
  bool opened[2][8];
  bool enabled = false;
  int collected = 0;

  //****************************************************************************************
  // --- Запись уровней шума и расчёт порогов ---
  //****************************************************************************************
  void learn(const MusicFrame &frame, float rms) {
    rmsNoise[collected] = lroundf(10 * rms);
    for (int b = 0; b < 8; ++b) {
      noise[0][b][collected] = lroundf(10*frame.peak[b]);
      noise[1][b][collected] = lroundf(10*frame.energy[b]);
    }
    if (++collected != count) return;
    std::sort(rmsNoise, rmsNoise + count);
    audio.rmsNoise = rmsNoise[142];
    audio.rmsKey = RMS_KEY;
    for (int m = 0; m < 2; ++m) {
      for (int b = 0; b < 8; ++b) {
        auto values = noise[m][b];
        std::sort(values, values+count);
        // 143-е из 150 значений — 95-й процентиль. Запас учитываем при открытии полосы.
        audio.threshold[m][b] = values[142];
      }
    }
  }

  //****************************************************************************************
  // --- Проверяем общий шум до усиления и переводим RMS в шкалу 0–255 ---
  //****************************************************************************************
  uint8_t rmsLevel(float db) {
    if (enabled) {
      // После обновления со старой записи ждём первого замера общего шума.
      if (audio.rmsKey != RMS_KEY) return 0;
      const int limit = audio.rmsNoise + 10 * RMS_NOISE_CORRECTION_DB - (rmsOpen ? 30 : 0);
      rmsOpen = lroundf(db * 10) >= limit;
      if (!rmsOpen) return 0;
    }
    const float h = constrain(db + RMS_GAIN_DB + 48.f, 0.f, float(RMS_RANGE_DB));
    return lroundf(h * (255.f / RMS_RANGE_DB));
  }

  //****************************************************************************************
  // --- Проверка уровня полосы с гистерезисом 3 дБ ---
  //****************************************************************************************
  bool pass(int m, int b, float db) {
    if (!enabled) return true;
    // Закрываем на 3 дБ ниже порога открытия, чтобы не было дрожания.
    const int limit = audio.openingLimit(m, b) - (opened[m][b] ? 30 : 0);
    opened[m][b] = lroundf(db*10) >= limit;
    return opened[m][b];
  }
};

static MusicGate gate;
static uint8_t previous[8];
// На первом кадре после смены настроек запоминаем уровни изменённых полос.
// Со следующего кадра снова проверяем прирост уровня.
static uint8_t rebase;  // По одному биту на полосу, от младшего к старшему.

//****************************************************************************************
// --- Включение и отключение шумоподавления ---
//****************************************************************************************
static void restartScale() {
  gate.rmsOpen = false;
  // Обе шкалы начинаем с полного порога без гистерезиса.
  memset(gate.opened, 0, sizeof(gate.opened));
  rebase = 0xFF;
}

//****************************************************************************************
// --- Прерывание по готовности очередных 128 отсчётов АЦП ---
//****************************************************************************************
// В прерывании передаём в очередь время готовности блока в мкс.
// Отсчёты читаем в основном цикле на ядре 1.
static bool IRAM_ATTR onFrame(adc_continuous_handle_t, const adc_continuous_evt_data_t *, void *) {
  uint32_t stamp = (uint32_t)esp_timer_get_time();
  BaseType_t wake = pdFALSE;
  if (xQueueSendFromISR(ready, &stamp, &wake) != pdTRUE) lostMarks = lostMarks + 1;
  return wake == pdTRUE;
}

//****************************************************************************************
// --- Подсчёт переполнений буфера DMA ---
//****************************************************************************************
static bool IRAM_ATTR onOverflow(adc_continuous_handle_t, const adc_continuous_evt_data_t *, void *) {
  overflows = overflows + 1;
  return false;
}

//****************************************************************************************
// --- Остановка задачи при ошибке настройки или управления ---
//****************************************************************************************
static void check(esp_err_t err, const char *where) {
  if (err == ESP_OK) return;
#if SAVA_SERIAL
  Serial.printf("STOP %s: %s\n", where, esp_err_to_name(err));
#endif
  vTaskSuspend(nullptr);
}

//****************************************************************************************
// --- Настройка АЦП, DMA и окна Ханна ---
//****************************************************************************************
static void initAudio() {
  gate.enabled = audio.enabled;
  ready = xQueueCreate(DEPTH, sizeof(uint32_t));
  check(ready ? ESP_OK : ESP_ERR_NO_MEM, "queue");
  check(dsps_fft2r_init_fc32(nullptr, N), "FFT init");
  float weights = 0;
  for (int i = 0; i < N; ++i) {
    hann[i] = 0.5f - 0.5f*cosf(2.0f*PI*i/N);
    weights += hann[i];
  }
  // Учитываем односторонний спектр, сумму окна Ханна и амплитуду АЦП 2048.
  const float scale = 2.0f / (weights * 2048.0f);
  powerScale = scale * scale;

  // В Arduino-ESP32 4.0.0 формат данных DMA задаёт драйвер АЦП.
  adc_continuous_handle_cfg_t pool = {};
  pool.conv_frame_size = BYTES;
  pool.max_store_buf_size = DEPTH * BYTES;
  check(adc_continuous_new_handle(&pool, &adc), "DMA init");
  static adc_digi_pattern_config_t input = {};
  input.unit = ADC_UNIT_1;
  input.channel = ADC_CHANNEL_3;  // GPIO39, выход цепи C10 и делителя 20 кОм + 20 кОм
  input.bit_width = 12;
  input.atten = ADC_ATTEN_DB_12;
  adc_continuous_config_t mode = {};
  mode.pattern_num = 1;
  mode.adc_pattern = &input;
  mode.sample_freq_hz = FS;
  mode.conv_mode = ADC_CONV_SINGLE_UNIT_1;
  check(adc_continuous_config(adc, &mode), "ADC config");
  adc_continuous_evt_cbs_t events = {};
  events.on_conv_done = onFrame;
  events.on_pool_ovf = onOverflow;
  check(adc_continuous_register_event_callbacks(adc, &events, nullptr), "DMA events");
}

//****************************************************************************************
// --- Готовим FFT и по запросу считаем RMS до наложения окна Ханна ---
//****************************************************************************************
template<bool measureRms>
static void prepareSpectrum(float mean) {
  float power = 0;
  for (int i = 0; i < N; ++i) {
    const float sample = signalData[i] - mean;
    if constexpr (measureRms) power += sample * sample;
    fft[2*i] = sample * hann[i];
    fft[2*i+1] = 0;
  }
  // Для RMS в дБFS берём логарифм средней мощности относительно 2048².
  if constexpr (measureRms)
    rmsDb = 10.f * log10f(fmaxf(power / (N * 2048.f * 2048.f), 1e-12f));
}

//****************************************************************************************
// --- Чтение порции DMA и расчёт спектра ---
//****************************************************************************************
// Вычитаем среднее за 512 отсчётов и накладываем окно Ханна.
// Амплитуду нормируем по сумме коэффициентов окна.
static const char *processBlock() {
  uint32_t bytes = 0, count = 0;
  if (adc_continuous_read(adc, raw, BYTES, &bytes, 0) != ESP_OK || bytes != BYTES)
    return "read";
  if (adc_continuous_parse_data(adc, raw, bytes, samples, &count) != ESP_OK || count != HOP)
    return "parse";

  // Оставляем 384 отсчёта и дописываем 128 новых. На ESP32 соседние отсчёты DMA
  // идут парами в обратном порядке. Индекс i ^ 1 возвращает их на место до FFT.
  if (HOP < N) memmove(signalData, signalData+HOP, (N-HOP)*sizeof(uint16_t));
  for (int i = 0; i < HOP; ++i) {
    const auto &s = samples[i ^ 1];
    if (!s.valid || s.unit != ADC_UNIT_1 || s.channel != ADC_CHANNEL_3) return "channel";
    signalData[N-HOP+i] = s.raw_data;
  }
  uint32_t sum = 0;
  for (int i = 0; i < N; ++i) sum += signalData[i];
  float mean = (float)sum / N;
  if (learning || needRms) prepareSpectrum<true>(mean);
  else prepareSpectrum<false>(mean);
  if (dsps_fft2r_fc32(fft, N) != ESP_OK || dsps_bit_rev_fc32(fft, N) != ESP_OK)
    return "fft";
  measureMusic();
  return nullptr;
}

static bool running;
static int warmup;

//****************************************************************************************
// --- Остановка АЦП и очистка буферов ---
//****************************************************************************************
static void stopAudio() {
  if (running) {
    check(adc_continuous_stop(adc), "stop");
    check(adc_continuous_flush_pool(adc), "flush");
    running = false;
  }
  musicSteps = 0;
  memset(signalData, 0, sizeof(signalData));
}

//****************************************************************************************
// --- Запуск АЦП и ожидание полного окна FFT ---
//****************************************************************************************
// После запуска собираем 4 порции по 128 отсчётов. При пропуске данных
// начинаем заново, чтобы разрыв сигнала не дал ложный удар.
static bool nextBlock() {
  if (!running) {
    xQueueReset(ready);
    lostMarks = 0;
    overflows = 0;
    warmup = N/HOP - 1;
    check(adc_continuous_start(adc), "start");
    running = true;
  }
  uint32_t stamp;
  const char *error = xQueueReceive(ready, &stamp, pdMS_TO_TICKS(200)) == pdTRUE
                      ? processBlock() : "timeout";
  if (error || lostMarks || overflows) {
    stopAudio();
#if SAVA_PERF
    // Счётчики читаем после остановки, пока прерывание DMA их не изменяет.
    Perf::stats.ovf += overflows;
    Perf::stats.lost += lostMarks;
    ++Perf::stats.restarts;
#elif SAVA_SERIAL
    Serial.printf("DMA restart %s ovf=%lu lost=%lu\n", error ? error : "DMA",
                  (unsigned long)overflows, (unsigned long)lostMarks);
#endif
    return false;
  }
  if (warmup) { --warmup; return false; }
#if SAVA_PERF
  Perf::readyUs = stamp; // Время готовности именно этой порции в прерывании.
#endif
  return true;
}

//****************************************************************************************
// --- Сброс уровней, истории атак и состояния шумопорога ---
//****************************************************************************************
static void resetLevels() {
  gate.rmsOpen = false;
  memset(previous, 0, sizeof(previous));
  memset(gate.opened, 0, sizeof(gate.opened));
}

//****************************************************************************************
// --- Замер фонового шума за 6 секунд ---
//****************************************************************************************
// За каждые 40 мс выбираем максимумы из десяти окон FFT.
// Обновляем пороги после 150 таких замеров.
static bool learnBlock() {
  if (!musicSteps) heldMusic = currentMusic;
  heldRmsDb = musicSteps ? fmaxf(heldRmsDb, rmsDb) : rmsDb;
  for (int b = 0; b < 8; ++b) {
    heldMusic.peak[b] = fmaxf(heldMusic.peak[b], currentMusic.peak[b]);
    heldMusic.energy[b] = fmaxf(heldMusic.energy[b], currentMusic.energy[b]);
  }

  if (++musicSteps < 10) return false;
  musicSteps = 0;
  gate.learn(heldMusic, heldRmsDb);
  if (gate.collected < MusicGate::count) return false;
  audio.enabled = audio.calibrated = 1;
  gate.enabled = true;
  learning = false;
  resetLevels();
  // Первый уровень после калибровки запоминаем без срабатывания по пику.
  rebase = 0xFF;
  return true;
}

//****************************************************************************************
// --- Уровни восьми полос без сглаживания, 0–255 ---
//****************************************************************************************
struct AudioLevels {
  uint8_t rms;        // Общая громкость по запросу эффекта.
  uint8_t peak[8];
  uint8_t energy[8];  // Заполняем по запросу OLED или эффекта.
};

//****************************************************************************************
// --- Проверяем порог пика или энергии до усиления и пересчёта диапазона ---
//****************************************************************************************
static uint8_t applySettings(int mode, int band, float db) {
  return gate.pass(mode, band, db) ? audio.bandLevel(band, db) : 0;
}

//****************************************************************************************
// --- Рассчитываем уровни для ленты и OLED, отслеживаем рост пика ---
//****************************************************************************************
static void update(AudioLevels &levels, bool *peaks) {
  if (needRms) levels.rms = gate.rmsLevel(rmsDb);
  for (int i = 0; i < 8; ++i) {
    levels.peak[i] = applySettings(0, i, currentMusic.peak[i]);
    if (needEnergy) levels.energy[i] = applySettings(1, i, currentMusic.energy[i]);
    // После изменения шкалы запоминаем первый уровень без срабатывания по удару.
    peaks[i] = !(rebase & (1u << i)) && levels.peak[i] > previous[i]+25;
    previous[i] = levels.peak[i];
  }
  rebase = 0;
}
//****************************************************************************************
// --- Детектор удара по энергии выбранных полос ---
//****************************************************************************************
constexpr int beatStepMs = HOP * 1000 / FS;
template<int channels, int historyMs, int threshold, int minimum, int pauseMs>
struct BeatDetector {
  static constexpr int beatWindow = historyMs / beatStepMs;
  static constexpr int beatBands = __builtin_popcount(channels);
  static_assert(channels > 0 && channels <= 255);
  static_assert(beatWindow > 0 && historyMs <= 2000 && historyMs % beatStepMs == 0);
  static_assert(threshold > 0 && threshold <= 255);
  static_assert(minimum >= 0 && minimum <= 255);
  static_assert(pauseMs >= 0 && pauseMs <= 65535);

  uint8_t history[beatWindow];
  int sum, index, count, pause;
  bool wasAbove, pending;

  //****************************************************************************************
  // --- Начинаем замер заново при смене эффекта или шкалы ---
  //****************************************************************************************
  void resetBeat() {
    *this = {};
  }

  //****************************************************************************************
  // --- Определяем удар по энергии выбранных полос за очередные 4 мс ---
  //****************************************************************************************
  void updateBeat(const uint8_t *energy) {
    int total = 0;
    for (int i = 0; i < 8; ++i)
      if (channels & (1u << i)) total += energy[i];
    const int level = (total + beatBands / 2) / beatBands;
    if (pause) --pause;
    // Сравниваем с предыдущим окном до добавления текущего уровня.
    if (count == beatWindow) {
      const bool above = level >= minimum &&
                         (level - threshold) * beatWindow >= sum;
      if (above && !wasAbove && !pause) {
        pending = true;
        pause = (pauseMs + beatStepMs - 1) / beatStepMs;
      }
      wasAbove = above;
    } else {
      ++count;
    }
    sum += level - history[index];
    history[index] = level;
    if (++index == beatWindow) index = 0;
  }

  //****************************************************************************************
  // --- Сохраняем удар до готовности ленты и выдаём его один раз ---
  //****************************************************************************************
  bool getBeat() {
    const bool detected = pending;
    pending = false;
    return detected;
  }
};
} // namespace Analyzer
