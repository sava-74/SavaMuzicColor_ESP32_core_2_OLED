#pragma once

//****************************************************************************************
// --- Выбор эффекта и режим настройки ---
//****************************************************************************************
enum MenuMode {
  MENU_MODE_EFFECT,                                           // Режим выбора эффекта (по умолчанию)
  MENU_MODE_SETTINGS                                          // Режим настроек (вход по длинному OK)
};
MenuMode currentMenuMode = MENU_MODE_EFFECT;                  // Текущий режим меню

//****************************************************************************************
// --- Пункты меню настроек ---
//****************************************************************************************
enum MenuItem {
  MENU_BRIGHTNESS,                                            // Яркость
  MENU_GAIN,                                           // Усиление
  MENU_BACKGROUND,                                            // Фон
  MENU_VIEW, MENU_RELEASE, MENU_GATE, MENU_LEARN
};
// После последнего пункта переходим к первому.
constexpr int MENU_COUNT = MENU_LEARN + 1;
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
// --- Вывод эффекта и настроек на OLED ---
//****************************************************************************************
void Menu_OLED() {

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
        oled.cursor(0, 8, StrCenter);

        switch (currentMenuItem) {
            case MENU_BRIGHTNESS:   oled.print("Яркость");    break;

            case MENU_GAIN:    oled.print("Усиление"); break;
            case MENU_VIEW:    oled.print("Сигнал"); break;
            case MENU_RELEASE: oled.print("Спад"); break;
            case MENU_GATE:    oled.print("Шумопорог"); break;
            case MENU_LEARN:   oled.print("Замер шума"); break;
            case MENU_BACKGROUND:   oled.print("Фон");        break;
        }
        oled.drawPrint();

        oled.cursor(0, 40, StrCenter);

        switch (currentMenuItem) {
            case MENU_BRIGHTNESS:
                oled.print(currentSettings.brightness);
                oled.print("%");
                break;

            case MENU_GAIN:
              if (audio.gain > 0) oled.print("+");
              oled.print(audio.gain);
              oled.print(" дБ");
              break;
            case MENU_VIEW:
              oled.print(audio.view == 2 ? "Энергия" : "Пик");
              break;
            case MENU_RELEASE:
              if (currentSettings.oledDecayMs) {
                oled.print(currentSettings.oledDecayMs);
                oled.print(" мс");
              } else oled.print("Выкл.");
              break;
            case MENU_GATE:
              oled.print(audio.enabled ? "Вкл." : audio.calibrated ? "Выкл." : "Нет замера");
              break;
            case MENU_LEARN: oled.print("+ Старт"); break;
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
          case MENU_BACKGROUND:
            currentSettings.backgroundColor = (currentSettings.backgroundColor+step+NUM_BG_OPTIONS)%NUM_BG_OPTIONS;
            break;
          case MENU_GAIN: audio.gain = constrain(audio.gain+3*step, -18, 18); break;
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
            if (butPlus) {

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
                         audio.gain != soundBefore.gain || audio.view != soundBefore.view ||
                         audio.enabled != soundBefore.enabled;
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
