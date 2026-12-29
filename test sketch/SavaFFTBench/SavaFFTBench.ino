/*
  SavaFFTBench — замер обработки звука на ESP32-WROOM-32D, GPIO39.
  Режимы 0 и 1 работают без OLED. В режиме 2 экран обслуживает задача на ядре 0.
  Лента и EEPROM не используются. Порт 115200.
*/
#ifndef PULSE_TEST
#define PULSE_TEST 2         // 2 — музыка P/E, 1 — прежние импульсы, 0 — таблицы BENCH
#endif
#ifndef FFT_POINTS
#define FFT_POINTS 512       // 512 или 256 отсчётов на одно преобразование
#endif
#ifndef OVERLAP_PERCENT
#define OVERLAP_PERCENT 75    // 0, 50 или 75 процентов окна из предыдущего кадра
#endif
#ifndef RUN_FFT
#define RUN_FFT 1            // 0 — отдельно измерить приём и распаковку DMA
#endif

#include <Arduino.h>
#include <esp_adc/adc_continuous.h>
#include <esp_timer.h>
#include <esp_dsp.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <algorithm>

#ifndef CONFIG_IDF_TARGET_ESP32
#error "Выберите классический ESP32 Dev Module"
#endif

constexpr int N = FFT_POINTS;
static_assert(N == 512 || N == 256, "FFT_POINTS: 256 или 512");
static_assert(OVERLAP_PERCENT == 0 || OVERLAP_PERCENT == 50 || OVERLAP_PERCENT == 75,
              "OVERLAP_PERCENT: 0, 50 или 75");
constexpr int HOP = N * (100 - OVERLAP_PERCENT) / 100;
constexpr int BYTES = HOP * SOC_ADC_DIGI_RESULT_BYTES;
constexpr int FS = 32000, COUNT = 512, DEPTH = 12;
constexpr int PERIOD = HOP * 1000000 / FS;
constexpr int WARMUP = 16;  // Заполняем окно и прогреваем вычисления до первого замера.
static adc_continuous_handle_t adc;
static QueueHandle_t ready;
static volatile uint32_t lostMarks, overflows;
alignas(4) static uint8_t raw[BYTES];
static adc_continuous_data_t samples[HOP];
static uint16_t signalData[N];
alignas(16) static float fft[2*N];
static float hann[N], weights, magnitude[N/2];
static volatile float bands[8];  // Сохраняем результат даже без дисплея и ленты.
#if PULSE_TEST == 2
static_assert(N == 512 && HOP == 128 && RUN_FFT, "Музыка: 512 точек, 75%, RUN_FFT 1");
#include "MusicCompare.h"
#endif

// Времена в мкс. Вычитание без знака работает и при переходе таймера через ноль.
static inline uint32_t usNow() { return (uint32_t)esp_timer_get_time(); }
enum Stage { GAP, QUEUED, READ_DMA, UNPACK, MEAN, WINDOWING, TRANSFORM, MAG, BANDS_DB,
             WORK, RESPONSE, STAGES };
static uint32_t timings[STAGES][COUNT];
#if !PULSE_TEST
static const char *names[] = {"period", "queue", "read", "unpack", "mean", "hann",
                              "fft", "magnitude", "bands", "work", "ready_to_done"};
#endif

// Прерывание только ставит метку готовности в очередь и будит задачу.
// Сами отсчёты остаются в штатном пуле драйвера. При потере метки серия недостоверна.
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
  Serial.printf("STOP %s: %s\n", where, esp_err_to_name(err));
  vTaskSuspend(nullptr);
}

void setup() {
#if PULSE_TEST
  static_assert(RUN_FFT && HOP >= 128, "Для потока 115200 нужны FFT и шаг не менее 128");
  Serial.setTxBufferSize(2048);
#endif
  Serial.begin(115200);
#if PULSE_TEST == 2
  check(startMusicDisplay(), "OLED task");
#endif
  ready = xQueueCreate(DEPTH, sizeof(uint32_t));
  check(ready ? ESP_OK : ESP_ERR_NO_MEM, "queue");
#if RUN_FFT
  check(dsps_fft2r_init_fc32(nullptr, N), "FFT init");
  for (int i = 0; i < N; ++i) {
    hann[i] = 0.5f - 0.5f*cosf(2.0f*PI*i/N);
    weights += hann[i];
  }
#endif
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

// Нулевая выдержка у чтения. При ошибке прерываем серию, чтобы не склеить
// отсчёты через разрыв или не сопоставить блоку чужую метку времени.
static const char *processBlock(int j, uint32_t start) {
  uint32_t bytes = 0, count = 0;
  if (adc_continuous_read(adc, raw, BYTES, &bytes, 0) != ESP_OK || bytes != BYTES)
    return "read";
  uint32_t t = usNow();
  timings[READ_DMA][j] = t - start;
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
  uint32_t next = usNow();
  timings[UNPACK][j] = next - t;
#if RUN_FFT
  t = next;
  uint32_t sum = 0;
  for (int i = 0; i < N; ++i) sum += signalData[i];
  float mean = (float)sum / N;
  next = usNow();
  timings[MEAN][j] = next - t;
  t = next;
  for (int i = 0; i < N; ++i) {
    fft[2*i] = (signalData[i]-mean)*hann[i];
    fft[2*i+1] = 0;
  }
  next = usNow();
  timings[WINDOWING][j] = next - t;
  t = next;
  if (dsps_fft2r_fc32(fft, N) != ESP_OK || dsps_bit_rev_fc32(fft, N) != ESP_OK)
    return "fft";
  next = usNow();
  timings[TRANSFORM][j] = next - t;
  t = next;
  for (int k = 1; k < N/2; ++k) {
    float re = fft[2*k], im = fft[2*k+1];
    magnitude[k] = 2.0f*sqrtf(re*re+im*im)/weights;
  }
  next = usNow();
  timings[MAG][j] = next - t;
  t = next;
#if PULSE_TEST == 2
  // Два способа измерить один спектр. Дополнительного преобразования нет.
  measureMusic(magnitude);
#else
  // Старую сетку сохраняем для повторения предыдущих опытов.
  constexpr int last[] = {2,5,11,22,44,87,143,192};
  int k = 1;
  for (int b = 0; b < 8; ++b) {
    float best = 0;
    for (; k <= last[b]*N/512; ++k) best = fmaxf(best, magnitude[k]);
    bands[b] = 20.0f*log10f(fmaxf(best/2048.0f, 1e-6f));
  }
#endif
  timings[BANDS_DB][j] = usNow() - t;
#endif
  return nullptr;
}

#if PULSE_TEST
void loop() {
  // Номер увеличивается и при пропуске отправки. Разрыв виден в журнале.
  static uint32_t seq = 0;
  static bool running = false;
  static int warmup;
  if (!running) {
    xQueueReset(ready);
    lostMarks = 0;
    overflows = 0;
    warmup = WARMUP;
    check(adc_continuous_start(adc), "start");
    running = true;
  }
  uint32_t stamp;
  const char *error = xQueueReceive(ready, &stamp, pdMS_TO_TICKS(200)) == pdTRUE
                      ? processBlock(0, usNow()) : "timeout";
  if (error || lostMarks || overflows) {
    check(adc_continuous_stop(adc), "stop");
    check(adc_continuous_flush_pool(adc), "flush");
    running = false;
#if PULSE_TEST == 2
    resetMusic();
#endif
    ++seq;
    Serial.printf("INVALID %s ovf=%lu lost=%lu\n", error ? error : "DMA",
                  (unsigned long)overflows, (unsigned long)lostMarks);
    return;
  }
  if (warmup > 0) {
    --warmup;
    return;
  }
#if PULSE_TEST == 2
  publishMusic(seq++);
#else
  // Строка P, номер шага, шаг в отсчётах, затем 8 байтов в HEX.
  // Каждый байт — ослабление относительно полной шкалы с шагом 0,5 дБ.
  char line[40];
  int len = snprintf(line, sizeof(line), "P%08lX %03d ", (unsigned long)seq++, HOP);
  constexpr char hex[] = "0123456789ABCDEF";
  for (float db : bands) {
    int value = constrain((int)lroundf(-2*db), 0, 255);
    line[len++] = hex[value >> 4];
    line[len++] = hex[value & 15];
  }
  line[len++] = '\n';
  if (Serial.availableForWrite() >= len) Serial.write((const uint8_t *)line, len);
#endif
}
#else
void loop() {
  // Ожидаем окончания передачи прошлого отчёта только при остановленном АЦП.
  Serial.flush();
  xQueueReset(ready);
  lostMarks = 0;
  overflows = 0;
  check(adc_continuous_start(adc), "start");
  uint32_t prev = 0, first = 0, last = 0, late = 0;
  const char *error = nullptr;
  for (int i = -WARMUP; i < COUNT; ++i) {
    // Здесь задача спит до готовности DMA, не опрашивает АЦП вхолостую.
    // 200 мс — аварийный предел при отказе, ожидание не входит в work.
    uint32_t stamp;
    if (xQueueReceive(ready, &stamp, pdMS_TO_TICKS(200)) != pdTRUE) {
      error = "timeout";
      break;
    }
    const uint32_t start = usNow();
    const int j = i < 0 ? 0 : i;
    error = processBlock(j, start);
    const uint32_t end = usNow();
    if (error || lostMarks || overflows) break;
    if (i == 0) first = prev;
    timings[GAP][j] = stamp - prev;
    timings[QUEUED][j] = start - stamp;
    timings[WORK][j] = end - start;
    timings[RESPONSE][j] = end - stamp;
    if (i >= 0 && end - stamp > PERIOD) ++late;
    prev = stamp;
    last = end;
  }
  check(adc_continuous_stop(adc), "stop");
  check(adc_continuous_flush_pool(adc), "flush");
  if (error || lostMarks || overflows) {
    Serial.printf("INVALID reason=%s ovf=%lu lost=%lu\n", error ? error : "DMA",
                  (unsigned long)overflows, (unsigned long)lostMarks);
    return;
  }

  // Сортировка и форматирование происходят строго после остановки АЦП.
  Serial.printf("\nBENCH core=%d N=%d overlap=%d fft=%d hop=%d count=%d budget_us=%d\n",
                xPortGetCoreID(), N, OVERLAP_PERCENT, RUN_FFT, HOP, COUNT, PERIOD);
  Serial.printf("Fs=%.1f results/s=%.2f late=%lu ovf=0 lost=0\n",
                1e6*COUNT*HOP/(prev-first), 1e6*COUNT/(last-first), (unsigned long)late);
  Serial.println("stage_us           min      avg      p95      max");
  for (int s = 0; s < STAGES; ++s) {
    if (!RUN_FFT && s >= MEAN && s <= BANDS_DB) continue;
    auto row = timings[s];
    uint64_t sum = 0;
    for (int i = 0; i < COUNT; ++i) sum += row[i];
    std::sort(row, row+COUNT);
    Serial.printf("%-16s %6lu %8.2f %8lu %8lu\n", names[s], (unsigned long)row[0],
                  (double)sum/COUNT, (unsigned long)row[(95*COUNT+99)/100-1],
                  (unsigned long)row[COUNT-1]);
  }
}
#endif
