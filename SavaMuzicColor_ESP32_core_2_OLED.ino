/*
#####################################################################
// SavaMuzicColor_ESP32_core_2_OLED.ino
// Версия 2.0.0
// Автор: SavaLab
// https://github.com/sava-74/SavaMuzicColor_ESP32_core_2_OLED.git
######################################################################
*/

// Главный переключатель порта для всего скетча. Для релиза ставим 0:
// исключаем запуск Serial, служебные сообщения, приём команды B и все замеры.
#ifndef SAVA_SERIAL
#define SAVA_SERIAL 1
#endif

// При включённом порте 1 добавляет минутные отчёты, 0 оставляет обычные сообщения.
#if !SAVA_SERIAL
#undef SAVA_PERF
#define SAVA_PERF 0
#endif
#ifndef SAVA_PERF
#define SAVA_PERF 1
#endif

#include "SavaGFX_OLED.h"
#include "SavaOLED_ESP32.h"                                // библиотека дисплея OLED
#include "Fonts/SF_Font_P8.h"                              // шрифт 8px
#include "Fonts/SF_Font_x2_P16.h"                          // шрифт 16px
#include "esp_dsp.h"                                       // Подключаем основную библиотеку для цифровой обработки сигналов на ESP32
#include <math.h>                                          // Подключаем математическую библиотеку для использования константы M_PI (число Пи)
#include "esp_timer.h"                                     // Подключаем библиотеку для работы с высокоточным таймером ESP32
#include <SavaTrig.h>                                      // Библиотека тригеров
#include <SavaTime.h>                                      // Библиотека таймеров
#include <SavaButton.h>                                    // Библиотека кнопок
#include <EEPROM.h>                                        // библиотека памяти
#include <SavaLED_ESP32.h>                                 // библиотека управления светодиодной лентой
SavaOLED_ESP32 oled(128, 64);                              // объявляем дисплей
SavaGFX_OLED gfx(&oled); // Восемь столбиков с пиковыми отметками.
#define LED_PIN                 14                         // WS2912 пин
#define NUM_BANDS               8                          // количество каналов

#define EEPROM_SIZE 96  // Первые 24 байта оставляем для старых настроек платы.
#define EEPROM_MAGIC_KEY        0x1A2E                     // секретный ключ востановления по дефолту памяти                          
constexpr uint16_t MAX_LEDS = 600; // Верхняя граница настройки и длина кадра предпросмотра.
static uint16_t NUM_LEDS = 60;                           // кол-во светодиодов в ленте
//****************************************************************************************
#define BACKGROUND_BRIGHTNESS   40                         // яркость фона
#define TIMERAUTOCYCLE          30000                       // таймер переключения эффектов в мСек
#define IDLE_TIMEOUT            20000                      // Время отсутствия звука в мСек
SavaLED_ESP32 strip;
//****************************************************************************************
#define BTN_PLUS_PIN    5                                     // кнопка плюс
#define BTN_MINUS_PIN   13                                    // кнопка минус
#define BTN_OK_PIN      15                                    // кнопка ок
const int NUM_EFFECTS = 6;                                    // Количество визуальных эффектов (0-5)
const int NUM_BG_OPTIONS = 5;                                 // Количество опций фона (0-8)
SavaButton btn_minus;                                         // кнопка минус
SavaButton btn_ok;                                            // кнопка ок
SavaButton btn_plus;                                          // кнопка плюс
SavaTrig trigRT_minus;                                        // триггер переднего фронта для минус
SavaTrig trigRT_plus;                                         // триггер переднего фронта для плюс
// --- Переменные для управления экранами OLED ---
SavaTime menuTimeoutTimer;                                    // Создаем экземпляр таймера
SavaTrig menuExitTrigger;                                     // Триггер для отслеживания момента выхода из меню
const uint32_t MENU_TIMEOUT = 5000;                           // 5 секунд бездействия окне меню
bool FlagIDLE = false;                                        // Флаг бездействия
//***************************************************************************************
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
SavaTime idleTimer;                                           // создание таймера бездействия
//****************************************************************************************
//****************************************************************************************
SavaTime autoCycleTimer;                                      //создание тамера переключения эффектов в режиме авто
//****************************************************************************************
// =========================================================================
// --- Данные одной полосы для эффектов на ядре 1. На ядро 0 передаём Spectrum. ---
// =========================================================================
struct BandData {                                             // Структура для передачи данных по каналам
  uint8_t level;                                              // Нормализованный уровень 0-255
  bool isNewPeak;                                             // Флаг резкой атаки (для триггеров эффектов)

  uint8_t attack; // Максимум без затухания с момента последнего кадра ленты.
};
//*****************************************************************************************
struct Settings {                                             // Структура для хранения настроек
  // Сравниваем поля без байтов выравнивания. Расположение данных EEPROM не меняется.
  bool operator==(const Settings&) const = default;

  uint8_t brightness, currentEffect, reservedSensitivity, backgroundColor;
  uint16_t numLeds;                                           // количество светодиодов (60-600)      

  uint8_t reservedFilter; // Не сдвигаем ключ и длину ленты у прошитых устройств.
  uint16_t magic_key;                                         // "магический ключ" для проверки целостности данных  
  };
Settings currentSettings;                                     // Текущие настройки

//*****************************************************************************************
// Режимы меню
enum MenuMode {
  MENU_MODE_EFFECT,                                           // Режим выбора эффекта (по умолчанию)
  MENU_MODE_SETTINGS                                          // Режим настроек (вход по длинному OK)
};
MenuMode currentMenuMode = MENU_MODE_EFFECT;                  // Текущий режим меню

// Пункты меню настроек (БЕЗ выбора эффекта!)
enum MenuItem {
  MENU_BRIGHTNESS,                                            // Яркость
  MENU_GAIN,                                           // Усиление
  MENU_BACKGROUND,                                            // Фон
  MENU_VIEW, MENU_RELEASE, MENU_GATE, MENU_LEARN
};
// Пункты нумеруются с нуля. Количество нужно только для перехода
// с последнего пункта на первый и само пунктом меню не является.
constexpr int MENU_COUNT = MENU_LEARN + 1;
MenuItem currentMenuItem = MENU_BRIGHTNESS;                   // Текущий пункт меню
//****************************************************************************************
// --- Структура и массив для эффекта "Танцы плюс" ("Искры") ---
//****************************************************************************************
#define N_SPARKS 30                                           // Максимальное количество "искр" на экране

struct Spark {
  bool active;                                                // Активна ли искра?
  float speed;                                                // Индивидуальная скорость "искры"
  int age;                                                    // Возраст в кадрах
  uint32_t color;                                             // Цвет искры
};

Spark sparks[N_SPARKS];                                       // Глобальный массив-"инкубатор" для искр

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
// --- Структура и массив для эффекта "Звезды" ---
//****************************************************************************************
#define MAX_STARS 40                                          // Максимальное количество "звезд" на экране

struct Star {
  bool active;                                                // Активна ли звезда?
  int position;                                               // Позиция на ленте
  int brightness;                                             // Текущая яркость (0-255)
  uint32_t color;                                             // Цвет звезды
};

Star starPool[MAX_STARS]; // Глобальный массив-"пул" для звезд


//****************************************************************************************
//--- прототипы функций ---
//****************************************************************************************

#if SAVA_PERF
#include "SavaPerf.h"
#endif
#include "SavaAudio.h"
static_assert(sizeof(Settings) <= 24 && 24 + sizeof(AudioSettings) <= EEPROM_SIZE);


// ============================================================================
// ОБМЕН МЕЖДУ ЯДРАМИ. FreeRTOS копирует данные целиком, без общих указателей.
// Ядро 0 отправляет команды по порядку. Ядро 1 не ждёт отрисовки OLED.
// ============================================================================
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
void ColorMuzik(BandData* band_data);                       // эффект ЦветМузыка
void effect_Stroboscope(BandData* band_data);               // эффект Стробоскоп
void effect_VuMeter_Gradient(BandData* band_data);          // эффект VU-Метр Градиент        
void spawnSparks(BandData* band_data);                      // спавн искр для эффекта Танцы+
void effect_DanceParty();                                   // эффект Танцы+
void spawnStars(BandData* band_data);                       // спавн звезд для эффекта Звезды
void effect_Stars();                                        // эффект Звезды

// ============================================================================
// ЯДРО 0 — ИНТЕРФЕЙС. Только здесь работают OLED, кнопки, меню и EEPROM.
// ============================================================================
static Spectrum spectrum;
static AudioSettings audio; // Редактируется только в меню, отдельно от анализатора.
static bool measuring;
static uint32_t revision;
static bool dirty;
// Снимок ядра 0 после загрузки или успешной записи. EEPROM.put() меняет
// буфер в ОЗУ ещё до commit(), поэтому сам буфер не подтверждает сохранение.
static Settings savedSettings;
static AudioSettings savedAudio;
static bool snapshotValid;

static void rememberSettings() {
  savedSettings = currentSettings;
  savedAudio = audio;
  snapshotValid = true;
}
void IDLE_OLED();                                           // отрисовка экрана IDLE на OLED
bool buttonsH();                                            // обработка кнопок
void saveSettings();                                        // сохранение настроек в EEPROM
void loadSettings();                                        // загрузка настроек из EEPROM

static void sendCommand(CommandType type) {
  Command cmd = {type, currentSettings, audio};
  xQueueSend(commands, &cmd, portMAX_DELAY);
}


// Библиотека принимает восемь уровней 0…255. Пиковые отметки падают
// со скоростью 10, как в исходном скетче до перехода на DMA.
void Vizual_OLED() {
  gfx.equalizer8(spectrum.levels, true, 10);
}

void Menu_OLED() {                                          // Экран меню      

    static uint32_t shownRevision;
    bool anyButtonReset = shownRevision != revision;
    shownRevision = revision;
    oled.font(SF_Font_x2_P16);                            // Крупный шрифт 16px

    // === РЕЖИМ 1: ВЫБОР ЭФФЕКТА ===
    if (currentMenuMode == MENU_MODE_EFFECT) {            // Режим выбора эффекта
        oled.cursor(0, 8, StrCenter);                     // Позиция для текста      
        oled.print("Эффект");                             // Заголовок        
        oled.drawPrint();                                 // ОБЯЗАТЕЛЬНО после print() 

        oled.cursor(0, 40, StrScroll);                    // Позиция для текста эффекта
        const char* effectNames[] = { "Цвето-Музыка", "Стробоскоп", "VU-Метр", "Живые искры", "Звезды", "Авто-Переключение"};
        oled.scroll(true, anyButtonReset);                // Включаем скроллинг, если нет нажатий кнопок
        oled.print(effectNames[currentSettings.currentEffect]); // Название эффекта
        oled.drawPrint();                                 // ОБЯЗАТЕЛЬНО после print()
    }

    // === РЕЖИМ 2: НАСТРОЙКИ ===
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
//*****************************************************************************************
// --- Функция отрисовки меню на OLED дисплее ---
//*****************************************************************************************
void IDLE_OLED(){                                           // Экран ТИШИНА
    oled.font(SF_Font_x2_P16);                        // Крупный шрифт 16px
    oled.cursor(0, 22, StrCenter);                    // Позиция для текста
    oled.print("ЧЁ МОЛЧИМ?");
    oled.drawPrint();                                 // ОБЯЗАТЕЛЬНО после print()
}

//*****************************************************************************************
// --- Управление кнопками (2 режима меню) ---
//*****************************************************************************************
bool buttonsH(){

  // Читаем кнопки
  bool butMinus = trigRT_minus.RT(btn_minus.read());        // Минус → уменьшение значения
  bool butPlus = trigRT_plus.RT(btn_plus.read());           // Плюс → увеличение значения

  // Для OK используем readLong(1000мс) чтобы различать короткое/длинное
  uint8_t okEvent = btn_ok.readLong();                      // OK → короткое/длинное нажатие
  bool butOkShort = (okEvent == BTN_CLICK);                 // Короткое нажатие
  bool butOkLong = (okEvent == BTN_LONG);                   // Длинное нажатие

  bool anyButton = butMinus || butPlus || butOkShort || butOkLong;  // Любая кнопка нажата


  if (anyButton) ++revision;

  // Обрабатываем логику только если меню активно!
  if (anyButton) {
    // Сравниваем только параметры, доступные в рабочем меню. Нажатие на границе
    // диапазона обновляет таймер меню, но не требует команды ядру 1 и записи EEPROM.
    const Settings before = currentSettings;
    const AudioSettings soundBefore = audio;

    // === РЕЖИМ 1: ВЫБОР ЭФФЕКТА ===
    if (currentMenuMode == MENU_MODE_EFFECT) {

      // Плюс → следующий эффект (СРАЗУ переключается!)
      if (butPlus) {
        currentSettings.currentEffect = (currentSettings.currentEffect + 1) % NUM_EFFECTS;
      }

      // Минус → предыдущий эффект (СРАЗУ переключается!)
      if (butMinus) {
        if (currentSettings.currentEffect > 0) currentSettings.currentEffect--;
        else currentSettings.currentEffect = NUM_EFFECTS - 1;
      }

      // OK короткое → ничего не делаем (просто показываем меню)

      // OK длинное → переход в режим НАСТРОЕК
      if (butOkLong) {
        currentMenuMode = MENU_MODE_SETTINGS;
        currentMenuItem = MENU_BRIGHTNESS; // Начинаем с яркости
      }
    }

    // === РЕЖИМ 2: НАСТРОЙКИ ===
    else if (currentMenuMode == MENU_MODE_SETTINGS) {

      // OK короткое → следующий пункт настроек
      if (butOkShort) {

        currentMenuItem = (MenuItem)((currentMenuItem + 1) % MENU_COUNT);
      }
      // Короткое OK листает пункты. Плюс и минус меняют только выбранный параметр.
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
            // Выключение сохраняет профиль помещения. Первое включение запускает замер.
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
    // Повторный замер запускаем даже с прежними настройками. Результат помечаем
    // для сохранения при получении новых порогов из очереди calibration.
    if (measuring) {
      sendCommand(LEARN_NOISE);
    } else if (changed) {
      dirty = true;
      sendCommand(APPLY_SETTINGS);
    }
  }

  return anyButton;  // Возвращаем флаг нажатия любой кнопки
}
//*****************************************************************************************
// --- Функции записи в EEPROM ---
//*****************************************************************************************
void saveSettings() {
  // Перед сохранением устанавливаем "магический ключ", чтобы подтвердить целостность данных
  currentSettings.magic_key = EEPROM_MAGIC_KEY;
  // Записываем всю структуру currentSettings в EEPROM, начиная с адреса 0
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
//*****************************************************************************************
// --- Функции загрузки из EEPROM---
//*****************************************************************************************
void loadSettings() {
  // Создаем временную структуру для чтения
  Settings storedSettings;
  // Читаем данные из EEPROM в эту структуру
  EEPROM.get(0, storedSettings);

  // Проверяем "магический ключ"
  if (storedSettings.magic_key == EEPROM_MAGIC_KEY) {
    // Ключ совпал - данные корректны. Копируем их в нашу рабочую переменную.
    currentSettings = storedSettings;
    
    // Дополнительная проверка на адекватность значений (защита от сбоев)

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
      // В тестовом парном режиме (0) лента использовала пик.
      if (saved.view == 0) saved.view = 1;
      audio = saved;
    }
    // За исходные принимаем рабочие значения после проверки диапазонов.
    rememberSettings();
  } else {
    // Ключ не совпал - EEPROM пуста или данные повреждены.
    // Загружаем настройки по умолчанию.

    currentSettings.brightness = 100;
    currentSettings.currentEffect = 0;
    currentSettings.backgroundColor = NUM_BG_OPTIONS - 1;
    currentSettings.numLeds = 60;
    
    // И сразу же сохраняем их в EEPROM для будущих запусков
    saveSettings();
  }
}
//****************************************************************************************
// --- Функция Setup для настроек ---
//****************************************************************************************

static void initInterface() {
  // --- Инициализация OLED (I2C автоматически настраивается) ---
  oled.init(400000, 21, 22);                       // 400 кГц, как в SavaFFTBench, SDA=21, SCL=22 (стандарт ESP32)
  oled.clear();                                   // Очищаем экран
  oled.scrollSpeed(5);                            // Скорость скроллинга

  oled.font(SF_Font_P8);
  oled.cursor(0, 0, StrLeft);
  // --- Инициализация кнопок через SavaButton ---
  btn_minus(BTN_MINUS_PIN, PLUS);                 // GPIO13, подтяжка к плюсу
  btn_ok(BTN_OK_PIN, PLUS);                       // GPIO15, подтяжка к плюсу
  btn_plus(BTN_PLUS_PIN, PLUS);                   // GPIO5, подтяжка к плюсу
  btn_ok.setLong(1000);                           // Длинное нажатие 1000 мс
  oled.print("Настройка кнопок...");              // Текст заставки
  oled.drawPrint();                               // Обновляем дисплей
  oled.display();                                 // Отправляем на экран
  delay(500);

  // --- ИНИЦИАЛИЗАЦИЯ И ЗАГРУЗКА НАСТРОЕК ---

  Analyzer::check(EEPROM.begin(EEPROM_SIZE) ? ESP_OK : ESP_FAIL, "EEPROM");
  oled.cursor(0, 9, StrLeft);                     // Позиция для текста
  oled.print("Подключение памяти...");               // Текст заставки
  oled.drawPrint();
  oled.display();
  delay(500);

  loadSettings();                                 // Загрузка настроек из EEPROM
  oled.cursor(0, 18, StrLeft);                    // Позиция для текста 
  oled.print("Загрузка настроек...");                // Текст заставки
  oled.drawPrint();                               // Обновляем дисплей
  oled.display();                                 // Отправляем на экран
  delay(500); 

  // --- ИНИЦИАЛИЗАЦИЯ АЦП ---


  // Ядро 1 настраивает АЦП и RMT по загруженным параметрам платы.
  sendCommand(INIT_DEVICE);
  oled.cursor(0, 27, StrLeft);                    // Позиция для текста
  oled.print("Настройка АЦП...");                 // Текст заставки
  oled.drawPrint();                               // Обновляем дисплей
  oled.display();                                 // Отправляем на экран
  delay(500);
  
  
    // --- Инициализация LED ленты ---
  oled.cursor(0, 36, StrLeft);                    // Позиция для текста            
  oled.print("Подключаем LED ленту...");          // Текст заставки
  oled.drawPrint();                               // Обновляем дисплей     
  oled.display();                                 // Отправляем на экран
  delay(500);

  if (digitalRead(BTN_OK_PIN) == LOW) {
#if SAVA_SERIAL
    Serial.println("--- НАСТРОЙКА LED ---");
#endif

    uint16_t tempNumLeds = currentSettings.numLeds;
    bool local_last_state_plus = false, local_last_state_minus = false;
    while (digitalRead(BTN_OK_PIN) == LOW) { delay(10); }
    uint16_t previewLength = 0;
    while(true){

      // Отправляем выбранное количество на ядро 1 только при изменении длины.
      if (previewLength != tempNumLeds) {
        previewLength = currentSettings.numLeds = tempNumLeds;
        sendCommand(PREVIEW_LENGTH);
      }
      oled.clear();
      oled.cursor(0, 0, StrCenter);                    // Позиция для текста
      oled.font(SF_Font_P8);
      oled.print("--- НАСТРОЙКА LED ---");               // Текст заставки
      oled.drawPrint();                               // Обновляем дисплей
      oled.cursor(0, 10, StrCenter);                   // Позиция для текста
      oled.print("Кол-во пикселей:");               // Текст заставки
      oled.drawPrint();                               // Обновляем дисплей
      oled.cursor(0, 20, StrCenter);                   // Позиция для текста
      oled.font(SF_Font_x2_P16);
      oled.print(tempNumLeds);                         // Текст заставки
      oled.drawPrint();                               // Обновляем дисплей
      oled.cursor(0, 55, StrCenter);
      oled.font(SF_Font_P8);
      oled.print("+/-: 4 | OK: Сохр.");              // Текст заставки
      oled.drawPrint();                               // Обновляем дисплей
      oled.display();                                 // Отправляем на экран
      // Обработка кнопок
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
        oled.cursor(0, 0, StrCenter);                    // Позиция для текста
        oled.font(SF_Font_P8);
        oled.print("--- НАСТРОЙКА LED ---");               // Текст заставки
        oled.drawPrint();                               // Обновляем дисплей
        oled.cursor(0, 10, StrCenter);                    // Позиция для текста
        oled.print("СОХРАНЕНО");                         // Текст заставки
        oled.drawPrint();                               // Обновляем дисплей
        oled.cursor(0, 20, StrCenter);                    // Позиция для текстаo
        oled.font(SF_Font_x2_P16);
        oled.print(tempNumLeds);                         // Текст заставки
        oled.drawPrint();
        oled.cursor(0, 55, StrCenter);          // Позиция для текста 
        oled.font(SF_Font_P8);
        oled.print("ПЕРЕЗАГРУЗКА");                     // Текст заставки
        oled.drawPrint();                               // Обновляем дисплей
        oled.display();                                 // Отправляем на экран
        delay(2000);
        ESP.restart();
      }
    }

  }  
#if SAVA_SERIAL
  Serial.println("Setup complete.");
#endif
  oled.cursor(0, 54, StrCenter);
  oled.print("Загрузка завершена!");                             // Текст заставки
  oled.drawPrint();
  oled.display();
  delay(500);
    // --- Заставка SAVA ---
  oled.clear(); 
  oled.rectR(0, 0, 127, 63, 3, REPLACE); // Прямоугольник со скруглением r=3
  oled.font(SF_Font_x2_P16);                      // Крупный шрифт (16px недостаточно для scale(4), но покажем)
  oled.cursor(0, 22, StrCenter);                  // Позиция для текста
  oled.drawMode(ADD_UP);                          // Режим наложения
  oled.print("SavaLab");                             // Текст заставки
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
  oled.clear();                                                             // Очищаем экран

  sendCommand(START_AUDIO);
}

// Опрос кнопок продолжается и при отсутствии новых порций звука.
// Результат замера приходит отдельно, поэтому очередной кадр не затрёт пороги.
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
      // Если вернули все параметры, включая пороги шума, к исходным значениям,
      // не останавливаем DMA и не записываем повторно те же данные во Flash.
      if (dirty && snapshotValid && currentSettings == savedSettings && audio == savedAudio)
        dirty = false;
      if (dirty) {
        // Записываем флеш после подтверждения остановки DMA на ядре 1.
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

// ============================================================================
// ЯДРО 1 — ЗАПУСК, DMA, FFT И ЛЕНТА. В Arduino Dev Module setup и loop
// уже закреплены за ядром 1. Задачу интерфейса явно закрепляем за ядром 0.
// ============================================================================
static_assert(ARDUINO_RUNNING_CORE == 1, "Arduino loop must run on core 1");
void setup() {
#if SAVA_SERIAL
#if SAVA_PERF
  // Буфер вмещает весь отчёт. Отправка идёт из задачи интерфейса.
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

// Только ядро 1. Каждый новый замер требует одного чёрного кадра,
// даже если калибровку повторили сразу после предыдущей.
static bool blackFramePending;
static bool activeAudio;

// Пока открыт стартовый выбор длины, поток DMA ещё не запущен.
// Не освобождаем передающий буфер RMT до окончания предыдущей передачи.
static void handleCommand(const Command &cmd) {
  if (cmd.type == PAUSE_DMA) {
#if SAVA_PERF
    // Пауза включает остановку, запись EEPROM и набор полного окна после пуска.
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
    // Короткий кадр не гасит старые цвета за последним адресованным пикселем.
    // Только в стартовом меню выделяем буфер на всю допустимую длину.
    // После сохранения ESP перезагрузится и откроет RMT на выбранные N.
    if (NUM_LEDS != MAX_LEDS) {
      Analyzer::check(strip.begin(MAX_LEDS, LED_PIN) ? ESP_OK : ESP_FAIL, "RMT");
      NUM_LEDS = MAX_LEDS;
      strip.setGammaCorrection(true);
      strip.setBrightness(map(ledSettings.brightness, 50, 100, 127, 255));
    }
    // Передаём N синих точек и чёрный хвост до конца буфера одним кадром.
    strip.clear();
    for (uint16_t i = 0; i < ledSettings.numLeds; ++i)
      strip.setPixelColor(i, BLUE, 160);
    strip.show();
    return;
  }
  // Сравниваем до замены рабочей копии. Яркость, фон и эффект не меняют звук.
  // Новый спад применяется со следующей порции DMA к уже накопленным уровням.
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
  // При включении фильтра убираем хвосты шума. При выключении ранее
  // закрытые полосы могут сразу дать уровень выше порога атаки. В обоих
  // случаях первый результат задаёт базу сравнения без события нового пика.
  else if (viewChanged || gateChanged)
    Analyzer::restartScale();
  else if (gainDelta)
    Analyzer::changeGain(gainDelta);
}

// Основной цикл ядра 1. Ждём команду только до запуска и при записи EEPROM.
// В рабочем режиме читаем очередь без ожидания, затем ждём порцию DMA.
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
    // При смене масштаба старые максимумы ленты и OLED уже несопоставимы
    // с новыми. Очищаем их только перед первым пригодным результатом FFT.
    if (Analyzer::rebase) {
      memset(band_data_copy, 0, sizeof(band_data_copy));
      memset(frame.levels, 0, sizeof(frame.levels));
    }
    Analyzer::update(band_data_copy);
  }
#if SAVA_PERF
  Perf::levelsDone(calibrationBlock);
#endif
  // За 40 мс сохраняем максимум каждого канала, чтобы короткий удар
  // между обновлениями OLED не пропал при нулевом времени спада.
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
    // Лента сохраняет последний цвет, поэтому после гашения до конца замера
    // повторно передавать чёрный кадр каждые 4 мс не требуется.
    if (blackFramePending && strip.canShow()) {
      strip.clear();
      strip.show();
      // В SavaLED_ESP32 2.1.1 show() не возвращает статус. При ошибке запуска
      // RMT библиотека сразу освобождает семафор. Тогда повторим попытку
      // на следующей порции DMA. При успешном запуске передатчик занят.
      blackFramePending = strip.canShow();
    }
    return;
  }
  // Пока RMT передаёт длинную ленту, продолжаем FFT и копим атаки.
  // Оба режима используют одну проверку готовности. До вызова show()
  // в выбранной ветви только эта задача управляет лентой и новых передач нет.
  if (!strip.canShow()) return;
#if SAVA_PERF
  const uint32_t frameBegin = uint32_t(esp_timer_get_time());
#endif
  int totalLevelForIdleCheck = 0;
  for (int i = 0; i < NUM_BANDS; i++) {
    totalLevelForIdleCheck += band_data_copy[i].level;
  }

  // Порог теперь в единицах 0-255. Если суммарный уровень всех каналов
  // больше, например, 50, считаем, что звук есть.
  const int IDLE_LEVEL_THRESHOLD = 50;
  bool soundPresent = (totalLevelForIdleCheck > IDLE_LEVEL_THRESHOLD);
  static uint8_t auto_effect_index = 0;
    // Определяем, какой эффект рисовать СЕЙЧАС
  uint8_t effect_to_draw;

  if (ledSettings.currentEffect == 5) { // 5 - это "Авто"
    // Мы в режиме автопереключения
    if (autoCycleTimer.Gen(TIMERAUTOCYCLE)) {  
        // По истечении TIMERAUTOCYCLE (30 секунд) выбираем следующий эффект.
        auto_effect_index = (auto_effect_index + 1) % 5; // 5 "реальных" эффектов
    }
    effect_to_draw = auto_effect_index; // Рисуем тот эффект, на который указывает наш счетчик
  } else {
    // Мы в обычном режиме, просто рисуем выбранный эффект
    effect_to_draw = ledSettings.currentEffect;
    // Сбрасываем таймер и счетчик авто-режима, чтобы при следующем входе
    // в "Авто" он начал с первого эффекта и полного интервала.
    autoCycleTimer.Reset();
    auto_effect_index = 0;
  }

  // TOF с soundPresent: пока звук есть ИЛИ не прошло 20 сек БЕЗ звука -> активен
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
    // Вызываем эффект "Кометы", передавая чистый цвет.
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

// Уровень уже в диапазоне 0…255. Повторное умножение на 2,5 давало
// переполнение байта и провалы яркости на громких звуках.
void ColorMuzik(BandData* band_data) {
  for (int i = 0; i < NUM_LEDS; ++i) {
    int channel = i % NUM_BANDS;
    uint8_t brightness = band_data[channel].level;
    if (brightness > 30) strip.setPixelColor(i, channel_colors[channel], brightness);
  }
}
// Для фона стробоскопа и длины шкалы VU берём наибольший уровень восьми
// полос за кадр ленты (0…255). Спад уже учтён в level. Значение attack
// без спада оставляем детектору удара и генератору искр.
static uint8_t maxBandLevel(const BandData* bands) {
  uint8_t highest = 0;
  for (int i = 0; i < NUM_BANDS; ++i) highest = std::max(highest, bands[i].level);
  return highest;
}
//****************************************************************************************
// --- Эффект стробоскоп ---
//****************************************************************************************
void effect_Stroboscope(BandData* band_data) {

    // --- Внутренний, самодостаточный детектор бита ---
    
    static float bass_history[15] = {0}; // Короткая история для резкости
    static int history_index = 0;
    const float BEAT_THRESHOLD = 2.0f; // Порог (в 2 раза громче среднего)


    // Для удара важен максимум между отправками, без хвоста огибающей.
    float current_bass_level = band_data[0].attack + band_data[1].attack;

    // 2. Считаем среднее по истории
    float average_bass = 0;
    for (int i = 0; i < 15; i++) {
        average_bass += bass_history[i];
    }
    average_bass /= 15;

    // 3. Обновляем историю
    bass_history[history_index] = current_bass_level;
    history_index = (history_index + 1) % 15;

    // 4. Детектируем "удар"
    // Порог 100 для суммы атак двух нижних полос (0…510) исключает слабые всплески в тишине.
    if ((current_bass_level > average_bass * BEAT_THRESHOLD) && (current_bass_level > 100)) {
        strip.fill(WHITE);
        return; 
    }
    // 5. Находим максимальный уровень среди ВСЕХ каналов для фона
    const uint8_t max_level = maxBandLevel(band_data);
    // 6. Берем базовый цвет фона из массива backgr_colors[ledSettings.backgroundColor];
    strip.fillColor(backgr_colors[ledSettings.backgroundColor],constrain(max_level, BACKGROUND_BRIGHTNESS, 255));
}
//****************************************************************************************
// --- Эффект "VU-метр" (ОПТИМИЗИРОВАННЫЙ) ---
//****************************************************************************************

void effect_VuMeter_Gradient(BandData* band_data) {
    
    // --- Настройки эффекта ---
    const int NUM_REPEATS = 2;   // Сколько раз повторить VU-метр на ленте
    // --- Шаг 1: Получаем "громкость" ---
    // Находим максимальный .level (0-255) среди всех каналов.
    const uint8_t max_level = maxBandLevel(band_data);

    // --- Шаг 2: Расчет "целевой" длины ---
    const int segmentLength = NUM_LEDS / NUM_REPEATS;
    if (segmentLength == 0) return;
    const int halfSegment = segmentLength / 2;

    // Спад уже применён один раз, до разделения на OLED и эффекты.
    int displayLength = map(max_level, 0, 255, 0, halfSegment);

    // --- Шаг 4: Отрисовка ---
    // Фон уже задан в loop(). Поверх него рисуем заполненную часть шкалы.
    
    for (int r = 0; r < NUM_REPEATS; r++) {
        // Вычисляем центр ТЕКУЩЕГО сегмента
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
// --- Функция "Рождения" искр для Dance Party ---
// Анализирует данные и создает новые "искры" при появлении новых пиков.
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
          
          // --- Расчет СКОРОСТИ (комбинированный) ---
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
// --- Эффект "Танцы плюс" (Dance Party) ---
// Обновляет и отрисовывает "искры".
//****************************************************************************************
void effect_DanceParty() {
  
  // Цикл обновления и отрисовки
  for (int i = 0; i < N_SPARKS; i++) {
    if (sparks[i].active) {
      
      // 1. Увеличиваем возраст
      sparks[i].age++;

      // 2. Позиция = возраст * постоянная_скорость
      int pos = (int)(sparks[i].age * sparks[i].speed);

      // 3. Яркость искры зависит от расстояния до центра.
      // Для обеих половин ленты map() снижает яркость от 255 к 30 по мере удаления от центра.
      
      // 4. Отрисовываем симметрично от центра
      int center = NUM_LEDS / 2;
      if (center + pos < NUM_LEDS) strip.setPixelColor(center + pos, sparks[i].color, map(pos, 0, NUM_LEDS / 2, 255, 30));
      if (center - 1 - pos >= 0) strip.setPixelColor(center - 1 - pos, sparks[i].color, map(pos, 0, NUM_LEDS / 2, 255, 30));

      // 5. --- СМЕРТЬ ТОЛЬКО ОТ УДАРА О КРАЙ ---
      if ((center + pos) >= NUM_LEDS) {
        sparks[i].active = false;
      }
    }
  }
}
//****************************************************************************************
// --- Функция "Рождения" звезд для эффекта "Звезды" ---
// Реагирует на новые пики и создает "звезды" в случайных местах.
//****************************************************************************************
void spawnStars(BandData* band_data) {
  const uint8_t SPAWN_THRESHOLD = 40; // Порог атаки для рождения звезды

  // Проходим по всем 8 каналам
  for (int i = 0; i < NUM_BANDS; i++) {
    // Если триггер сработал на новый пик...
    if (band_data[i].isNewPeak && band_data[i].attack > SPAWN_THRESHOLD) {
      
      // ...ищем свободный слот для новой звезды
      for (int j = 0; j < MAX_STARS; j++) {
        if (!starPool[j].active) {
          // Нашли! Заполняем данными.
          starPool[j].active = true;
          starPool[j].position = random(NUM_LEDS);
          // Начальная яркость звезды = сила пика
          starPool[j].brightness = 255;
          starPool[j].color = channel_colors[i];
          
          // Выходим из внутреннего цикла, чтобы не искать больше слотов для этого канала
          break; 
        }
      }
    }
  }
}
//****************************************************************************************
// --- Эффект "Звезды" ---
// Обновляет и отрисовывает звезды поверх существующего фона.
//****************************************************************************************
void effect_Stars() {
  
  const int FADE_SPEED = 5; // Скорость затухания (чем больше, тем быстрее)

  // Цикл обновления и отрисовки
  for (int i = 0; i < MAX_STARS; i++) {
    // Работаем только с активными звездами
    if (starPool[i].active) {
      
      // 1. Рисуем звезду с ее текущей яркостью ПОВЕРХ фона
      strip.setPixelColor(starPool[i].position, starPool[i].color, starPool[i].brightness);

      // 2. Уменьшаем яркость для следующего кадра
      if (starPool[i].brightness > FADE_SPEED) {
        starPool[i].brightness -= FADE_SPEED;
      } else {
        starPool[i].brightness = 0; // Погасла
      }
      
      // 3. Если звезда погасла, "убиваем" ее
      if (starPool[i].brightness == 0) {
        starPool[i].active = false;
      }
    }
  }
}
