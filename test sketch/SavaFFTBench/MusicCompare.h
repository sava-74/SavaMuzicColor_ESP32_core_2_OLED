#pragma once
#include <SavaOLED_ESP32.h>
#include "Fonts/SF_Font_x2_P16.h"

// Границы включительно. Каждый бин учитываем ровно один раз.
// 250, 500, 1000, 2000, 3000, 5000, 8000, 12000 Гц при шаге 62,5 Гц.
constexpr int musicLast[] = {4, 8, 16, 32, 48, 80, 128, 192};
struct MusicFrame {
  float peak[8], energy[8];
};
static MusicFrame currentMusic, heldMusic;
static int musicSteps;
static QueueHandle_t musicQueue;
static SavaOLED_ESP32 musicOled(128, 64);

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

static void resetMusic() {
  musicSteps = 0;
}

// За 40 мс выбираем высший уровень каждой метрики независимо, чтобы короткий
// удар между обновлениями экрана не потерялся. Очередь хранит один свежий кадр.
static void publishMusic(uint32_t seq) {
  if (!musicSteps) heldMusic = currentMusic;
  for (int b = 0; b < 8; ++b) {
    heldMusic.peak[b] = fmaxf(heldMusic.peak[b], currentMusic.peak[b]);
    heldMusic.energy[b] = fmaxf(heldMusic.energy[b], currentMusic.energy[b]);
  }
  if (++musicSteps < 10) return;
  musicSteps = 0;
  xQueueOverwrite(musicQueue, &heldMusic);
  // M, номер последнего окна, пары P/E в десятых долях дБ. Без усиления OLED.
  char line[160];
  int len = snprintf(line, sizeof(line), "M %lu", (unsigned long)seq);
  for (int b = 0; b < 8; ++b) {
    len += snprintf(line+len, sizeof(line)-len, " %d %d",
                    (int)lroundf(10*heldMusic.peak[b]), (int)lroundf(10*heldMusic.energy[b]));
  }
  line[len++] = '\n';
  if (Serial.availableForWrite() >= len) Serial.write((const uint8_t *)line, len);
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

  void toggle() {
    memset(opened, 0, sizeof(opened));
    if (enabled) {
      enabled = false;
      collected = 0;
    } else {
      enabled = true;
      collected = 0;
    }
  }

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

// Одинаковая шкала −48…0 дБ для обеих метрик. Спад по прошедшему времени,
// атака сразу. Кнопки изменяют только экран, в COM идут исходные максимумы.
static void musicDisplay(void *) {
  constexpr int ok = 15, plus = 5, minus = 13;
  pinMode(ok, INPUT_PULLUP);
  pinMode(plus, INPUT_PULLUP);
  pinMode(minus, INPUT_PULLUP);
  musicOled.init(400000, 21, 22);
  musicOled.font(SF_Font_x2_P16);
  int view = 0, gain = 0, lastKey = 0;
  // Время спада от полной высоты до нуля. Дробные пиксели сохраняем между кадрами.
  constexpr int releaseMs[] = {0, 80, 160, 320, 640, 960};
  constexpr int lastRate = sizeof(releaseMs)/sizeof(releaseMs[0])-1;
  int rate = 4;
  float bars[2][8] = {};
  uint32_t previous = millis();
  static MusicGate gate;
  uint32_t pressedAt = 0;
  bool longPress = false;
  MusicFrame frame;
  for (;;) {
    xQueueReceive(musicQueue, &frame, portMAX_DELAY);
    const uint32_t now = millis();
    const uint32_t elapsed = now - previous;
    previous = now;
    const int key = !digitalRead(ok) ? 1 : !digitalRead(plus) ? 2 : !digitalRead(minus) ? 3 : 0;
    if (key && key != lastKey) {
      pressedAt = now;
      longPress = false;
    }
    // Удержание меняет один параметр один раз. При отпускании усиление не скачет.
    if (key && !longPress && now-pressedAt >= (key == 1 ? 1500U : 700U)) {
      longPress = true;
      if (key == 1) {
        gate.toggle();
        memset(bars, 0, sizeof(bars));
      } else {
        rate = constrain(rate+(key == 2 ? 1 : -1), 0, lastRate);
      }
    }
    if (!key && lastKey == 1 && !longPress) view = (view+1)%3;
    if (!key && lastKey >= 2 && !longPress)
      gain = constrain(gain+(lastKey == 2 ? 3 : -3), -18, 18);
    lastKey = key;
    musicOled.clear();
    if (gate.enabled && gate.collected < MusicGate::count) {
      gate.learn(frame);
      musicOled.cursor(0, 8, StrLeft);
      musicOled.print("CAL");
      musicOled.drawPrint();
      musicOled.rect(0, 40, 128*gate.collected/MusicGate::count, 16, ADD_UP, FILL);
      musicOled.display();
      continue;
    }
    char title[16];
    // Справа постоянно видно время спада в мс. Ноль отключает визуальное затухание.
    snprintf(title, sizeof(title), "%s %+d%s %d", view == 0 ? "PE" : view == 1 ? "P" : "E",
             gain, gate.enabled ? "G" : "", releaseMs[rate]);
    musicOled.cursor(0, 0, StrLeft);
    musicOled.print(title);
    musicOled.drawPrint();
    const float fall = releaseMs[rate] ? 47.0f*elapsed/releaseMs[rate] : 47.0f;
    for (int b = 0; b < 8; ++b) {
      for (int m = 0; m < 2; ++m) {
        const float db = m ? frame.energy[b] : frame.peak[b];
        const int h = gate.pass(m,b,db) ? constrain((int)lroundf(db+gain+48), 0, 47) : 0;
        float &level = bars[m][b];
        level = fmaxf((float)h, level-fall);
        const int bar = lroundf(level);
        if (!bar || (view && view != m+1)) continue;
        const int x = 16*b + (view ? 1 : 7*m);
        musicOled.rect(x, 63-bar, view ? 14 : 6, bar, ADD_UP, FILL);
      }
      musicOled.rect(16*b, 63, 13, 1, ADD_UP, FILL);
    }
    musicOled.display();
  }
}

static esp_err_t startMusicDisplay() {
  musicQueue = xQueueCreate(1, sizeof(MusicFrame));
  if (!musicQueue) return ESP_ERR_NO_MEM;
  return xTaskCreatePinnedToCore(musicDisplay, "MusicOLED", 6144, nullptr, 1,
                                 nullptr, 0) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
