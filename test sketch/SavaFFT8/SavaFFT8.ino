/*ghjdthrf
  SavaFFT8 — тест микрофона и восьми полос на плате светомузыки SAVA v1.3.
  ESP32-WROOM-32D, MAX9814 на GPIO39, OLED SSD1306 128x64 на GPIO21/22.
  Лента и EEPROM не используются. Подробные результаты в Serial 115200.
*/
#include <Arduino.h>
#include <esp_adc/adc_continuous.h>
#include <esp_timer.h>
#include <esp_dsp.h>
#include <SavaOLED_ESP32.h>
#include "Fonts/SF_Font_P8.h"
#include "Fonts/SF_Font_x2_P16.h"

#if !defined(CONFIG_IDF_TARGET_ESP32)
#error "Выберите классический ESP32 Dev Module для ESP32-WROOM-32D"
#endif

// 512 отсчётов при 32 кГц дают блок 16 мс. Шаг частотной сетки 62,5 Гц.
constexpr uint32_t SAMPLE_HZ = 32000;
constexpr int N = 512;
constexpr int FRAME_BYTES = N * SOC_ADC_DIGI_RESULT_BYTES;
constexpr int BANDS = 8;
// Верхние бины полос включительно. Бин 0 (постоянная составляющая) исключён.
// Последний бин 192 соответствует 12 кГц. Выше него не ищем пик и не рисуем полосы.
constexpr int LAST_BIN[BANDS] = {2, 5, 11, 22, 44, 87, 143, 192};
constexpr int TOP_BIN = LAST_BIN[BANDS - 1];
constexpr float FLOOR_DB = -60.0f;  // Единый нижний предел индикации
constexpr int KEY_OK = 15, KEY_PLUS = 5, KEY_MINUS = 13;
// По фону первого прохода на COM8 плюс запас около 9 дБ. Только для столбиков.
constexpr int NOISE_DB[BANDS] = {-34, -31, -38, -38, -47, -52, -55, -55};
static int page, gainDb;

SavaOLED_ESP32 oled(128, 64);
adc_continuous_handle_t adc = nullptr;
// Крупные буферы храним вне стека задачи Arduino. Вход FFT чередует Re и Im.
alignas(16) static float fftData[2 * N];
static float windowHann[N], windowSum;
// Контрольное зеркало бывает выше 12 кГц. Для диагностики сохраняем весь
// положительный спектр до 16 кГц, но в полосы и поиск пика берём только 1…192.
static float magnitude[N / 2], bandDb[BANDS];
alignas(4) static uint8_t frame[FRAME_BYTES];
static adc_continuous_data_t samples[N];
static uint32_t filled, badFrames, timeoutCount;

// Измеряем время 64 полных блоков непосредственно по событиям готовности DMA.
// Разность 32-битных меток остаётся верной при переходе через ноль.
static volatile uint32_t intervalUs, overflows;
static uint32_t previousUs, blocks;
static bool IRAM_ATTR frameReady(adc_continuous_handle_t, const adc_continuous_evt_data_t *, void *) {
  if (blocks == 0) {
    previousUs = (uint32_t)esp_timer_get_time();
    blocks = 1;
  } else if (++blocks == 65) {
    const uint32_t now = (uint32_t)esp_timer_get_time();
    intervalUs = now - previousUs;  // Деление выполняется вне обработчика прерывания
    previousUs = now;
    blocks = 1;
  }
  return false;
}

static bool IRAM_ATTR poolFull(adc_continuous_handle_t, const adc_continuous_evt_data_t *, void *) {
  overflows = overflows + 1;  // Переполнение очереди означает разрыв последовательности
  return false;
}

// В библиотеке SavaOLED вызов drawPrint переносит набранный текст в буфер.
static void label(int x, int y, const char *s) {
  oled.cursor(x, y, StrLeft);
  oled.print(s);
  oled.drawPrint();
}

// При отказе драйвера оставляем на экране этап и код ошибки вместо пустых полос.
static void checkResult(esp_err_t err, const char *step) {
  if (err == ESP_OK) return;
  Serial.printf("%s: %s (%d)\n", step, esp_err_to_name(err), (int)err);
  char code[20];
  snprintf(code, sizeof(code), "ERR %d", (int)err);
  oled.clear();
  label(0, 12, step);
  label(0, 28, code);
  oled.display();
  for (;;) delay(1000);
}

void setup() {
  // Передаём снимки через очередь UART. Без неё отправка кадра тормозила бы чтение DMA.
  Serial.setTxBufferSize(4096);
  Serial.begin(115200);
  pinMode(KEY_OK, INPUT_PULLUP);
  pinMode(KEY_PLUS, INPUT_PULLUP);
  pinMode(KEY_MINUS, INPUT_PULLUP);
  oled.init(400000, 21, 22);  // SDA и SCL по схеме платы v1.3
  oled.font(SF_Font_P8);
  oled.clear();
  oled.font(SF_Font_x2_P16);
  label(0, 8, "SavaFFT8");
  label(0, 32, "SCOPE 2");
  oled.font(SF_Font_P8);
  oled.display();
  delay(800);  // Заставка до запуска АЦП, пока очередь ещё не заполняется

  checkResult(dsps_fft2r_init_fc32(nullptr, N), "FFT init");
  // Периодическое окно Ханна. Сумма весов нужна для нормировки амплитуды.
  for (int i = 0; i < N; ++i) {
    windowHann[i] = 0.5f - 0.5f * cosf(2.0f * PI * i / N);
    windowSum += windowHann[i];
  }

  adc_continuous_handle_cfg_t pool = {};
  pool.conv_frame_size = FRAME_BYTES;
  pool.max_store_buf_size = 12 * FRAME_BYTES;  // Запас на время отправки изображения по I²C
  checkResult(adc_continuous_new_handle(&pool, &adc), "DMA init");
  static adc_digi_pattern_config_t input = {};
  input.unit = ADC_UNIT_1;
  input.channel = ADC_CHANNEL_3;  // GPIO39, SENSOR_VN
  input.bit_width = 12;
  input.atten = ADC_ATTEN_DB_12;
  adc_continuous_config_t mode = {};
  mode.pattern_num = 1;
  mode.adc_pattern = &input;
  mode.sample_freq_hz = SAMPLE_HZ;
  mode.conv_mode = ADC_CONV_SINGLE_UNIT_1;
  mode.format = ADC_DIGI_OUTPUT_FORMAT_TYPE1;
  checkResult(adc_continuous_config(adc, &mode), "ADC config");
  adc_continuous_evt_cbs_t events = {};
  events.on_conv_done = frameReady;
  events.on_pool_ovf = poolFull;
  checkResult(adc_continuous_register_event_callbacks(adc, &events, nullptr), "DMA events");
  checkResult(adc_continuous_start(adc), "ADC start");
}

// 0 dBFS соответствует синусоиде с пиковой амплитудой 2048 кодов АЦП.
// Нижнее ограничение защищает log10 от нуля, не меняя сами значения спектра.
static float decibels(float amplitude) {
  return 20.0f * log10f(fmaxf(amplitude / 2048.0f, 1e-6f));
}

// Один блок проверяем в двух порядках. Вариант RAW читает 0,1,2,3,...
// PAIR меняет местами половины каждого 32-битного слова: 1,0,3,2,...
// На этой плате зеркальные пики совпали с расчётом для переставленных пар.
// Менять порядок нужно ДО наложения окна. Буфер DMA оставляем неизменным.
static int spectrum(float mean, bool pair) {
  for (int i = 0; i < N; ++i) {
    const int source = pair ? (i ^ 1) : i;
    fftData[2*i] = (samples[source].raw_data - mean) * windowHann[i];
    fftData[2*i + 1] = 0.0f;  // Один вещественный сигнал, мнимая часть равна нулю
  }
  checkResult(dsps_fft2r_fc32(fftData, N), "FFT");
  checkResult(dsps_bit_rev_fc32(fftData, N), "FFT order");

  // Положительная половина комплексного FFT. Разделение двух сигналов не требуется.
  // Сохраняем знаковые float до вычисления модуля, исключая переполнение uint32_t.
  int peak = 1;
  for (int k = 1; k < N / 2; ++k) {
    const float re = fftData[2*k], im = fftData[2*k + 1];
    magnitude[k] = 2.0f * sqrtf(re*re + im*im) / windowSum;
    if (k <= TOP_BIN && magnitude[k] > magnitude[peak]) peak = k;
  }
  return peak;
}

// Кнопки замыкаются на землю. Обрабатываем только устойчивое нажатие без delay().
static void buttons(uint32_t now) {
  static int last, stable;
  static uint32_t changed;
  const int key = !digitalRead(KEY_OK) ? 1 : !digitalRead(KEY_PLUS) ? 2 : !digitalRead(KEY_MINUS) ? 3 : 0;
  if (key != last) {
    last = key;
    changed = now;
  }
  if (key == stable || now - changed < 35) return;
  stable = key;
  if (key == 1) page = (page + 1) % 4;
  if (page == 0 && key >= 2) gainDb = constrain(gainDb + (key == 2 ? 3 : -3), -18, 18);
}

// Медиана пяти последовательных оценок только для OLED. Слабый фон не считаем тоном.
static int displayHz(float hz, float level) {
  static int ring[5], next;
  ring[next] = level >= -35 ? (int)lroundf(hz) : 0;
  next = (next + 1) % 5;
  int sorted[5];
  memcpy(sorted, ring, sizeof(sorted));
  for (int i = 1; i < 5; ++i) {
    int j = i, value = sorted[i];
    while (j > 0 && sorted[j - 1] > value) {
      sorted[j] = sorted[j - 1];
      --j;
    }
    sorted[j] = value;
  }
  return sorted[2];
}

// Семисегментные цифры высотой 24 пикселя. Справа остаётся место под единицы.
static void largeHz(int hz) {
  static const uint8_t masks[] = {63, 6, 91, 79, 102, 109, 125, 7, 127, 111};
  static const uint8_t segments[][4] = {
    {2,0,12,3}, {13,2,3,10}, {13,12,3,10}, {2,21,12,3},
    {0,12,3,10}, {0,2,3,10}, {2,10,12,3}
  };
  char digits[12];
  if (hz) snprintf(digits, sizeof(digits), "%d", hz);
  else strcpy(digits, "---");
  const int length = strlen(digits);
  for (int i = 0; i < length; ++i) {
    const int mask = digits[i] == '-' ? 64 : masks[digits[i] - '0'];
    for (int s = 0; s < 7; ++s) {
      if (!(mask & (1 << s))) continue;
      const auto &r = segments[s];
      oled.rect(18 * (5 - length + i) + r[0], r[1], r[2], r[3], ADD_UP, FILL);
    }
  }
  oled.font(SF_Font_x2_P16);
  label(96, 4, "Hz");
  oled.font(SF_Font_P8);
}

static void showPage(int hz, float mean, int low, int high, uint32_t rate, bool clipped) {
  char text[32];
  oled.clear();
  const bool loss = overflows || badFrames || timeoutCount;
  if (page != 3) {
    largeHz(hz);
    // Маркеры видны и без чтения мелкого текста: слева потеря данных, справа край АЦП.
    if (loss) oled.rect(0, 25, 60, 3, ADD_UP, FILL);
    if (clipped) oled.rect(68, 25, 60, 3, ADD_UP, FILL);
  }
  if (page == 0) {
    // Высота пропорциональна превышению порога. Регулировка не меняет ни АЦП, ни журнал.
    for (int b = 0; b < BANDS; ++b) {
      const int h = constrain((int)lroundf(bandDb[b] + gainDb - NOISE_DB[b]), 0, 33);
      if (h) oled.rect(16*b + 1, 62 - h, 14, h, ADD_UP, FILL);
      oled.rect(16*b + 1, 63, 14, 1, ADD_UP, FILL);
    }
  } else if (page == 1) {
    // Находим восходящий переход через среднее. Показываем 128 отсчётов (4 мс).
    // Ноль всегда внизу, верх автоматически округляем до ближайшей ступени 512.
    int start = 1;
    while (start < N - 128 && !(samples[(start-1)^1].raw_data <= mean &&
                               samples[start^1].raw_data > mean)) ++start;
    const int top = (high / 512 + 1) * 512;
    int prev = 63;
    for (int x = 0; x < 128; ++x) {
      const int y = 63 - (int)samples[(start+x)^1].raw_data * 34 / top;
      if (x) oled.line(x-1, prev, x, y, ADD_UP);
      prev = y;
    }
  } else if (page == 2) {
    // Все 192 рабочих бина укладываем в 128 столбцов, сохраняя максимум каждой группы.
    for (int x = 0; x < 128; ++x) {
      float best = 0;
      for (int k = 1 + x * TOP_BIN / 128; k <= (x+1) * TOP_BIN / 128; ++k)
        best = fmaxf(best, magnitude[k]);
      const int h = constrain((int)lroundf((decibels(best) - FLOOR_DB) * 35 / 60), 0, 35);
      if (h) oled.rect(x, 64 - h, 1, h, ADD_UP, FILL);
    }
  } else {
    oled.font(SF_Font_x2_P16);
    snprintf(text, sizeof(text), "Fs %lu", (unsigned long)rate);
    label(0, 0, text);
    snprintf(text, sizeof(text), "Min %d", low);
    label(0, 16, text);
    snprintf(text, sizeof(text), "Max %d", high);
    label(0, 32, text);
    if (loss || clipped) label(0, 48, loss ? "LOSS" : "CLIP");
    else {
      snprintf(text, sizeof(text), "DC %.0f", mean);
      label(0, 48, text);
    }
    oled.font(SF_Font_P8);
  }
  oled.display();
}

// Каждое измерение Serial сопровождается исходным блоком до удаления DC и окна.
// Три шестнадцатеричные цифры на код АЦП. Порядок PAIR уже восстановлен.
static void sendWave(uint32_t id) {
  static const char hex[] = "0123456789ABCDEF";
  static char data[3*N + 1];
  for (int i = 0; i < N; ++i) {
    const unsigned v = samples[i^1].raw_data;
    data[3*i] = hex[(v >> 8) & 15];
    data[3*i+1] = hex[(v >> 4) & 15];
    data[3*i+2] = hex[v & 15];
  }
  data[3*N] = '\n';
  Serial.printf("WAVE id=%lu data=", (unsigned long)id);
  Serial.write((const uint8_t *)data, sizeof(data));
}

static void analyze() {
  uint32_t sum = 0;
  int low = 4095, high = 0;
  for (int i = 0; i < N; ++i) {
    const int value = samples[i].raw_data;
    sum += value;
    if (value < low) low = value;
    if (value > high) high = value;
  }
  const float mean = (float)sum / N;
  const uint32_t now = millis();
  buttons(now);
  static uint32_t lastScreen, lastLog, lastClip;
  const bool logFrame = now - lastLog >= 250;

  // Дополнительное FFT нужно только для записываемых кадров. Сохраняем
  // исходный спектр для сравнения на тех же частотах без влияния АРУ.
  static float original[N / 2];
  int originalPeak = 0;
  if (logFrame) {
    originalPeak = spectrum(mean, false);
    memcpy(original, magnitude, sizeof(original));
  }
  const int peak = spectrum(mean, true);
  int k = 1;
  for (int b = 0; b < BANDS; ++b) {
    float best = 0;
    for (; k <= LAST_BIN[b]; ++k) {
      best = fmaxf(best, magnitude[k]);
    }
    bandDb[b] = decibels(best);
  }

  // Уточняем частоту одиночного тона параболой по трём логарифмам амплитуд.
  // Это не повышает разрешение двух тонов. На краях оставляем центр бина.
  float offset = 0;
  const float level = decibels(magnitude[peak]);
  if (peak > 1 && peak < TOP_BIN) {
    const float left = decibels(magnitude[peak - 1]);
    const float right = decibels(magnitude[peak + 1]);
    const float curve = left - 2*level + right;
    if (curve < -0.001f) offset = 0.5f * (left - right) / curve;
  }
  static bool clipped;
  if (low <= 2 || high >= 4093) {
    clipped = true;   // Удерживаем предупреждение о крае шкалы примерно полсекунды
    lastClip = now;
  } else if (now - lastClip > 500) clipped = false;

  const uint32_t elapsed = intervalUs;
  const uint32_t rate = elapsed ? lroundf(64.0f * N * 1e6f / elapsed) : 0;
  const float hz = (peak + offset) * (rate ? rate : SAMPLE_HZ) / N;
  const int shown = displayHz(hz, level);
  if (now - lastScreen >= 80) {
    lastScreen = now;
    showPage(shown, mean, low, high, rate, clipped);
  }
  if (logFrame) {
    lastLog = now;
    Serial.printf("Fs=%lu ADC=%d..%d mean=%.1f bin=%d Hz=%.1f dBFS=%.1f bands=",
                  (unsigned long)rate, low, high, mean, peak, hz, level);
    for (float db : bandDb) Serial.printf(" %.1f", db);
    // Уровень зеркала относительно выбранного тона в дБ. Чем он ниже,
    // тем лучше разделение. На Fs/4 оба бина совпадают, сравнение бессмысленно.
    const int mirror = N / 2 - peak;
    Serial.printf(" mode=PAIR rawBin=%d mirrorBin=%d", originalPeak, mirror);
    if (mirror != peak && level > FLOOR_DB) {
      Serial.printf(" rawMirror=%.1f pairMirror=%.1f",
                    decibels(original[mirror]) - decibels(original[peak]),
                    decibels(magnitude[mirror]) - level);
    }
    Serial.printf(" id=%lu page=%d gain=%d oled=%d", (unsigned long)now, page+1, gainDb, shown);
    Serial.printf(" ovf=%lu bad=%lu timeout=%lu\n", (unsigned long)overflows,
                  (unsigned long)badFrames, (unsigned long)timeoutCount);
    sendWave(now);
  }
}

void loop() {
  static uint32_t seenOverflows, consecutiveErrors;
  if (overflows != seenOverflows) {
    // После потери данных отбрасываем остаток очереди, чтобы не склеить разные блоки.
    checkResult(adc_continuous_stop(adc), "ADC stop");
    checkResult(adc_continuous_flush_pool(adc), "DMA flush");
    filled = blocks = 0;
    intervalUs = 0;
    seenOverflows = overflows;
    checkResult(adc_continuous_start(adc), "ADC restart");
  }
  // Чтение может вернуть только часть блока. Добираем остальные байты при следующем вызове.
  uint32_t bytes = 0;
  const esp_err_t err = adc_continuous_read(adc, frame + filled, FRAME_BYTES - filled, &bytes, 200);
  if (err == ESP_ERR_TIMEOUT) {
    ++timeoutCount;
    if (++consecutiveErrors >= 5) checkResult(err, "ADC timeout");
    return;
  }
  checkResult(err, "DMA read");
  filled += bytes;
  if (filled < FRAME_BYTES) return;
  filled = 0;
  if (overflows != seenOverflows) return;
  uint32_t count = 0;
  checkResult(adc_continuous_parse_data(adc, frame, FRAME_BYTES, samples, &count), "ADC parse");
  bool valid = count == N;
  for (unsigned i = 0; valid && i < count; ++i) {
    valid = samples[i].valid && samples[i].unit == ADC_UNIT_1 && samples[i].channel == ADC_CHANNEL_3;
  }
  if (!valid) {
    ++badFrames;
    if (++consecutiveErrors >= 5) checkResult(ESP_ERR_INVALID_RESPONSE, "ADC channel");
    return;
  }
  consecutiveErrors = 0;
  analyze();
}
