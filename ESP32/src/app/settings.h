#pragma once

#include <stddef.h>
#include <stdint.h>
#include "alarm.h"

typedef enum { SET_LIGHT, SET_VOLUME, SET_SOUNDS, SET_SENSE, SET_SLEEP,
    SET_EMPTY_MV, SET_FULL_MV, SET_MIC_FLIP, SET_DETAIL, SET_DND, SET_COUNT } Setting_t;
typedef enum { PACE_FOLLOW, PACE_STROKE, PACE_TICKLE, PACE_COUNT } PaceSample_t;
typedef enum { COLOR_EYES, COLOR_EXPRESSION, COLOR_CHEEKS, PET_COLOR_COUNT } PetColor_t;
extern const uint32_t pet_default_colors[PET_COLOR_COUNT]; // Исходный RGB888 по детали лица

typedef struct {
    uint16_t version;            // Версия формата NVS
    uint16_t values[SET_DND];    // По Setting_t до SET_DND, пороги в мВ, сон в мин, переключатели 0/1, шкалы в процентах
    uint32_t colors[PET_COLOR_COUNT]; // Цвет RGB888 по детали лица PetColor_t
    uint16_t pace[PACE_COUNT];    // Последний замер по типу движения, пиксели/с, 0 до первого замера
    uint16_t reserved;           // Выравнивание прежнего формата, 0
    AlarmConfig_t alarms[ALARM_COUNT]; // Расписания по номеру будильника
    AlarmConfig_t reminders[ALARM_COUNT]; // Расписания по номеру напоминания
    uint8_t dnd;                 // Режим "Не беспокоить", 0 или 1
} Settings_t;

/* Восстанавливает действующие поля версий 1-9 поверх начальных настроек */
void Settings_Decode(Settings_t *settings, const void *blob, size_t size);
/* Возвращает значение по номеру настройки независимо от поля хранения */
unsigned Setting_Value(const Settings_t *settings, Setting_t setting);
unsigned Setting_Min(Setting_t setting);
unsigned Setting_Max(Setting_t setting);
