#pragma once

#include <stddef.h>
#include <stdint.h>
#include "alarm.h"
#include "audio/track_page.h"

typedef enum { SET_LIGHT, SET_VOLUME, SET_SOUNDS, SET_SENSE, SET_SLEEP,
    SET_EMPTY_MV, SET_FULL_MV, SET_MIC_FLIP, SET_DETAIL, SET_DND, SET_TEMPERAMENT, SET_COUNT } Setting_t;
typedef enum { TEMPERAMENT_CALM, TEMPERAMENT_NORMAL, TEMPERAMENT_LIVELY, TEMPERAMENT_COUNT } Temperament_t;
typedef enum { PACE_FOLLOW, PACE_STROKE, PACE_TICKLE, PACE_COUNT } PaceSample_t;
typedef enum { COLOR_EYES, COLOR_EXPRESSION, COLOR_CHEEKS, COLOR_BACKGROUND, COLOR_BROWS, PET_COLOR_COUNT } PetColor_t;
enum { SETTINGS_LEGACY_ALARM_COUNT = 3, SETTINGS_NVS_V16_BYTES = 130, SETTINGS_EXTRA_COLOR_BYTES = 6,
    SETTINGS_NVS_BYTES = SETTINGS_NVS_V16_BYTES + 9 * (ALARM_COUNT - SETTINGS_LEGACY_ALARM_COUNT) + 4 };
enum { CLOCK_INTERVAL_MIN = 5, CLOCK_INTERVAL_MAX = 120 }; // Интервал вида часов, с
enum { CLOCK_ZONE_ZERO = 48, CLOCK_ZONE_MAX = 104, CLOCK_ZONE_AUTO = 128, CLOCK_ZONE_STEP_MIN = 15 };
enum { PET_NAME_BYTES = 25, PET_NAME_CHARS = 12 };
enum { NIGHT_DAY_MINUTES = 24 * 60, NIGHT_DEFAULT_START = 22 * 60, NIGHT_DEFAULT_END = 7 * 60 };
enum {
    UTILITY_CLOCK_TEXT = 1u << 0,
    UTILITY_CLOCK_NO_WEATHER = 1u << 1,
    UTILITY_WEATHER_COMPACT = 1u << 2,
    UTILITY_RECORDER_NO_METER = 1u << 3,
    UTILITY_CONNECTION_STATIC = 1u << 4,
    UTILITY_TIMER_MODE_SHIFT = 5,
    UTILITY_TIMER_MODE_MASK = 3u << UTILITY_TIMER_MODE_SHIFT,
    UTILITY_CLOCK_MANUAL_ZONE = 1u << 7,
    UTILITY_CLOCK_SLIDESHOW = 1u << 8,
    UTILITY_CLOCK_PERIOD_SHIFT = 9,
    UTILITY_CLOCK_PERIOD_MASK = 7u << UTILITY_CLOCK_PERIOD_SHIFT,
    UTILITY_CLOCK_WEATHER_FOCUS = 1u << 12,
    UTILITY_CLOCK_ANIMATION_SHIFT = 13,
    UTILITY_CLOCK_ANIMATION_MASK = 3u << UTILITY_CLOCK_ANIMATION_SHIFT,
    UTILITY_PLAYER_PLAIN = 1u << 15,
    UTILITY_MASK = UTILITY_CLOCK_TEXT | UTILITY_CLOCK_NO_WEATHER | UTILITY_WEATHER_COMPACT |
        UTILITY_RECORDER_NO_METER | UTILITY_CONNECTION_STATIC | UTILITY_TIMER_MODE_MASK |
        UTILITY_CLOCK_MANUAL_ZONE | UTILITY_CLOCK_SLIDESHOW | UTILITY_CLOCK_PERIOD_MASK |
        UTILITY_CLOCK_WEATHER_FOCUS | UTILITY_CLOCK_ANIMATION_MASK | UTILITY_PLAYER_PLAIN
};
extern const uint32_t pet_default_colors[PET_COLOR_COUNT]; // Исходный RGB888 по роли палитры

typedef struct {
    uint16_t version;            // Версия формата NVS
    uint16_t values[SET_DND];    // По Setting_t до SET_DND, пороги в мВ, сон в мин, переключатели 0/1, шкалы в процентах
    uint32_t colors[COLOR_BACKGROUND]; // Цвет RGB888 по детали лица до COLOR_BACKGROUND
    uint16_t pace[PACE_COUNT];    // Последний замер по типу движения, пиксели/с, 0 до первого замера
    uint16_t utility_flags;      // Вид утилит по UTILITY_*, режим таймера 0-2
    AlarmConfig_t alarms[ALARM_COUNT]; // Расписания по номеру будильника
    AlarmConfig_t reminders[REMINDER_COUNT]; // Расписания по номеру напоминания
    uint8_t dnd;                 // Режим "Не беспокоить", 0 или 1
    uint8_t clock_zone;          // Смещение UTC со сдвигом на CLOCK_ZONE_ZERO в четвертях часа, старший бит автовремени
    uint8_t temperament;         // Характер питомца по Temperament_t
    char pet_name[PET_NAME_BYTES]; // Имя питомца UTF-8 по индексу байта
    uint16_t night_start;        // Начало ночи, минуты от полуночи
    uint16_t night_end;          // Конец ночи, минуты от полуночи
    bool pet_male;               // Мужской пол питомца, по умолчанию женский
    uint8_t music_origin;         // Выбранный источник по MusicOrigin_t
    uint32_t alarm_dates[ALARM_COUNT]; // Дата ГГГГММДД по номеру будильника, 0 без даты
    uint32_t reminder_dates[REMINDER_COUNT]; // Дата ГГГГММДД по номеру напоминания, 0 без даты
    uint32_t alarm_slots;        // Один бит на созданный будильник
    uint8_t clock_interval[2];   // Время показа, с, индекс 0 для часов, 1 для погоды
    uint32_t background;         // Фон лица RGB888, дополнение NVS
    uint32_t brows;              // Цвет бровей RGB888, дополнение NVS
} Settings_t;

/* Восстанавливает действующие поля версий 1-17 поверх начальных настроек */
void Settings_Decode(Settings_t *settings, const void *blob, size_t size);
/* Записывает основной снимок версии 17 для обеих сборок прошивки. */
void Settings_EncodeNvs(const Settings_t *settings, uint8_t bytes[SETTINGS_NVS_BYTES]);
/* Общий порядок дополнительных цветов RGB888 в NVS и файле копии. */
void Settings_EncodeExtraColors(const Settings_t *settings, uint8_t bytes[SETTINGS_EXTRA_COLOR_BYTES]);
void Settings_DecodeExtraColors(Settings_t *settings, const uint8_t bytes[SETTINGS_EXTRA_COLOR_BYTES]);
uint32_t Settings_Color(const Settings_t *settings, PetColor_t role);
void Settings_GetPalette(const Settings_t *settings, uint32_t colors[PET_COLOR_COUNT]);
void Settings_SetPalette(Settings_t *settings, const uint32_t colors[PET_COLOR_COUNT]);
/* Возвращает допустимые флаги, недопустимый режим таймера сбрасывается в 0. */
uint16_t Settings_UtilityFlags(uint16_t flags);
/* Возвращает длительность показа вида в секундах. */
unsigned Settings_ClockInterval(const Settings_t *settings, bool weather);
/* Сохраняет допустимую длительность, возвращает признак изменения. */
bool Settings_SetClockInterval(Settings_t *settings, bool weather, unsigned seconds);
/* Определяет ночной режим по локальным часам и минутам. */
bool Settings_NightAt(const Settings_t *settings, int hour, int minute);
/* Проверяет сохраненное имя с учетом прежнего алфавита. */
bool Settings_PetNameValid(const char *name);
/* Проверяет новое имя: русские буквы, одиночные пробелы и длина. */
bool Settings_PetNameEditValid(const char *name);
/* Возвращает значение по номеру настройки независимо от поля хранения */
unsigned Setting_Value(const Settings_t *settings, Setting_t setting);
enum { VOLUME_LEVEL_MAX = 10, VOLUME_LEVEL_STEP = 10 }; // Уровней и процентов на один уровень
unsigned Setting_VolumeLevel(unsigned percent);
/* Возвращает знаковое смещение UTC в четвертях часа */
int Setting_ClockZone(const Settings_t *settings);
/* Возвращает разрешение сетевой синхронизации часов */
bool Setting_ClockAuto(const Settings_t *settings);
/* Возвращает выбор часового пояса по городу прогноза. */
bool Setting_ClockZoneByCity(const Settings_t *settings);
unsigned Setting_Min(Setting_t setting);
unsigned Setting_Max(Setting_t setting);
