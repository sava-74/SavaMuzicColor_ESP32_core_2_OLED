#pragma once
#include <esp_adc/adc_continuous.h>
#include <algorithm>

//****************************************************************************************
// --- Настройки звука и пороги шума в EEPROM ---
//****************************************************************************************
// Переводим настройки с шагом 3 дБ в множители амплитуды от −18 до +24 дБ.
constexpr float gainFactors[] = {
  0.12589254f, 0.17782794f, 0.25118864f, 0.35481339f, 0.50118723f, 0.70794578f,
  1.f, 1.41253754f, 1.99526231f, 2.81838293f, 3.98107171f, 5.62341325f,
  7.94328235f, 11.22018454f, 15.84893192f
};
// Кнопкой «+» повышаем чувствительность. Каждые две ступени вдвое сужаем диапазон.
constexpr float upperLimit[] = {
  2048.f, 1448.1547f, 1024.f, 724.07734f, 512.f, 362.03867f, 256.f,
  181.01934f, 128.f, 90.50967f, 64.f, 45.25483f, 32.f
};

//****************************************************************************************
// --- Округление уровня для ленты и OLED ---
//****************************************************************************************
static uint8_t outputLevel(float value) {
  return lroundf(constrain(value, 0.f, 255.f));
}

struct AudioSettings {
  uint32_t key = 0x4C494E01; // Версия 1 линейных порогов.
  uint8_t view = 1;          // OLED: 1 — пик, 2 — энергия.
  uint8_t rate = 4;          // Индекс спада ленты, 0…5.
  uint8_t enabled = 0;
  uint8_t calibrated = 0;    // Все 17 порогов измеряем вместе.
  float threshold[2][8] = {}; // Пик и энергия без коррекции, ед. АЦП.
  float rmsNoise = 0;         // Общий шум до коррекции, ед. АЦП.
  int8_t gainDb[8] = {-6, -6, -6, -3, 0, 3, 9, 12}; // −18…+18 дБ, шаг 3 дБ.
  uint8_t rangeStep[8] = {6, 6, 6, 6, 6, 6, 6, 6}; // 0…12, середина — 256 ед. АЦП.
  uint8_t correctionDb[8] = {3, 3, 3, 3, 3, 3, 3, 3}; // 0…24 дБ, шаг 3 дБ.

  //****************************************************************************************
  // --- Сравнение настроек перед записью ---
  //****************************************************************************************
  bool operator==(const AudioSettings&) const = default;

  //****************************************************************************************
  // --- Коррекция измеренного шума полосы ---
  //****************************************************************************************
  float openingLimit(int mode, int band) const {
    return threshold[mode][band] * gainFactors[6 + correctionDb[band] / 3];
  }

  //****************************************************************************************
  // --- Усиление и пересчёт диапазона полосы в шкалу 0…255 ---
  //****************************************************************************************
  float bandScale(int band) const {
    return gainFactors[6 + gainDb[band] / 3] * 255.f / upperLimit[rangeStep[band]];
  }
};
static_assert(sizeof(AudioSettings) == 100);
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
#define RMS_NOISE_CORRECTION_DB 3 // 0…24 дБ, шаг 3 дБ.
#define RMS_GAIN_DB             0 // −18…+18 дБ, шаг 3 дБ.
#define RMS_RANGE_ADC         600 // Верхняя граница после усиления, ед. АЦП, больше нуля.
static_assert(RMS_RANGE_ADC > 0);
static_assert(RMS_GAIN_DB >= -18 && RMS_GAIN_DB <= 18 && RMS_GAIN_DB % 3 == 0);
static_assert(RMS_NOISE_CORRECTION_DB >= 0 && RMS_NOISE_CORRECTION_DB <= 24 &&
              RMS_NOISE_CORRECTION_DB % 3 == 0);
constexpr float rmsScale = gainFactors[6 + RMS_GAIN_DB / 3] * 255.f / RMS_RANGE_ADC;
static bool needRms;
static float rmsValue, heldRms;

//****************************************************************************************
// --- Расчёт пика и энергии полосы в единицах АЦП ---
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
    if constexpr (peak) currentMusic.peak[b] = sqrtf(maxPower * powerScale);
    if constexpr (energy) currentMusic.energy[b] = sqrtf(sumPower * powerScale / 1.5f);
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
// Храним дробные амплитуды вне стека задачи. За 6 с получаем 150 максимумов по 40 мс.
struct MusicGate {
  static constexpr int count = 150;
  float noise[2][8][count];
  float rmsNoise[count];
  float limit[2][8], rmsLimit, scale[8];

  //****************************************************************************************
  // --- Подготовка порогов и коэффициентов при настройке и после замера ---
  //****************************************************************************************
  void prepare() {
    const bool filter = audio.enabled && audio.calibrated;
    rmsLimit = filter ? audio.rmsNoise * gainFactors[6 + RMS_NOISE_CORRECTION_DB / 3] : 0.f;
    for (int i = 0; i < 8; ++i) {
      scale[i] = audio.bandScale(i);
      for (int m = 0; m < 2; ++m)
        limit[m][i] = filter ? audio.openingLimit(m, i) : 0.f;
    }
  }

  int collected = 0;

  //****************************************************************************************
  // --- Запись уровней шума и расчёт порогов ---
  //****************************************************************************************
  void learn(const MusicFrame &frame, float rms) {
    rmsNoise[collected] = rms;
    for (int b = 0; b < 8; ++b) {
      noise[0][b][collected] = frame.peak[b];
      noise[1][b][collected] = frame.energy[b];
    }
    if (++collected != count) return;
    std::sort(rmsNoise, rmsNoise + count);
    audio.rmsNoise = rmsNoise[142];
    for (int m = 0; m < 2; ++m) {
      for (int b = 0; b < 8; ++b) {
        auto values = noise[m][b];
        std::sort(values, values+count);
        // 143-е из 150 значений — 95-й процентиль. Запас учитываем при подготовке порогов.
        audio.threshold[m][b] = values[142];
      }
    }
  }

  //****************************************************************************************
  // --- Проверяем общий шум до усиления и переводим RMS в шкалу 0–255 ---
  //****************************************************************************************
  uint8_t rmsLevel(float value, float factor) const {
    return outputLevel(fmaxf(0.f, value - rmsLimit) * factor);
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
  ready = xQueueCreate(DEPTH, sizeof(uint32_t));
  check(ready ? ESP_OK : ESP_ERR_NO_MEM, "queue");
  check(dsps_fft2r_init_fc32(nullptr, N), "FFT init");
  float weights = 0;
  for (int i = 0; i < N; ++i) {
    hann[i] = 0.5f - 0.5f*cosf(2.0f*PI*i/N);
    weights += hann[i];
  }
  // Учитываем односторонний спектр, сумму окна Ханна и амплитуду АЦП 2048.
  const float scale = 2.0f / weights;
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
  // Берём среднюю мощность до окна Ханна и возвращаемся к амплитуде в единицах АЦП.
  if constexpr (measureRms) rmsValue = sqrtf(power / N);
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
// --- Сброс истории атак ---
//****************************************************************************************
static void resetLevels() {
  memset(previous, 0, sizeof(previous));
}

//****************************************************************************************
// --- Замер фонового шума за 6 секунд ---
//****************************************************************************************
// За каждые 40 мс выбираем максимумы из десяти окон FFT.
// Обновляем пороги после 150 таких замеров.
static bool learnBlock() {
  if (!musicSteps) heldMusic = currentMusic;
  heldRms = musicSteps ? fmaxf(heldRms, rmsValue) : rmsValue;
  for (int b = 0; b < 8; ++b) {
    heldMusic.peak[b] = fmaxf(heldMusic.peak[b], currentMusic.peak[b]);
    heldMusic.energy[b] = fmaxf(heldMusic.energy[b], currentMusic.energy[b]);
  }

  if (++musicSteps < 10) return false;
  musicSteps = 0;
  gate.learn(heldMusic, heldRms);
  if (gate.collected < MusicGate::count) return false;
  audio.enabled = audio.calibrated = 1;
  gate.prepare();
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
static uint8_t applySettings(int mode, int band, float value) {
  return outputLevel(fmaxf(0.f, value - gate.limit[mode][band]) * gate.scale[band]);
}

//****************************************************************************************
// --- Рассчитываем уровни для ленты и OLED, отслеживаем рост пика ---
//****************************************************************************************
static void update(AudioLevels &levels, bool *peaks, float rmsFactor) {
  if (needRms) levels.rms = gate.rmsLevel(rmsValue, rmsFactor);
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
