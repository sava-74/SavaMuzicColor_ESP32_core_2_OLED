/*
#####################################################################
// SavaMuzicColor_ESP32_core_2_OLED.ino
// Версия 2.0.0
// Автор: SavaLab
// https://github.com/sava-74/SavaMuzicColor_ESP32_core_2_OLED.git
######################################################################
*/

//****************************************************************************************
// --- Диагностика через Serial ---
//****************************************************************************************
// 1 — включаем Serial (115200 бод), 0 — порт не открываем.
// При 0 отключаем и минутные замеры, и команду B.
#ifndef SAVA_SERIAL
#define SAVA_SERIAL 1
#endif

// SAVA_PERF = 1 — выводим отчёт за минуту, 0 — оставляем только служебные сообщения.
#if !SAVA_SERIAL
#undef SAVA_PERF
#define SAVA_PERF 0
#endif
#ifndef SAVA_PERF
#define SAVA_PERF 1
#endif

//****************************************************************************************
// --- Подключение библиотек ---
//****************************************************************************************
#include "SavaGFX_OLED.h"
#include "SavaOLED_ESP32.h"                                // библиотека дисплея OLED
#include "Fonts/SF_Font_P8.h"                              // шрифт 8px
#include "Fonts/SF_Font_x2_P16.h"                          // шрифт 16px
#include "esp_dsp.h"                                       // Расчёт FFT
#include <math.h>                                          // Окно Ханна и пересчёт уровней
#include "esp_timer.h"                                     // Отсчёт времени в микросекундах
#include <SavaTrig.h>                                      // Триггеры кнопок и выхода из меню
#include <SavaTime.h>                                      // Библиотека таймеров
#include <SavaButton.h>                                    // Библиотека кнопок
#include <EEPROM.h>                                        // Настройки платы и звука
#include <SavaLED_ESP32.h>                                 // библиотека управления светодиодной лентой

//****************************************************************************************
// --- Дисплей, выход ленты и настройки EEPROM ---
//****************************************************************************************
SavaOLED_ESP32 oled(128, 64);                              // объявляем дисплей
SavaGFX_OLED gfx(&oled); // Восемь столбиков с пиковыми отметками.
#define LED_PIN                 14                         // GPIO14, данные на оба выхода ленты
#define NUM_BANDS               8                          // количество каналов

#define EEPROM_SIZE 96  // Настройки платы с адреса 0, параметры звука с адреса 24
#define EEPROM_MAGIC_KEY        0x1A2E                     // Метка сохранённых настроек платы
constexpr uint16_t MAX_LEDS = 600; // Предельная длина одной ленты, пикселей
static uint16_t NUM_LEDS = 60;                           // Количество светодиодов на одном плече

//****************************************************************************************
// --- Яркость фона и таймеры эффектов ---
//****************************************************************************************
#define BACKGROUND_BRIGHTNESS   40                         // яркость фона
#define TIMERAUTOCYCLE          30000                       // Интервал смены эффекта в режиме «Авто», мс
#define IDLE_TIMEOUT            20000                      // Через 20 с тишины включаем кометы
SavaLED_ESP32 strip;

//****************************************************************************************
// --- Кнопки управления ---
//****************************************************************************************
#define BTN_PLUS_PIN    5                                     // кнопка плюс
#define BTN_MINUS_PIN   13                                    // кнопка минус
#define BTN_OK_PIN      15                                    // кнопка ок
const int NUM_EFFECTS = 6;                                    // Пять эффектов и режим «Авто»
const int NUM_BG_OPTIONS = 5;                                 // Четыре цвета фона и «Выкл.» (0…4)
SavaButton btn_minus;                                         // кнопка минус
SavaButton btn_ok;                                            // кнопка ок
SavaButton btn_plus;                                          // кнопка плюс
SavaTrig trigRT_minus;                                        // триггер переднего фронта для минус
SavaTrig trigRT_plus;                                         // триггер переднего фронта для плюс

//****************************************************************************************
// --- Таймер меню и режим тишины ---
//****************************************************************************************
SavaTime menuTimeoutTimer;                                    // Время показа меню после последнего нажатия
SavaTrig menuExitTrigger;                                     // Триггер для отслеживания момента выхода из меню
const uint32_t MENU_TIMEOUT = 5000;                           // Закрываем меню через 5 с без нажатий
bool FlagIDLE = false;                                        // Флаг бездействия

//****************************************************************************************
// --- Цвета частотных каналов и фона ---
//****************************************************************************************
const uint32_t channel_colors[NUM_BANDS] = {
  RED,GREEN,WHITE,YELLOW,BLUE,ORANGE,LIME,CYAN
  };
const uint32_t backgr_colors[NUM_BG_OPTIONS] = {
  LIME, RED, BLUE, WHITE, BLACK                               // 4 цвета + "Выкл"
  };
const uint8_t backgr_colors_rgb[NUM_BG_OPTIONS][3] = {
  {  0, 255,   0}, // 0: LIME
  {220,  20,  60}, // 1: CRIMSON
  {  0, 255, 255}, // 2: CYAN
  {255, 255, 255}, // 3: WHITE
  {  0,   0,   0}  // 4: BLACK (Выкл)
};

//****************************************************************************************
// --- Таймеры тишины и автоматической смены эффектов ---
//****************************************************************************************
SavaTime idleTimer;                                           // Выдержка перед включением комет
SavaTime autoCycleTimer;                                      // Смена эффектов в режиме «Авто»

//****************************************************************************************
// --- Уровень и атака одной полосы для эффектов ленты ---
//****************************************************************************************
struct BandData {
  uint8_t level;                                              // Нормализованный уровень 0-255
  bool isNewPeak;                                             // Флаг резкой атаки (для триггеров эффектов)

  uint8_t attack; // Максимум без затухания с момента последнего кадра ленты.
};

//****************************************************************************************
// --- Настройки платы в EEPROM ---
//****************************************************************************************
struct Settings {                                             // Структура для хранения настроек
  // Сравниваем значения полей, пропускаем байты выравнивания.
  bool operator==(const Settings&) const = default;

  uint8_t brightness, currentEffect, reservedSensitivity, backgroundColor;
  uint16_t numLeds;                                           // количество светодиодов (60-600)      

  uint8_t reservedFilter; // Не сдвигаем ключ и длину ленты у прошитых устройств.
  uint16_t magic_key;                                         // "магический ключ" для проверки целостности данных  
  };
Settings currentSettings;                                     // Текущие настройки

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
// --- Искры для эффекта «Танцы плюс» ---
//****************************************************************************************
#define N_SPARKS 30                                           // Максимальное число искр на ленте

struct Spark {
  bool active;                                                // Активна ли искра?
  float speed;                                                // Скорость искры, пикселей за кадр
  int age;                                                    // Возраст в кадрах
  uint32_t color;                                             // Цвет искры
};

Spark sparks[N_SPARKS];                                       // Состояние искр

// Базовая скорость "искры" в пикселях за кадр, в зависимости от канала (частоты)
const float base_speed_by_channel[NUM_BANDS] = {
  0.08f,  // Канал 0 (бас) - медленные
  0.10f,
  0.12f,
  0.16f,  // Канал 3 (середина)
  0.18f,
  0.20f,
  0.22f,
  0.24f   // Канал 7 (верх) - быстрые
};

//****************************************************************************************
// --- Звёзды на ленте ---
//****************************************************************************************
#define MAX_STARS 40                                          // Максимальное число звёзд на ленте

struct Star {
  bool active;                                                // Активна ли звезда?
  int position;                                               // Позиция на ленте
  int brightness;                                             // Текущая яркость (0-255)
  uint32_t color;                                             // Цвет звезды
};

Star starPool[MAX_STARS]; // Состояние звёзд

//****************************************************************************************
// --- Обработка звука и замеры быстродействия ---
//****************************************************************************************
#if SAVA_PERF
#include "SavaPerf.h"
#endif
#include "SavaAudio.h"
static_assert(sizeof(Settings) <= 24 && 24 + sizeof(AudioSettings) <= EEPROM_SIZE);

//****************************************************************************************
// --- ОБМЕН МЕЖДУ ЯДРАМИ. Команды, уровни полос и пороги шума ---
//****************************************************************************************
// Команды передаём по порядку, для OLED оставляем в очереди последний кадр.
enum CommandType { INIT_DEVICE, PREVIEW_LENGTH, START_AUDIO, APPLY_SETTINGS, LEARN_NOISE, PAUSE_DMA };
struct Command {
  CommandType type;
  Settings settings;
  AudioSettings sound;
};
struct Spectrum {
  uint8_t levels[NUM_BANDS]; // Максимумы за 40 мс, диапазон 0…255.
  bool idle;
  int progress;              // Число накопленных кадров фона из 150.
};
static QueueHandle_t commands, spectra, calibration;
static SemaphoreHandle_t paused;
static Settings ledSettings; // Рабочая копия ядра 1 для эффектов.

//****************************************************************************************
// --- Функции эффектов ленты ---
//****************************************************************************************
void ColorMuzik(BandData* band_data);                       // эффект ЦветМузыка
void effect_Stroboscope(BandData* band_data);               // эффект Стробоскоп
void effect_VuMeter_Gradient(BandData* band_data);          // эффект VU-Метр Градиент        
void spawnSparks(BandData* band_data);                      // Создание искр для «Танцы+»
void effect_DanceParty();                                   // эффект Танцы+
void spawnStars(BandData* band_data);                       // Создание звёзд
void effect_Stars();                                        // эффект Звезды

//****************************************************************************************
// --- ЯДРО 0. Дисплей, кнопки, меню и EEPROM ---
//****************************************************************************************
static Spectrum spectrum;
static AudioSettings audio; // Параметры звука для меню на ядре 0
static bool measuring;
static uint32_t revision;
static bool dirty;
// Для сравнения берём значения после загрузки или успешной записи.
static Settings savedSettings;
static AudioSettings savedAudio;
static bool snapshotValid;

//****************************************************************************************
// --- Запоминаем настройки для сравнения при выходе из меню ---
//****************************************************************************************
static void rememberSettings() {
  savedSettings = currentSettings;
  savedAudio = audio;
  snapshotValid = true;
}

//****************************************************************************************
// --- Функции меню и сохранения настроек ---
//****************************************************************************************
void IDLE_OLED();                                           // отрисовка экрана IDLE на OLED
bool buttonsH();                                            // обработка кнопок
void saveSettings();                                        // сохранение настроек в EEPROM
void loadSettings();                                        // загрузка настроек из EEPROM

//****************************************************************************************
// --- Передача команды и настроек на ядро 1 ---
//****************************************************************************************
static void sendCommand(CommandType type) {
  Command cmd = {type, currentSettings, audio};
  xQueueSend(commands, &cmd, portMAX_DELAY);
}

//****************************************************************************************
// --- Вывод восьми полос на OLED ---
//****************************************************************************************
// Уровни 0…255, скорость падения пиков 10.
void Vizual_OLED() {
  gfx.equalizer8(spectrum.levels, true, 10);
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
              oled.print(releaseMs[audio.rate]);
              oled.print(" мс");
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
          case MENU_RELEASE: audio.rate = constrain(audio.rate+step, 0, 5); break;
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
                         audio.rate != soundBefore.rate || audio.enabled != soundBefore.enabled;
    // Повторный замер запускаем и без изменения настроек.
    // Новые пороги сохраняем после получения результата с ядра 1.
    if (measuring) {
      sendCommand(LEARN_NOISE);
    } else if (changed) {
      dirty = true;
      sendCommand(APPLY_SETTINGS);
    }
  }

  return anyButton;  // Возвращаем флаг нажатия любой кнопки
}

//****************************************************************************************
// --- Запись настроек платы и звука в EEPROM ---
//****************************************************************************************
void saveSettings() {
  // Ставим метку, по которой при включении проверяем наличие настроек.
  currentSettings.magic_key = EEPROM_MAGIC_KEY;
  // С адреса 0 пишем настройки платы, с 24 — параметры звука и пороги шума.
  EEPROM.put(0, currentSettings);

  EEPROM.put(24, audio);
  dirty = !EEPROM.commit();
  // После ошибки оставляем запрос на запись до следующего выхода из меню.
  if (dirty) snapshotValid = false;
  else rememberSettings();
#if SAVA_SERIAL
  if (dirty) Serial.println("EEPROM write failed");
#endif
}

//****************************************************************************************
// --- Чтение и проверка настроек при включении ---
//****************************************************************************************
void loadSettings() {
  Settings storedSettings;
  EEPROM.get(0, storedSettings);

  if (storedSettings.magic_key == EEPROM_MAGIC_KEY) {
    currentSettings = storedSettings;
    
    // Проверяем диапазоны перед выводом меню и запуском ленты.

    currentSettings.brightness = constrain(currentSettings.brightness, 50, 100);
    if (currentSettings.currentEffect >= NUM_EFFECTS) currentSettings.currentEffect = 0;
    if (currentSettings.backgroundColor >= NUM_BG_OPTIONS) currentSettings.backgroundColor = NUM_BG_OPTIONS - 1;
    if (currentSettings.numLeds < 60 || currentSettings.numLeds > MAX_LEDS) currentSettings.numLeds = 60;

    AudioSettings saved;
    EEPROM.get(24, saved);
    bool valid = saved.key == audio.key && saved.rate <= 5 && saved.view <= 2 &&
                 saved.gain >= -18 && saved.gain <= 18 && saved.gain%3 == 0 &&
                 saved.calibrated <= 1 && saved.enabled <= saved.calibrated;
    for (auto &row : saved.threshold)
      for (int v : row) if (v < -1200 || v > 200) valid = false;
    if (valid) {
      // Для старой настройки 0 выбираем режим «Пик».
      if (saved.view == 0) saved.view = 1;
      audio = saved;
    }
    // Запоминаем значения после проверки диапазонов.
    rememberSettings();
  } else {
    // Если метки нет, записываем начальные настройки.

    currentSettings.brightness = 100;
    currentSettings.currentEffect = 0;
    currentSettings.backgroundColor = NUM_BG_OPTIONS - 1;
    currentSettings.numLeds = 60;
    
    saveSettings();
  }
}

//****************************************************************************************
// --- Подготовка дисплея, кнопок и настроек при включении ---
//****************************************************************************************
static void initInterface() {
  oled.init(400000, 21, 22);                       // I²C 400 кГц, SDA — GPIO21, SCL — GPIO22
  oled.clear();
  oled.scrollSpeed(5);                            // Скорость скроллинга

  oled.font(SF_Font_P8);
  oled.cursor(0, 0, StrLeft);
  btn_minus(BTN_MINUS_PIN, PLUS);                 // GPIO13, подтяжка к плюсу
  btn_ok(BTN_OK_PIN, PLUS);                       // GPIO15, подтяжка к плюсу
  btn_plus(BTN_PLUS_PIN, PLUS);                   // GPIO5, подтяжка к плюсу
  btn_ok.setLong(1000);                           // Длинное нажатие 1000 мс
  oled.print("Настройка кнопок...");
  oled.drawPrint();
  oled.display();
  delay(500);

  Analyzer::check(EEPROM.begin(EEPROM_SIZE) ? ESP_OK : ESP_FAIL, "EEPROM");
  oled.cursor(0, 9, StrLeft);
  oled.print("Подключение памяти...");
  oled.drawPrint();
  oled.display();
  delay(500);

  loadSettings();                                 // Загрузка настроек из EEPROM
  oled.cursor(0, 18, StrLeft);
  oled.print("Загрузка настроек...");
  oled.drawPrint();
  oled.display();
  delay(500); 

  // Передаём на ядро 1 настройки АЦП и ленты. Сбор звука запустим после заставки.
  sendCommand(INIT_DEVICE);
  oled.cursor(0, 27, StrLeft);
  oled.print("Настройка АЦП...");
  oled.drawPrint();
  oled.display();
  delay(500);
  
  oled.cursor(0, 36, StrLeft);
  oled.print("Подключаем LED ленту...");
  oled.drawPrint();
  oled.display();
  delay(500);

  //****************************************************************************************
  // --- Настройка длины ленты при включении с нажатой кнопкой OK ---
  //****************************************************************************************
  if (digitalRead(BTN_OK_PIN) == LOW) {
#if SAVA_SERIAL
    Serial.println("--- НАСТРОЙКА LED ---");
#endif

    uint16_t tempNumLeds = currentSettings.numLeds;
    bool local_last_state_plus = false, local_last_state_minus = false;
    while (digitalRead(BTN_OK_PIN) == LOW) { delay(10); }
    uint16_t previewLength = 0;
    while(true){

      // Обновляем ленту только при изменении длины.
      if (previewLength != tempNumLeds) {
        previewLength = currentSettings.numLeds = tempNumLeds;
        sendCommand(PREVIEW_LENGTH);
      }
      oled.clear();
      oled.cursor(0, 0, StrCenter);
      oled.font(SF_Font_P8);
      oled.print("--- НАСТРОЙКА LED ---");
      oled.drawPrint();
      oled.cursor(0, 10, StrCenter);
      oled.print("Кол-во пикселей:");
      oled.drawPrint();
      oled.cursor(0, 20, StrCenter);
      oled.font(SF_Font_x2_P16);
      oled.print(tempNumLeds);
      oled.drawPrint();
      oled.cursor(0, 55, StrCenter);
      oled.font(SF_Font_P8);
      oled.print("+/-: 4 | OK: Сохр.");
      oled.drawPrint();
      oled.display();
      // Кнопками «+» и «−» меняем длину одной ленты с шагом 4 пикселя.
      bool c_plus = (digitalRead(BTN_PLUS_PIN) == LOW);
      if (c_plus && !local_last_state_plus) { tempNumLeds += 4; }
        local_last_state_plus = c_plus;
      bool c_minus = (digitalRead(BTN_MINUS_PIN) == LOW);
        if (c_minus && !local_last_state_minus) { tempNumLeds -= 4; }
        local_last_state_minus = c_minus;
      tempNumLeds = constrain(tempNumLeds, 60, MAX_LEDS);
      bool c_ok = (digitalRead(BTN_OK_PIN) == LOW);
      if(c_ok) {
        EEPROM.put(offsetof(Settings, numLeds), tempNumLeds);
        EEPROM.put(offsetof(Settings, magic_key), EEPROM_MAGIC_KEY);
        EEPROM.commit();                                                  // Сохраняем настройки в EEPROM
#if SAVA_SERIAL
        Serial.print("Новое кол-во пикселей: "); Serial.println(tempNumLeds);
#endif
        oled.clear();
        oled.cursor(0, 0, StrCenter);
        oled.font(SF_Font_P8);
        oled.print("--- НАСТРОЙКА LED ---");
        oled.drawPrint();
        oled.cursor(0, 10, StrCenter);
        oled.print("СОХРАНЕНО");
        oled.drawPrint();
        oled.cursor(0, 20, StrCenter);
        oled.font(SF_Font_x2_P16);
        oled.print(tempNumLeds);
        oled.drawPrint();
        oled.cursor(0, 55, StrCenter);
        oled.font(SF_Font_P8);
        oled.print("ПЕРЕЗАГРУЗКА");
        oled.drawPrint();
        oled.display();
        delay(2000);
        ESP.restart();
      }
    }

  }  
#if SAVA_SERIAL
  Serial.println("Setup complete.");
#endif

  //****************************************************************************************
  // --- Заставка SavaLab и запуск анализа звука ---
  //****************************************************************************************
  oled.cursor(0, 54, StrCenter);
  oled.print("Загрузка завершена!");
  oled.drawPrint();
  oled.display();
  delay(500);
  oled.clear(); 
  oled.rectR(0, 0, 127, 63, 3, REPLACE); // Прямоугольник со скруглением r=3
  oled.font(SF_Font_x2_P16);                      // Высота шрифта 16 пикселей
  oled.cursor(0, 22, StrCenter);
  oled.drawMode(ADD_UP);                          // Режим наложения
  oled.print("SavaLab");
  oled.drawPrint();
  oled.font(SF_Font_P8);
  oled.cursor(0, 39, StrCenter);
  oled.print("Эксклюзивно");
  oled.drawPrint();
  oled.cursor(0, 48, StrCenter);
  oled.print("для А.С.Бердюгина");
  oled.drawPrint();
  oled.display();
  delay(500);
  oled.clear();

  sendCommand(START_AUDIO);
}

//****************************************************************************************
// --- Задача ядра 0. Опрос кнопок, обновление OLED и сохранение настроек ---
//****************************************************************************************
// Опрашиваем кнопки и при отсутствии данных от АЦП.
// Пороги шума принимаем по отдельной очереди.
static void taskCore0(void *) {
#if SAVA_SERIAL
  Serial.printf("OLED / buttons / EEPROM: core %d\n", xPortGetCoreID());
#endif
  initInterface();
  uint32_t lastDraw = 0;
  for (;;) {
    xQueueReceive(spectra, &spectrum, 0);
    if (measuring && xQueueReceive(calibration, &audio, 0) == pdTRUE) {
      measuring = false;
      currentMenuItem = MENU_GATE;
      dirty = true;
    }
    const bool pressed = !measuring && buttonsH();
    const bool menu = menuTimeoutTimer.TOF(MENU_TIMEOUT, pressed || measuring);
#if SAVA_PERF
    Perf::service(menu);
#endif
    if (menuExitTrigger.FT(menu)) {
      currentMenuMode = MENU_MODE_EFFECT;
      // Вернули исходные значения — пропускаем запись и паузу DMA.
      if (dirty && snapshotValid && currentSettings == savedSettings && audio == savedAudio)
        dirty = false;
      if (dirty) {
        // Перед записью ждём подтверждения остановки DMA.
        sendCommand(PAUSE_DMA);
        xSemaphoreTake(paused, portMAX_DELAY);
        saveSettings();
        sendCommand(START_AUDIO);
      }
    }
    if (millis()-lastDraw >= 40) {
      lastDraw = millis();
      oled.clear();
      if (measuring) {
        oled.font(SF_Font_x2_P16);
        oled.cursor(0, 8, StrCenter);
        oled.print("Тишина");
        oled.drawPrint();
        if (spectrum.progress) oled.rect(0, 40, 128*spectrum.progress/150, 16, ADD_UP, FILL);
      } else if (menu) Menu_OLED();
      else if (spectrum.idle) IDLE_OLED();
      else Vizual_OLED();
      oled.display();

    }
    vTaskDelay(pdMS_TO_TICKS(5)); // Уступаем процессор между опросами кнопок.
  }
}

//****************************************************************************************
// --- ЯДРО 1. Запуск, АЦП, DMA, FFT и управление лентой ---
//****************************************************************************************
// В ESP32 Dev Module выполняем setup() и loop() на ядре 1. Задачу меню запускаем на ядре 0.
static_assert(ARDUINO_RUNNING_CORE == 1, "Arduino loop must run on core 1");

//****************************************************************************************
// --- Создание очередей и запуск задачи на ядре 0 ---
//****************************************************************************************
void setup() {
#if SAVA_SERIAL
#if SAVA_PERF
  // Выделяем буфер на один минутный отчёт.
  Serial.setTxBufferSize(2048);
  Perf::reports = xQueueCreate(1, sizeof(Perf::Report));
#endif
  Serial.begin(115200);
#if SAVA_PERF
  Analyzer::check(Perf::reports ? ESP_OK : ESP_ERR_NO_MEM, "PERF queue");
  Serial.println("PERF ON 60s / B = reset");
#endif
  Serial.printf("DMA / FFT / LED: core %d\n", xPortGetCoreID());
#endif
  commands = xQueueCreate(4, sizeof(Command));
  spectra = xQueueCreate(1, sizeof(Spectrum));
  calibration = xQueueCreate(1, sizeof(AudioSettings));
  paused = xSemaphoreCreateBinary();
  Analyzer::check(commands && spectra && calibration && paused ? ESP_OK : ESP_ERR_NO_MEM, "queues");
  Analyzer::check(xTaskCreatePinnedToCore(taskCore0, "UI", 8192, nullptr, 1,
                  nullptr, 0) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM, "UI task");
}

// В начале каждого замера один раз гасим ленту.
static bool blackFramePending;
static bool activeAudio;

//****************************************************************************************
// --- Обработка команд с ядра 0 ---
//****************************************************************************************
// При настройке длины ленты АЦП ещё не запущен.
static void handleCommand(const Command &cmd) {
  if (cmd.type == PAUSE_DMA) {
#if SAVA_PERF
    // Считаем паузу от остановки DMA до первых готовых уровней после записи.
    Perf::pauseStart = uint32_t(esp_timer_get_time());
    Perf::saving = true;
#endif
    Analyzer::stopAudio();
    activeAudio = false;
    xSemaphoreGive(paused);
    return;
  }
  if (cmd.type == START_AUDIO) {
    activeAudio = true;
    return;
  }
  ledSettings = cmd.settings;
  if (cmd.type == PREVIEW_LENGTH) {
    while (!strip.canShow()) vTaskDelay(1);
    // В предпросмотре передаём 600 пикселей, чтобы при уменьшении длины
    // погасить лишние светодиоды. После перезагрузки используем выбранную длину.
    if (NUM_LEDS != MAX_LEDS) {
      Analyzer::check(strip.begin(MAX_LEDS, LED_PIN) ? ESP_OK : ESP_FAIL, "RMT");
      NUM_LEDS = MAX_LEDS;
      strip.setGammaCorrection(true);
      strip.setBrightness(map(ledSettings.brightness, 50, 100, 127, 255));
    }
    // Первые N пикселей зажигаем синим, остальные гасим.
    strip.clear();
    for (uint16_t i = 0; i < ledSettings.numLeds; ++i)
      strip.setPixelColor(i, BLUE, 160);
    strip.show();
    return;
  }
  // Сравниваем параметры звука до замены настроек.
  // При смене эффекта, яркости, фона или скорости спада сохраняем уровни.
  const int gainDelta = cmd.sound.gain - Analyzer::audio.gain;
  const bool viewChanged = Analyzer::audio.view != cmd.sound.view;
  const bool gateChanged = Analyzer::audio.enabled != cmd.sound.enabled;
  Analyzer::audio = cmd.sound;
  if (cmd.type == INIT_DEVICE) {
    Analyzer::initAudio();
    NUM_LEDS = ledSettings.numLeds;
    Analyzer::check(strip.begin(NUM_LEDS, LED_PIN) ? ESP_OK : ESP_FAIL, "RMT");
    strip.setGammaCorrection(true);
    strip.clear();
    strip.show();
  }
  strip.setBrightness(map(ledSettings.brightness, 50, 100, 127, 255));
  Analyzer::gate.enabled = cmd.sound.enabled;
  if (cmd.type == LEARN_NOISE) {
    blackFramePending = true;
    Analyzer::learning = true;
    Analyzer::gate.collected = Analyzer::musicSteps = 0;
  }
  if (cmd.type != APPLY_SETTINGS)
    Analyzer::resetLevels();
  // При смене режима или шумопорога начинаем отсчёт с нового уровня.
  // Первый перепад за удар не принимаем.
  else if (viewChanged || gateChanged)
    Analyzer::restartScale();
  else if (gainDelta)
    Analyzer::changeGain(gainDelta);
}

//****************************************************************************************
// --- Основной цикл ядра 1. Обработка звука и вывод кадра на ленту ---
//****************************************************************************************
// До запуска и на время записи EEPROM ждём команду с ядра 0.
// Во время работы проверяем очередь без задержки перед чтением DMA.
void loop() {
  static BandData band_data_copy[NUM_BANDS] = {};
  static Spectrum frame = {};
  static uint32_t lastScreen;
  Command cmd;
  if (xQueueReceive(commands, &cmd, activeAudio ? 0 : portMAX_DELAY) == pdTRUE) {
    handleCommand(cmd);
    if (!activeAudio) return;
  }
#if SAVA_PERF
  Perf::tick(NUM_LEDS);
  const bool calibrationBlock = Analyzer::learning;
#endif
  if (!Analyzer::nextBlock()) return;
  if (Analyzer::learning) {
    memset(band_data_copy, 0, sizeof(band_data_copy));
    if (Analyzer::learnBlock()) xQueueOverwrite(calibration, &Analyzer::audio);
  } else {
    // Перед первым расчётом с новыми настройками сбрасываем старые максимумы ленты и OLED.
    if (Analyzer::rebase) {
      memset(band_data_copy, 0, sizeof(band_data_copy));
      memset(frame.levels, 0, sizeof(frame.levels));
    }
    Analyzer::update(band_data_copy);
  }
#if SAVA_PERF
  Perf::levelsDone(calibrationBlock);
#endif
  // За 40 мс выбираем максимум каждой полосы, чтобы на OLED был виден
  // короткий удар между обновлениями экрана.
  for (int i = 0; i < NUM_BANDS; ++i)
    frame.levels[i] = std::max(frame.levels[i], band_data_copy[i].level);
  if (millis()-lastScreen >= 40) {
    lastScreen = millis();
    frame.idle = FlagIDLE;
    frame.progress = Analyzer::learning ? Analyzer::gate.collected : 0;
    xQueueOverwrite(spectra, &frame);
    memset(frame.levels, 0, sizeof(frame.levels));
  }
  if (Analyzer::learning) {
    // Пока RMT занят предыдущим кадром, не блокируем чтение DMA и расчёт FFT.
    // После отправки чёрного кадра до конца замера ленту не обновляем.
    if (blackFramePending && strip.canShow()) {
      strip.clear();
      strip.show();
      // Если RMT свободен сразу после show(), повторяем отправку на следующей порции DMA.
      blackFramePending = strip.canShow();
    }
    return;
  }
  // Пока RMT занят, накапливаем максимумы для следующего кадра ленты.
  if (!strip.canShow()) return;
#if SAVA_PERF
  const uint32_t frameBegin = uint32_t(esp_timer_get_time());
#endif
  int totalLevelForIdleCheck = 0;
  for (int i = 0; i < NUM_BANDS; i++) {
    totalLevelForIdleCheck += band_data_copy[i].level;
  }

  // Суммируем восемь уровней (0…2040). При сумме выше 50 продлеваем работу эффекта.
  const int IDLE_LEVEL_THRESHOLD = 50;
  bool soundPresent = (totalLevelForIdleCheck > IDLE_LEVEL_THRESHOLD);
  static uint8_t auto_effect_index = 0;
  uint8_t effect_to_draw;

  if (ledSettings.currentEffect == 5) { // 5 - это "Авто"
    if (autoCycleTimer.Gen(TIMERAUTOCYCLE)) {  
        // Через 30 с переключаем эффект.
        auto_effect_index = (auto_effect_index + 1) % 5; // Переключаем по кругу пять эффектов
    }
    effect_to_draw = auto_effect_index;
  } else {
    effect_to_draw = ledSettings.currentEffect;
    // При следующем входе в «Авто» начинаем с первого эффекта.
    autoCycleTimer.Reset();
    auto_effect_index = 0;
  }

  // После 20 с тишины переходим на кометы.
  if (idleTimer.TOF(IDLE_TIMEOUT, soundPresent)) {
    FlagIDLE = false;
    strip.fillColor(backgr_colors[ledSettings.backgroundColor], BACKGROUND_BRIGHTNESS);
    switch(effect_to_draw){
        case 0:
          ColorMuzik(band_data_copy);
        break;
        case 1:
          effect_Stroboscope(band_data_copy);
        break;
        case 2:
          effect_VuMeter_Gradient(band_data_copy);
        break;
        case 3:
          spawnSparks(band_data_copy);
          effect_DanceParty();
        break;
        case 4:
          spawnStars(band_data_copy);
          effect_Stars();
        break;
    }

    strip.show();
#if SAVA_PERF
    Perf::sent(frameBegin, FlagIDLE, effect_to_draw);
#endif
  }else {
    FlagIDLE = true;
    uint32_t comets_bg_color = strip.Color(
      ((uint16_t)backgr_colors_rgb[ledSettings.backgroundColor][0] * BACKGROUND_BRIGHTNESS) >> 8, // R
      ((uint16_t)backgr_colors_rgb[ledSettings.backgroundColor][1] * BACKGROUND_BRIGHTNESS) >> 8, // G
      ((uint16_t)backgr_colors_rgb[ledSettings.backgroundColor][2] * BACKGROUND_BRIGHTNESS) >> 8  // B
    );
    strip.runCometsEffect(
      5,                        // количество комет
      10,                       // длина хвоста комет
      channel_colors,           // цвета комет (используем цвета каналов)
      NUM_BANDS,                // количество каналов
      comets_bg_color,          // цвет фона (из настроек)
      1500                      // интервал появления новых комет в мс
      );
    strip.show();
#if SAVA_PERF
    Perf::sent(frameBegin, FlagIDLE, effect_to_draw);
#endif
  }

  for (auto &band : band_data_copy) {
    band.level = 0; // Следующий максимум начинаем с новой порции DMA.
    band.attack = 0;
    band.isNewPeak = false;
  }
}

//****************************************************************************************
// --- Эффект «Цвето-Музыка» ---
//****************************************************************************************
// Используем уровень 0…255 напрямую. При умножении на 2,5 переполнялся байт яркости.
void ColorMuzik(BandData* band_data) {
  for (int i = 0; i < NUM_LEDS; ++i) {
    int channel = i % NUM_BANDS;
    uint8_t brightness = band_data[channel].level;
    if (brightness > 30) strip.setPixelColor(i, channel_colors[channel], brightness);
  }
}

//****************************************************************************************
// --- Максимальный уровень восьми полос ---
//****************************************************************************************
// Для фона стробоскопа и шкалы VU берём уровень со спадом.
static uint8_t maxBandLevel(const BandData* bands) {
  uint8_t highest = 0;
  for (int i = 0; i < NUM_BANDS; ++i) highest = std::max(highest, bands[i].level);
  return highest;
}

//****************************************************************************************
// --- Эффект «Стробоскоп» ---
//****************************************************************************************
void effect_Stroboscope(BandData* band_data) {

    static float bass_history[15] = {0}; // Уровни баса за 15 кадров
    static int history_index = 0;
    const float BEAT_THRESHOLD = 2.0f; // Порог (в 2 раза громче среднего)

    // Складываем уровни двух нижних полос до спада.
    float current_bass_level = band_data[0].attack + band_data[1].attack;

    // Считаем среднее за 15 предыдущих кадров.
    float average_bass = 0;
    for (int i = 0; i < 15; i++) {
        average_bass += bass_history[i];
    }
    average_bass /= 15;

    // Заменяем самое старое значение.
    bass_history[history_index] = current_bass_level;
    history_index = (history_index + 1) % 15;

    // Вспышка при превышении среднего вдвое и сумме выше 100 из 510.
    if ((current_bass_level > average_bass * BEAT_THRESHOLD) && (current_bass_level > 100)) {
        strip.fill(WHITE);
        return; 
    }
    // Между вспышками меняем яркость фона по самой громкой полосе.
    const uint8_t max_level = maxBandLevel(band_data);
    strip.fillColor(backgr_colors[ledSettings.backgroundColor],constrain(max_level, BACKGROUND_BRIGHTNESS, 255));
}

//****************************************************************************************
// --- Эффект «VU-метр». Две шкалы с градиентом ---
//****************************************************************************************
void effect_VuMeter_Gradient(BandData* band_data) {
    
    const int NUM_REPEATS = 2;   // Сколько раз повторить VU-метр на ленте
    const uint8_t max_level = maxBandLevel(band_data);

    const int segmentLength = NUM_LEDS / NUM_REPEATS;
    if (segmentLength == 0) return;
    const int halfSegment = segmentLength / 2;

    // Переводим уровень 0…255 в длину половины шкалы.
    int displayLength = map(max_level, 0, 255, 0, halfSegment);

    // Поверх фона рисуем заполненную часть шкалы.
    
    for (int r = 0; r < NUM_REPEATS; r++) {
        // Находим центр каждого участка ленты.
        int segmentStart = r * segmentLength;
        int centerPixel = segmentStart + halfSegment;

        // Рисуем правую половину градиента
        strip.rainbowStatic(
            centerPixel,        // Начальный пиксель
            displayLength,      // Текущая "видимая" длина
            false,              // Направление: вперед
            255,                // Яркость
            170,                // Начальный тон (бирюзовый)
            0                   // Конечный тон (красный)
        );
        
        // Рисуем левую половину градиента
        strip.rainbowStatic(
            centerPixel,    // Начальный пиксель 
            displayLength,      // Текущая "видимая" длина
            true,               // Направление: назад
            255,                // Яркость
            170,                // Начальный тон (бирюзовый)
            0                   // Конечный тон (красный)
        );
    }
}

//****************************************************************************************
// --- Зажигаем искры при появлении пика ---
//****************************************************************************************
void spawnSparks(BandData* band_data) {
  
  const uint8_t SPAWN_THRESHOLD = 15; 

  for (int i = 0; i < NUM_BANDS; i++) {
    if (band_data[i].isNewPeak && band_data[i].attack > SPAWN_THRESHOLD) {
      for (int j = 0; j < N_SPARKS; j++) {
        if (!sparks[j].active) {
          
          sparks[j].active = true;
          sparks[j].age = 0;
          sparks[j].color = channel_colors[i];
          
          // К скорости канала прибавляем до 0,1 пикселя за кадр в зависимости от силы удара.
          uint8_t magnitude = constrain(band_data[i].attack,127,255);
          float base_speed = base_speed_by_channel[i];
          float speed_bonus = (magnitude / 255.0f) * 0.1f;  
          sparks[j].speed = base_speed + speed_bonus;

          break; 
        }
      }
    }
  }
}

//****************************************************************************************
// --- Эффект «Танцы плюс». Разводим искры от центра к краям ---
//****************************************************************************************
void effect_DanceParty() {
  
  for (int i = 0; i < N_SPARKS; i++) {
    if (sparks[i].active) {
      
      sparks[i].age++;

      // Расстояние от центра в пикселях.
      int pos = (int)(sparks[i].age * sparks[i].speed);

      // К краям ленты уменьшаем яркость от 255 до 30.
      
      // Рисуем искры симметрично от центра.
      int center = NUM_LEDS / 2;
      if (center + pos < NUM_LEDS) strip.setPixelColor(center + pos, sparks[i].color, map(pos, 0, NUM_LEDS / 2, 255, 30));
      if (center - 1 - pos >= 0) strip.setPixelColor(center - 1 - pos, sparks[i].color, map(pos, 0, NUM_LEDS / 2, 255, 30));

      // У края ленты освобождаем место для новой искры.
      if ((center + pos) >= NUM_LEDS) {
        sparks[i].active = false;
      }
    }
  }
}

//****************************************************************************************
// --- Зажигаем звёзды в случайных точках ленты ---
//****************************************************************************************
void spawnStars(BandData* band_data) {
  const uint8_t SPAWN_THRESHOLD = 40; // Порог атаки для рождения звезды

  for (int i = 0; i < NUM_BANDS; i++) {
    if (band_data[i].isNewPeak && band_data[i].attack > SPAWN_THRESHOLD) {
      
      // На один пик в полосе зажигаем одну звезду.
      for (int j = 0; j < MAX_STARS; j++) {
        if (!starPool[j].active) {
          starPool[j].active = true;
          starPool[j].position = random(NUM_LEDS);
          // Зажигаем звезду с полной яркостью.
          starPool[j].brightness = 255;
          starPool[j].color = channel_colors[i];
          
          break; 
        }
      }
    }
  }
}

//****************************************************************************************
// --- Эффект «Звёзды». Отрисовка и плавное гашение ---
//****************************************************************************************
void effect_Stars() {
  
  const int FADE_SPEED = 5; // Скорость затухания (чем больше, тем быстрее)

  for (int i = 0; i < MAX_STARS; i++) {
    if (starPool[i].active) {
      
      // Рисуем звезду поверх фона.
      strip.setPixelColor(starPool[i].position, starPool[i].color, starPool[i].brightness);

      // Уменьшаем яркость к следующему кадру.
      if (starPool[i].brightness > FADE_SPEED) {
        starPool[i].brightness -= FADE_SPEED;
      } else {
        starPool[i].brightness = 0; // Погасла
      }
      
      // Освобождаем место для следующей звезды.
      if (starPool[i].brightness == 0) {
        starPool[i].active = false;
      }
    }
  }
}
