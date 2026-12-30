#pragma once
#include <esp_adc/adc_continuous.h>
#include <algorithm>

//****************************************************************************************
// --- Настройки звука и пороги шума в EEPROM ---
//****************************************************************************************
// С адреса 24 храним настройки звука и пороги каждой полосы.
// Порог для пика и энергии определяем за один замер.
struct AudioSettings {
  // Сравнение по полям включает оба набора порогов всех восьми полос.
  bool operator==(const AudioSettings&) const = default;
  uint32_t key = 0x53415631;
  int8_t gain = 0;            // Усиление от −18 до +18 дБ с шагом 3 дБ после шумопорога
  uint8_t view = 1;           // 1 — пик, 2 — энергия для обоих выходов.
  uint8_t rate = 4;           // Номер времени спада в таблице releaseMs (0…5)
  uint8_t enabled = 0;
  uint8_t calibrated = 0;
  int16_t threshold[2][8] = {}; // Десятые доли дБFS.
};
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
static float hann[N], weights;

//****************************************************************************************
// --- Границы восьми частотных полос ---
//****************************************************************************************
// Верхнюю границу включаем в полосу. Следующую полосу начинаем со следующего бина.
// 250, 500, 1000, 2000, 3000, 5000, 8000, 12000 Гц при шаге 62,5 Гц.
constexpr int musicLast[] = {4, 8, 16, 32, 48, 80, 128, 192};
// Бин 192 соответствует 12 кГц при частоте выборки 32 кГц.
constexpr int lastMusicBin = musicLast[sizeof(musicLast) / sizeof(musicLast[0]) - 1];
static_assert(lastMusicBin < N/2, "Music bands must stay below Nyquist");
// Индекс совпадает с номером бина. Нулевой элемент пропускаем.
static float magnitude[lastMusicBin + 1];

//****************************************************************************************
// --- Пик и энергия по каждой полосе ---
//****************************************************************************************
struct MusicFrame {
  float peak[8], energy[8];
};

static MusicFrame currentMusic, heldMusic;
static int musicSteps;

//****************************************************************************************
// --- Расчёт пика и энергии полосы в дБFS ---
//****************************************************************************************
// Для пика берём наибольший модуль, для энергии складываем квадраты модулей.
// После окна Ханна тон в центре бина даёт суммарную мощность
// 1 + 0,25 + 0,25 = 1,5, если все три бина попали в полосу.
// Делим сумму на 1,5, чтобы для такого тона пик и энергия совпадали.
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

//****************************************************************************************
// --- Калибровка и фильтрация фонового шума ---
//****************************************************************************************
// Собираем по 150 значений для каждой полосы в обоих режимах.
// Храним уровни в десятых долях дБFS вне стека задачи.
struct MusicGate {
  static constexpr int count = 150;
  int16_t noise[2][8][count];
  int16_t threshold[2][8];
  bool opened[2][8];
  bool enabled = false;
  int collected = 0;

  //****************************************************************************************
  // --- Запись уровней шума и расчёт порогов ---
  //****************************************************************************************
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

  //****************************************************************************************
  // --- Проверка уровня полосы с гистерезисом 3 дБ ---
  //****************************************************************************************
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
// На первом кадре после смены настроек запоминаем уровни всех полос.
// Со следующего кадра снова проверяем прирост уровня.
static bool rebase;

//****************************************************************************************
// --- Смена режима измерения или включение и отключение фильтра ---
//****************************************************************************************
static void restartScale() {
  // После смены режима начинаем с закрытых полос.
  // Для открытия используем полный порог, для закрытия — на 3 дБ ниже.
  auto &opened = gate.opened[audio.view == 2];
  memset(opened, 0, sizeof(opened));
  // Убираем остаток спада от предыдущего режима.
  memset(bars, 0, sizeof(bars));
  rebase = true;
}

//****************************************************************************************
// --- Изменение усиления без ложной атаки ---
//****************************************************************************************
static void changeGain(int deltaDb) {
  // На 47 дБ приходится 255 делений яркости. При уменьшении усиления
  // снижаем и остаток спада. При увеличении поднимаем уровень только по сигналу.
  if (deltaDb < 0)
    for (float &bar : bars) bar = fmaxf(0.f, bar + deltaDb * (255.f / 47));
  rebase = true;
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
  memcpy(gate.threshold, audio.threshold, sizeof(gate.threshold));
  ready = xQueueCreate(DEPTH, sizeof(uint32_t));
  check(ready ? ESP_OK : ESP_ERR_NO_MEM, "queue");
  check(dsps_fft2r_init_fc32(nullptr, N), "FFT init");
  for (int i = 0; i < N; ++i) {
    hann[i] = 0.5f - 0.5f*cosf(2.0f*PI*i/N);
    weights += hann[i];
  }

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
  for (int i = 0; i < N; ++i) {
    fft[2*i] = (signalData[i]-mean)*hann[i];
    fft[2*i+1] = 0;
  }
  if (dsps_fft2r_fc32(fft, N) != ESP_OK || dsps_bit_rev_fc32(fft, N) != ESP_OK)
    return "fft";
  // Модули считаем только для бинов 1…192 (62,5 Гц…12 кГц).
  for (int k = 1; k <= lastMusicBin; ++k) {
    float re = fft[2*k], im = fft[2*k+1];
    magnitude[k] = 2.0f*sqrtf(re*re+im*im)/weights;
  }
  measureMusic(magnitude);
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
  memset(bars, 0, sizeof(bars));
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
  // Первый уровень после калибровки запоминаем без срабатывания по пику.
  rebase = true;
  return true;
}

//****************************************************************************************
// --- Расчёт яркости, спада и новых пиков по восьми полосам ---
//****************************************************************************************
// Для искр и стробоскопа берём уровень до спада.
// Для столбиков OLED и яркости ленты учитываем спад.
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
