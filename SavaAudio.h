#pragma once
#include <esp_adc/adc_continuous.h>
#include <algorithm>

// Параметры храним отдельно от прежних 24 байт EEPROM. Оба порога каждой
// полосы измеряются одновременно, переключение режима не требует новой тишины.
struct AudioSettings {
  // Сравнение по полям включает оба набора порогов всех восьми полос.
  bool operator==(const AudioSettings&) const = default;
  uint32_t key = 0x53415631;
  int8_t gain = 0;            // Прибавка после сравнения с фоном, дБ.
  uint8_t view = 1;           // 1 — пик, 2 — энергия для обоих выходов.
  uint8_t rate = 4;           // Индекс времени спада от полной высоты до нуля.
  uint8_t enabled = 0;
  uint8_t calibrated = 0;
  int16_t threshold[2][8] = {}; // Десятые доли дБFS.
};
constexpr int releaseMs[] = {0, 80, 160, 320, 640, 960};


namespace Analyzer {
static AudioSettings audio; // Копия параметров только для ядра 1.
// GPIO39, классический ESP32, Arduino-ESP32 4.0.0. Окно 16 мс,
// каждые 4 мс обновляем четверть. Пул вмещает 12 порций по 128 отсчётов.
constexpr int N = 512, HOP = 128, FS = 32000, DEPTH = 12;
constexpr int BYTES = HOP * SOC_ADC_DIGI_RESULT_BYTES;
static adc_continuous_handle_t adc;
static QueueHandle_t ready;
static volatile uint32_t lostMarks, overflows;
alignas(4) static uint8_t raw[BYTES];
static adc_continuous_data_t samples[HOP];
static uint16_t signalData[N];
alignas(16) static float fft[2*N];
static float hann[N], weights;
// Границы включительно. Каждый бин учитываем ровно один раз.
// 250, 500, 1000, 2000, 3000, 5000, 8000, 12000 Гц при шаге 62,5 Гц.
constexpr int musicLast[] = {4, 8, 16, 32, 48, 80, 128, 192};
// Последняя граница включительна. При 32 кГц и 512 точках бин 192 соответствует 12 кГц.
constexpr int lastMusicBin = musicLast[sizeof(musicLast) / sizeof(musicLast[0]) - 1];
static_assert(lastMusicBin < N/2, "Music bands must stay below Nyquist");
// Сохраняем прямую индексацию по номеру бина в measureMusic(). С учётом
// неиспользуемого нулевого элемента для диапазона до 12 кГц нужны 193 числа float.
static float magnitude[lastMusicBin + 1];
struct MusicFrame {
  float peak[8], energy[8];
};

static MusicFrame currentMusic, heldMusic;
static int musicSteps;

// Пик — максимальная амплитуда. Энергия — сумма квадратов амплитуд.
// Для периодического Ханна при нашей амплитудной нормировке синус в центре
// бина даёт 1 + 0,25 + 0,25 = 1,5 мощности, если все три бина в полосе.
// Поправка уравнивает такой тон в P и E. Деления на ширину полосы нет.
static void measureMusic(const float *spectrum) {
  int k = 1;
  for (int b = 0; b < 8; ++b) {
    float maxPower = 0, sumPower = 0;
    for (; k <= musicLast[b]; ++k) {
      const float power = spectrum[k]*spectrum[k];
      maxPower = fmaxf(maxPower, power);
      sumPower += power;
    }
    constexpr float full = 2048.0f*2048.0f;
    currentMusic.peak[b] = 10*log10f(fmaxf(maxPower/full, 1e-12f));
    currentMusic.energy[b] = 10*log10f(fmaxf(sumPower/(1.5f*full), 1e-12f));
  }
}
// Для каждой пары измеряем фон отдельно. Окно 150 кадров по 40 мс.
// Массив находится вне стека задачи. Храним десятые дБ, как в журнале COM.
struct MusicGate {
  static constexpr int count = 150;
  int16_t noise[2][8][count];
  int16_t threshold[2][8];
  bool opened[2][8];
  bool enabled = false;
  int collected = 0;

  void learn(const MusicFrame &frame) {
    for (int b = 0; b < 8; ++b) {
      noise[0][b][collected] = lroundf(10*frame.peak[b]);
      noise[1][b][collected] = lroundf(10*frame.energy[b]);
    }
    if (++collected != count) return;
    for (int m = 0; m < 2; ++m) {
      for (int b = 0; b < 8; ++b) {
        auto values = noise[m][b];
        std::sort(values, values+count);
        // 143-е из 150 значений — 95-й процентиль. Запас на открытие 3 дБ.
        threshold[m][b] = values[142]+30;
      }
    }
  }

  bool pass(int m, int b, float db) {
    if (!enabled) return true;
    // Закрываем на 3 дБ ниже порога открытия, чтобы не было дрожания.
    const int limit = threshold[m][b] - (opened[m][b] ? 30 : 0);
    opened[m][b] = lroundf(db*10) >= limit;
    return opened[m][b];
  }
};

static MusicGate gate;
static bool learning;
static float bars[8];
static uint8_t previous[8];
// Флаг ядра 1 сохраняем до обработки всех восьми полос, даже при паузе DMA.
// Первый отсчёт в новом масштабе задаёт базу сравнения для следующей атаки.
static bool rebase;

static void restartScale() {
  // Пик и энергия имеют разные уровни и отдельные пороги. За время работы
  // другого режима состояние открытых полос могло устареть. Начинаем с порога
  // открытия выбранного режима, не затрагивая сохранённые значения калибровки.
  auto &opened = gate.opened[audio.view == 2];
  memset(opened, 0, sizeof(opened));
  // После обнуления хвоста максимум в update() равен первому новому уровню.
  memset(bars, 0, sizeof(bars));
  rebase = true;
}

static void changeGain(int deltaDb) {
  // Шкала 0…255 соответствует 47 дБ. При снижении усиления сдвигаем вниз
  // и затухающий хвост. При повышении не усиливаем остаток уже прошедшего
  // звука. Новый сигнал поднимет уровень сам. Шумопорог работает до усиления.
  if (deltaDb < 0)
    for (float &bar : bars) bar = fmaxf(0.f, bar + deltaDb * (255.f / 47));
  rebase = true;
}

// Один владелец всех буферов — loop на ядре 1. В прерывании только
// сообщаем о готовности блока. При потере метки нельзя склеивать окна.
static bool IRAM_ATTR onFrame(adc_continuous_handle_t, const adc_continuous_evt_data_t *, void *) {
  uint32_t stamp = (uint32_t)esp_timer_get_time();
  BaseType_t wake = pdFALSE;
  if (xQueueSendFromISR(ready, &stamp, &wake) != pdTRUE) lostMarks = lostMarks + 1;
  return wake == pdTRUE;
}

static bool IRAM_ATTR onOverflow(adc_continuous_handle_t, const adc_continuous_evt_data_t *, void *) {
  overflows = overflows + 1;
  return false;
}

// Ошибка инициализации или управления драйвером останавливает тест.
static void check(esp_err_t err, const char *where) {
  if (err == ESP_OK) return;
#if SAVA_SERIAL
  Serial.printf("STOP %s: %s\n", where, esp_err_to_name(err));
#endif
  vTaskSuspend(nullptr);
}

static void initAudio() {
  gate.enabled = audio.enabled;
  memcpy(gate.threshold, audio.threshold, sizeof(gate.threshold));
  ready = xQueueCreate(DEPTH, sizeof(uint32_t));
  check(ready ? ESP_OK : ESP_ERR_NO_MEM, "queue");
  check(dsps_fft2r_init_fc32(nullptr, N), "FFT init");
  for (int i = 0; i < N; ++i) {
    hann[i] = 0.5f - 0.5f*cosf(2.0f*PI*i/N);
    weights += hann[i];
  }

  // Формат DMA выбирает сам драйвер ядра 4.0.0.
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

// Сначала восстанавливаем порядок отсчётов, затем удаляем постоянную
// составляющую каждого окна. Амплитуду компенсируем по сумме окна Ханна.
static const char *processBlock() {
  uint32_t bytes = 0, count = 0;
  if (adc_continuous_read(adc, raw, BYTES, &bytes, 0) != ESP_OK || bytes != BYTES)
    return "read";
  if (adc_continuous_parse_data(adc, raw, bytes, samples, &count) != ESP_OK || count != HOP)
    return "parse";

  // При перекрытии сдвигаем только сохранённую часть. В порядке PAIR
  // соседние 16-битные отсчёты ESP32 меняются местами до наложения окна.
  if (HOP < N) memmove(signalData, signalData+HOP, (N-HOP)*sizeof(uint16_t));
  for (int i = 0; i < HOP; ++i) {
    const auto &s = samples[i ^ 1];
    if (!s.valid || s.unit != ADC_UNIT_1 || s.channel != ADC_CHANNEL_3) return "channel";
    signalData[N-HOP+i] = s.raw_data;
  }
  uint32_t sum = 0;
  for (int i = 0; i < N; ++i) sum += signalData[i];
  float mean = (float)sum / N;
  for (int i = 0; i < N; ++i) {
    fft[2*i] = (signalData[i]-mean)*hann[i];
    fft[2*i+1] = 0;
  }
  if (dsps_fft2r_fc32(fft, N) != ESP_OK || dsps_bit_rev_fc32(fft, N) != ESP_OK)
    return "fft";
  // FFT и перестановка выполняются полностью. Для пика и энергии нужны только
  // модули бинов 1…192. Постоянную составляющую (бин 0) пропускаем, как и раньше.
  for (int k = 1; k <= lastMusicBin; ++k) {
    float re = fft[2*k], im = fft[2*k+1];
    magnitude[k] = 2.0f*sqrtf(re*re+im*im)/weights;
  }
  measureMusic(magnitude);
  return nullptr;
}

static bool running;
static int warmup;
static void stopAudio() {
  if (running) {
    check(adc_continuous_stop(adc), "stop");
    check(adc_continuous_flush_pool(adc), "flush");
    running = false;
  }
  musicSteps = 0;
  memset(signalData, 0, sizeof(signalData));
}

// Задача спит до готовности DMA. При пропуске собираем полное новое окно,
// чтобы граница двух несмежных фрагментов не дала ложный широкополосный удар.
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

static void resetLevels() {
  memset(bars, 0, sizeof(bars));
  memset(previous, 0, sizeof(previous));
  memset(gate.opened, 0, sizeof(gate.opened));
}

// На калибровке берём максимумы десяти окон, как в SavaFFTBench.
// 150 кадров по 40 мс дают 6 секунд. Прежние пороги сохраняются до конца замера.
static bool learnBlock() {
  if (!musicSteps) heldMusic = currentMusic;
  for (int b = 0; b < 8; ++b) {
    heldMusic.peak[b] = fmaxf(heldMusic.peak[b], currentMusic.peak[b]);
    heldMusic.energy[b] = fmaxf(heldMusic.energy[b], currentMusic.energy[b]);
  }

  if (++musicSteps < 10) return false;
  musicSteps = 0;
  gate.learn(heldMusic);
  if (gate.collected < MusicGate::count) return false;
  memcpy(audio.threshold, gate.threshold, sizeof(audio.threshold));
  audio.enabled = audio.calibrated = 1;
  gate.enabled = true;
  learning = false;
  resetLevels();
  // После шести секунд замера прежняя история атак устарела. Первый рабочий
  // блок с новыми порогами заполнит previous без сравнения сигнала с нулём.
  rebase = true;
  return true;
}

// Быстрая атака для искр и стробоскопа берётся до спада. Общая огибающая
// питает столбики и яркость ленты. Оба выхода используют один режим.
static void update(BandData *data) {
  const int ms = releaseMs[audio.rate];
  const float drop = ms ? 255.0f * 4 / ms : 255.0f;
  for (int i = 0; i < 8; ++i) {
    const int m = audio.view == 2;
    const float db = m ? currentMusic.energy[i] : currentMusic.peak[i];
    const float h = gate.pass(m,i,db) ? constrain(db+audio.gain+48, 0.f, 47.f) : 0.f;
    const uint8_t raw = lroundf(h * (255.f/47));
    bars[i] = fmaxf(raw, bars[i]-drop);
    if (!rebase) data[i].isNewPeak |= raw > previous[i]+25;
    previous[i] = raw;
    data[i].attack = std::max(data[i].attack, raw);
    // Сохраняем максимум за время передачи предыдущего кадра ленты.
    data[i].level = std::max(data[i].level, (uint8_t)lroundf(bars[i]));
  }
  rebase = false;
}
} // namespace Analyzer
