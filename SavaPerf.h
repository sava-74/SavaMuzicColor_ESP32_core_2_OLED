#pragma once
#include <atomic>

//****************************************************************************************
// --- Замеры быстродействия за одну минуту ---
//****************************************************************************************
// На ядре 1 собираем время обработки. Раз в минуту передаём копию отчёта
// на ядро 0 для расчёта процентилей и вывода в порт.
namespace Perf {
constexpr uint32_t period = 60000000;
static QueueHandle_t reports;
static std::atomic<bool> inMenu{false}, restartWindow{false};
static uint32_t readyUs, started, previousShow, pauseStart;
static bool running, haveShow, saving;

//****************************************************************************************
// --- Распределение времени обработки по интервалам ---
//****************************************************************************************
// До 31 мкс шаг 1 мкс. Дальше через каждые 16 интервалов удваиваем шаг.
// Среднее и максимум считаем по исходным замерам.
// За минуту получаем около 15 000 порций DMA. Для счётчика достаточно 16 бит.
struct Timing {
  uint64_t sum;
  uint32_t count, maximum;
  uint16_t bins[256];

  //****************************************************************************************
  // --- Добавляем один замер в микросекундах ---
  //****************************************************************************************
  void add(uint32_t us) {
    ++count;
    sum += us;
    if (us > maximum) maximum = us;
    unsigned shift = 0;
    while (us >= 32 && shift < 15) { us >>= 1; ++shift; }
    ++bins[shift == 15 ? 255 : shift*16 + us];
  }

  //****************************************************************************************
  // --- Определяем верхнюю границу для 95 % замеров ---
  //****************************************************************************************
  uint32_t percentile() const {
    uint32_t seen = 0;
    for (unsigned i = 0; i < 255; ++i) {
      seen += bins[i];
      if (seen*100 < count*95) continue;
      const unsigned shift = i < 32 ? 0 : i/16-1;
      const uint32_t upper = ((i-shift*16+1) << shift)-1;
      return upper < maximum ? upper : maximum;
    }
    return maximum;
  }

  //****************************************************************************************
  // --- Вывод времени обработки в Serial ---
  //****************************************************************************************
  void print(const char *name) const {
    Serial.printf("PERF %s n=%u avg_us=%.1f p95_le_us=%u max_us=%u\n",
                  name, unsigned(count), count ? double(sum)/count : 0.0,
                  unsigned(percentile()), unsigned(maximum));
  }
};

//****************************************************************************************
// --- Данные минутного отчёта ---
//****************************************************************************************
struct Report {
  Timing levels, menuLevels, frame, interval;
  uint32_t duration, late, ovf, lost, restarts, saves, pauseMax;
  uint32_t idleFrames, calibrationBlocks, effects, pixels;
};
static Report stats;

//****************************************************************************************
// --- Ядро 1. Начало замера и передача готового отчёта на ядро 0 ---
//****************************************************************************************
// По команде B начинаем отсчёт со следующей порции DMA.
// Разность двух uint32_t даёт время в мкс и при переходе счётчика через ноль.
static void tick(uint16_t pixels) {
  const uint32_t now = uint32_t(esp_timer_get_time());
  const bool reset = restartWindow.exchange(false);
  if (running && !reset && now-started < period) return;
  if (running && !reset) {
    stats.duration = now-started;
    xQueueOverwrite(reports, &stats);
  }
  memset(&stats, 0, sizeof(stats));
  stats.pixels = pixels;
  started = now;
  running = true;
  if (reset) haveShow = false;
}

//****************************************************************************************
// --- Время от готовности порции DMA до расчёта уровней ---
//****************************************************************************************
static void levelsDone(bool calibration) {
  const uint32_t now = uint32_t(esp_timer_get_time());
  if (saving) {
    const uint32_t pause = now-pauseStart;
    ++stats.saves;
    if (pause > stats.pauseMax) stats.pauseMax = pause;
    saving = false;
  }
  if (calibration) { ++stats.calibrationBlocks; return; }
  const uint32_t elapsed = now-readyUs;
  stats.levels.add(elapsed);
  if (inMenu.load()) stats.menuLevels.add(elapsed);
  if (elapsed > 4000) ++stats.late;
}

//****************************************************************************************
// --- Подготовка кадра и интервал между отправками на ленту ---
//****************************************************************************************
// Время подготовки считаем до возврата из show().
// Окончания передачи RMT не ждём.
static void sent(uint32_t begin, bool idle, uint8_t effect) {
  const uint32_t now = uint32_t(esp_timer_get_time());
  stats.frame.add(now-begin);
  if (haveShow) stats.interval.add(now-previousShow);
  previousShow = now;
  haveShow = true;
  if (idle) ++stats.idleFrames;
  else stats.effects |= 1U << effect;
}

//****************************************************************************************
// --- Ядро 0. Приём команды B и вывод отчёта в Serial ---
//****************************************************************************************
// Команду B принимаем сразу, без ожидания конца строки.
static void service(bool menu) {
  inMenu.store(menu);
  if (Serial.available() && Serial.read() == 'B') {
    restartWindow.store(true);
    Serial.println("PERF RESET 60s");
  }
  static Report r;
  if (xQueueReceive(reports, &r, 0) != pdTRUE) return;
  Serial.printf("PERF ms=%u leds=%u effects=0x%X fps=%.2f idle=%u cal=%u\n",
                unsigned(r.duration/1000), unsigned(r.pixels), unsigned(r.effects),
                1e6*r.frame.count/r.duration, unsigned(r.idleFrames), unsigned(r.calibrationBlocks));
  r.levels.print("dma_levels");
  r.menuLevels.print("menu_levels");
  r.frame.print("led_prepare");
  r.interval.print("led_interval");
  Serial.printf("PERF late=%u ovf=%u lost=%u restarts=%u saves=%u pause_max_us=%u END\n",
                unsigned(r.late), unsigned(r.ovf), unsigned(r.lost), unsigned(r.restarts),
                unsigned(r.saves), unsigned(r.pauseMax));
}
} // namespace Perf
