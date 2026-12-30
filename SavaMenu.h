#pragma once

//****************************************************************************************
// --- Выбор эффекта и режим настройки ---
//****************************************************************************************
enum MenuMode {
  MENU_MODE_EFFECT,                                           // Режим выбора эффекта (по умолчанию)
  MENU_MODE_BANDS,
  MENU_MODE_THRESHOLDS,
  MENU_MODE_SETTINGS                                          // Режим настроек (вход по длинному OK)
};
MenuMode currentMenuMode = MENU_MODE_EFFECT;                  // Текущий режим меню

//****************************************************************************************
// --- Пункты меню настроек ---
//****************************************************************************************
enum MenuItem {
  MENU_BRIGHTNESS, MENU_BACKGROUND, MENU_BACKGROUND_BRIGHTNESS, MENU_VIEW,
  MENU_GATE, MENU_LEARN, MENU_CORRECTION, MENU_GAIN, MENU_RANGE, MENU_RELEASE
};
// После последнего пункта переходим к первому.
constexpr int MENU_COUNT = MENU_RELEASE + 1;
static uint8_t selectedBand;
static bool firstBandFrame;
MenuItem currentMenuItem = MENU_BRIGHTNESS;                   // Текущий пункт меню

//****************************************************************************************
// --- Время полного спада столбиков OLED в миллисекундах ---
//****************************************************************************************
constexpr uint16_t oledTimes[] = {
  0, 40, 80, 120, 160, 200, 250, 320, 400, 500, 640, 800, 1000, 1500, 2000
};

//****************************************************************************************
// --- Переход к соседнему времени спада кнопками «−» и «+» ---
//****************************************************************************************
static void stepOledDecay(int step) {
  // При первой загрузке можем получить старое значение 960 мс между 800 и 1000.
  // Сохраняем его до нажатия кнопки. На концах таблицы останавливаемся.
  auto &ms = currentSettings.oledDecayMs;
  if (step > 0) {
    for (auto next : oledTimes) {
      if (next > ms) { ms = next; break; }
    }
  } else {
    uint16_t previous = 0;
    for (auto next : oledTimes) {
      if (next >= ms) break;
      previous = next;
    }
    ms = previous;
  }
}

//****************************************************************************************
// --- Вывод восьми полос на OLED ---
//****************************************************************************************
// Уровни 0…255, скорость падения пиков 10.
void Vizual_OLED() {
  gfx.equalizer8(spectrum.levels, true, 10, currentSettings.oledDecayMs);
}

//****************************************************************************************
// --- Шкала фона и порогов от −120 до 0 дБFS ---
//****************************************************************************************
static uint8_t noiseHeight(int db10) {
  return ((constrain(db10, -1200, 0) + 1200) * 255 + 600) / 1200;
}

//****************************************************************************************
// --- Коррекция шума, усиление и диапазон восьми полос ---
//****************************************************************************************
static void drawBandSettings() {
  static const char *const frequencies[] = {
    "до 250", "250-500", "500-1000", "1000-2000",
    "2000-3000", "3000-5000", "5000-8000", "8000-12000"
  };
  const bool gain = currentMenuItem == MENU_GAIN;
  const bool correction = currentMenuItem == MENU_CORRECTION;
  const bool range = currentMenuItem == MENU_RANGE;
  // Чем уже шкала в дБ, тем выше столбик при том же звуке.
  const int value = correction ? audio.correctionDb[selectedBand] :
                    gain ? audio.gainDb[selectedBand] : ((48 - audio.spanDb[selectedBand]) * 100 + 18) / 36;
  oled.font(SF_Font_P8);
  oled.cursor(0, 0, StrCenter);
  oled.print("Канал ");
  oled.print(selectedBand + 1);
  oled.print(value > 0 && !range ? " +" : " ");
  oled.print(value);
  oled.print(range ? "%" : " дБ");
  oled.drawPrint();
  oled.cursor(0, 8, StrCenter);
  oled.print(frequencies[selectedBand]);
  oled.print(" Гц");
  oled.drawPrint();

  uint8_t setting[NUM_BANDS], input[NUM_BANDS];
  const int mode = audio.view == 2;
  for (int i = 0; i < NUM_BANDS; ++i) {
    if (correction) {
      setting[i] = noiseHeight(audio.openingLimit(mode, i));
      input[i] = noiseHeight(spectrum.noise[mode][i]);
      continue;
    }
    const int offset = gain ? audio.gainDb[i] + 18 : 48 - audio.spanDb[i];
    setting[i] = (offset * 255 + 18) / 36;
  }
  // При входе сразу выводим обе шкалы, затем опускаем их со скоростью основного экрана.
  gfx.equalizer8Dual(setting, correction ? input : spectrum.levels, false, 1,
                     firstBandFrame ? 0 : currentSettings.oledDecayMs, 19, 44);
  firstBandFrame = false;
  // Метку 0 дБ ставим только на левой половине пары.
  if (gain) {
    for (int i = 0; i < NUM_BANDS; ++i) oled.hLine(16 * i + 1, 38, 6);
  }
  oled.rect(16 * selectedBand, 17, 16, 47);
}

//****************************************************************************************
// --- Настройка времени спада по живому сигналу ---
//****************************************************************************************
static void drawOledDecay() {
  const uint16_t ms = currentSettings.oledDecayMs;
  oled.font(SF_Font_P8);
  oled.cursor(0, 0, StrCenter);
  oled.print("Спад ");
  if (ms) {
    oled.print(ms);
    oled.print(" мс");
  } else oled.print("Выкл.");
  oled.drawPrint();

  // Под подпись и шкалу оставляем по 8 пикселей. Обе половины полосы ведём по одному уровню.
  gfx.equalizer8Dual(spectrum.levels, spectrum.levels, false, 10, ms, 8, 48);

  // Для сохранённых 960 мс ставим указатель между 800 и 1000 мс.
  constexpr int last = sizeof(oledTimes) / sizeof(oledTimes[0]) - 1;
  int index = 0;
  while (index < last && oledTimes[index] < ms) ++index;
  const int position = 2 * index - (oledTimes[index] > ms);
  oled.cursor(0, 56, StrLeft);
  oled.print("-");
  oled.drawPrint();
  gfx.progressBar_H(8, 56, 111, 7, (50 * position + last / 2) / last);
  oled.cursor(120, 56, StrLeft);
  oled.print("+");
  oled.drawPrint();
}

//****************************************************************************************
// --- Замер шума и пороги открытия полос ---
//****************************************************************************************
static void drawNoise(bool live) {
  constexpr int total = Analyzer::MusicGate::count;
  const int count = spectrum.progress;
  uint8_t bars[2][NUM_BANDS] = {};
  // Для обеих половин используем шкалу от −120 до 0 дБFS. Слева пик, справа энергия.
  if (!live || count) {
    for (int m = 0; m < 2; ++m)
      for (int i = 0; i < NUM_BANDS; ++i) {
        bars[m][i] = noiseHeight(live ? spectrum.noise[m][i] : audio.openingLimit(m, i));
      }
  }
  oled.font(SF_Font_P8);
  oled.cursor(0, 0, StrCenter);
  if (live) {
    oled.print("Тишина ");
    oled.print(((total - count) * 40 + 999) / 1000);
    oled.print(" с");
  } else oled.print("Шумопорог");
  oled.drawPrint();
  gfx.equalizer8Dual(bars[0], bars[1], false, 1, 0, 8, 48);
  if (live) gfx.progressBar_H(0, 60, 128, 3, 100 * count / total, false);
  else {
    oled.cursor(0, 56, StrCenter);
    oled.print("Пик / Энергия");
    oled.drawPrint();
  }
}

//****************************************************************************************
// --- Вывод эффекта и настроек на OLED ---
//****************************************************************************************
void Menu_OLED() {
    if (currentMenuMode == MENU_MODE_THRESHOLDS) return drawNoise(false);
    if (currentMenuMode == MENU_MODE_BANDS) return drawBandSettings();
    if (currentMenuMode == MENU_MODE_SETTINGS && currentMenuItem == MENU_RELEASE)
      return drawOledDecay();

    static uint32_t shownRevision;
    bool anyButtonReset = shownRevision != revision;
    shownRevision = revision;
    oled.font(SF_Font_x2_P16);                            // Крупный шрифт 16px

    // Выбор эффекта
    if (currentMenuMode == MENU_MODE_EFFECT) {            // Режим выбора эффекта
        oled.cursor(0, 8, StrCenter);                     // Позиция для текста
        oled.print("Эффект");                             // Заголовок
        oled.drawPrint();                                 // Переносим текст в буфер OLED

        oled.cursor(0, 40, StrScroll);                    // Позиция для текста эффекта
        const char* effectNames[] = { "Цвето-Музыка", "Стробоскоп", "VU-Метр", "Живые искры", "Звезды", "Авто-Переключение"};
        oled.scroll(true, anyButtonReset);                // Включаем скроллинг, если нет нажатий кнопок
        oled.print(effectNames[currentSettings.currentEffect]); // Название эффекта
        oled.drawPrint();
    }

    // Настройки
    else if (currentMenuMode == MENU_MODE_SETTINGS) {
        const bool scrollTitle = currentMenuItem == MENU_BACKGROUND_BRIGHTNESS || currentMenuItem == MENU_CORRECTION;
        oled.cursor(0, 8, scrollTitle ? StrScroll : StrCenter);
        if (scrollTitle) oled.scroll(true, anyButtonReset);

        switch (currentMenuItem) {
            case MENU_BRIGHTNESS:   oled.print("Яркость");    break;

            case MENU_CORRECTION: oled.print("Коррекция шума"); break;
            case MENU_RANGE:   oled.print("Диапазон"); break;
            case MENU_GAIN:    oled.print("Усиление"); break;
            case MENU_VIEW:    oled.print("Сигнал"); break;
            case MENU_RELEASE: break;
            case MENU_GATE:    oled.print("Шумопорог"); break;
            case MENU_LEARN:   oled.print("Замер шума"); break;
            case MENU_BACKGROUND_BRIGHTNESS:
              oled.print("Яркость фона");
              break;
            case MENU_BACKGROUND:   oled.print("Фон");        break;
        }
        oled.drawPrint();

        oled.cursor(0, 40, StrCenter);

        switch (currentMenuItem) {
            case MENU_BRIGHTNESS:
                oled.print(currentSettings.brightness);
                oled.print("%");
                break;

            case MENU_CORRECTION:
              if (!audio.calibrated) {
                oled.print("Нет замера");
                break;
              }
              [[fallthrough]];
            case MENU_LEARN:
            case MENU_GAIN:
            case MENU_RANGE:
              oled.print("- Нажми +");
              break;
            case MENU_VIEW:
              oled.print(audio.view == 2 ? "Энергия" : "Пик");
              break;
            case MENU_RELEASE: break;
            case MENU_GATE:
              oled.print(audio.enabled ? "Вкл." : audio.calibrated ? "Выкл." : "Нет замера");
              break;
            case MENU_BACKGROUND_BRIGHTNESS:
                oled.print(currentSettings.backgroundPercent);
                oled.print("%");
                break;
            case MENU_BACKGROUND: {
                if (currentSettings.backgroundColor < 4) {
                    const char* backgroundNames[] = { "Зеленый", "Красный", "Синий", "Белый" };
                    oled.print(backgroundNames[currentSettings.backgroundColor]);
                } else {
                    oled.print("Выкл.");
                }
                break;
            }
        }
        oled.drawPrint();
    }

}

//****************************************************************************************
// --- Экран «Тишина» ---
//****************************************************************************************
void IDLE_OLED(){
    oled.font(SF_Font_x2_P16);                        // Крупный шрифт 16px
    oled.cursor(0, 22, StrCenter);                    // Позиция для текста
    oled.print("ЧЁ МОЛЧИМ?");
    oled.drawPrint();                                 // Переносим надпись в буфер OLED
}

//****************************************************************************************
// --- Обработка кнопок и выбор пункта меню ---
//****************************************************************************************
bool buttonsH(){

  // Читаем кнопки
  bool butMinus = trigRT_minus.RT(btn_minus.read());        // Минус → уменьшение значения
  bool butPlus = trigRT_plus.RT(btn_plus.read());           // Плюс → увеличение значения

  // Длинное нажатие OK (1 с) открывает настройки.
  uint8_t okEvent = btn_ok.readLong();                      // OK → короткое/длинное нажатие
  bool butOkShort = (okEvent == BTN_CLICK);                 // Короткое нажатие
  bool butOkLong = (okEvent == BTN_LONG);                   // Длинное нажатие

  bool anyButton = butMinus || butPlus || butOkShort || butOkLong;  // Любая кнопка нажата

  if (anyButton) ++revision;

  if (anyButton) {
    // На границе диапазона продлеваем показ меню.
    // Если значение осталось прежним, команду на ядро 1 не отправляем.
    const Settings before = currentSettings;
    const AudioSettings soundBefore = audio;

    // Выбор эффекта
    if (currentMenuMode == MENU_MODE_EFFECT) {

      // Сразу включаем следующий эффект.
      if (butPlus) {
        currentSettings.currentEffect = (currentSettings.currentEffect + 1) % NUM_EFFECTS;
      }

      // Переходим к предыдущему эффекту.
      if (butMinus) {
        if (currentSettings.currentEffect > 0) currentSettings.currentEffect--;
        else currentSettings.currentEffect = NUM_EFFECTS - 1;
      }

      // Коротким нажатием OK вызываем меню без смены эффекта.

      if (butOkLong) {
        currentMenuMode = MENU_MODE_SETTINGS;
        currentMenuItem = MENU_BRIGHTNESS; // Начинаем с яркости
      }
    }

    // Из просмотра любой кнопкой возвращаемся к приглашению, замер не запускаем.
    else if (currentMenuMode == MENU_MODE_THRESHOLDS) {
      currentMenuMode = MENU_MODE_SETTINGS;
    }
    else if (currentMenuMode == MENU_MODE_BANDS) {
      if (butOkLong) currentMenuMode = MENU_MODE_SETTINGS;
      else if (butOkShort) selectedBand = (selectedBand + 1) % NUM_BANDS;
      else if (butPlus != butMinus) {
        const int step = butPlus ? 3 : -3;
        if (currentMenuItem == MENU_CORRECTION) {
          auto &margin = audio.correctionDb[selectedBand];
          margin = constrain(margin + step, 0, 24);
        } else if (currentMenuItem == MENU_GAIN) {
          auto &gain = audio.gainDb[selectedBand];
          gain = constrain(gain + step, -18, 18);
        } else {
          auto &span = audio.spanDb[selectedBand];
          // Со старых 47 дБ переходим к ближайшей ступени в сторону нажатия.
          if (span == 47) span = butPlus ? 45 : 48;
          else span = constrain(span - step, 12, 48);
        }
      }
    }

    // Настройки
    else if (currentMenuMode == MENU_MODE_SETTINGS) {

      // OK короткое → следующий пункт настроек
      if (butOkShort) {

        currentMenuItem = (MenuItem)((currentMenuItem + 1) % MENU_COUNT);
      }
      // Кнопками «+» и «−» меняем выбранный параметр.
      if (butPlus != butMinus) {
        const int step = butPlus ? 1 : -1;
        switch (currentMenuItem) {
          case MENU_BRIGHTNESS:
            currentSettings.brightness = constrain(currentSettings.brightness+5*step, 50, 100);
            break;
          case MENU_BACKGROUND_BRIGHTNESS: {
            // Между 15 и 20 % оставляем точную исходную яркость.
            auto &percent = currentSettings.backgroundPercent;
            if (percent == 16) percent = butPlus ? 20 : 15;
            else if ((percent == 15 && butPlus) || (percent == 20 && butMinus)) percent = 16;
            else percent = constrain(percent + 5 * step, 0, 100);
            break;
          }
          case MENU_BACKGROUND:
            currentSettings.backgroundColor = (currentSettings.backgroundColor+step+NUM_BG_OPTIONS)%NUM_BG_OPTIONS;
            break;
          case MENU_CORRECTION:
            if (!audio.calibrated) break;
            [[fallthrough]];
          case MENU_GAIN:
          case MENU_RANGE:
            firstBandFrame = true;
            currentMenuMode = MENU_MODE_BANDS;
            break;
          case MENU_VIEW: audio.view = audio.view == 2 ? 1 : 2; break;
          case MENU_RELEASE: stepOledDecay(step); break;
          case MENU_GATE:
            // При выключении сохраняем пороги. Если замера ещё нет, запускаем калибровку.
            if (butMinus || audio.calibrated) {
              audio.enabled = butPlus;
              break;
            }
            [[fallthrough]];
          case MENU_LEARN:
            if (butMinus && audio.calibrated) {
              currentMenuMode = MENU_MODE_THRESHOLDS;
            } else if (butPlus) {
              measuring = true;
              spectrum.progress = 0;
            }
            break;
        }
      }
    }

    const bool changed = currentSettings.currentEffect != before.currentEffect ||
                         currentSettings.brightness != before.brightness ||
                         currentSettings.backgroundColor != before.backgroundColor ||
                         currentSettings.backgroundPercent != before.backgroundPercent ||
                         !(audio == soundBefore);
    // Повторный замер запускаем и без изменения настроек.
    // Новые пороги сохраняем после получения результата с ядра 1.
    // Спад дисплея обрабатываем на ядре 0. Для него команда на ядро 1 не нужна.
    if (before.oledDecayMs != currentSettings.oledDecayMs) dirty = true;
    if (measuring) {
      sendCommand(LEARN_NOISE);
    } else if (changed) {
      dirty = true;
      sendCommand(APPLY_SETTINGS);
    }
  }

  return anyButton;  // Возвращаем флаг нажатия любой кнопки
}
