#pragma once

#include <stddef.h>
#include <stdint.h>

typedef enum { SET_LIGHT, SET_VOLUME, SET_SOUNDS, SET_SENSE, SET_SLEEP,
    SET_EMPTY_MV, SET_FULL_MV, SET_COUNT } Setting_t;
typedef struct {
    uint16_t version;            // Версия формата NVS
    uint16_t values[SET_COUNT];  // По Setting_t, пороги в мВ, сон в мин, остальные шкалы в процентах
} Settings_t;

/* Восстанавливает действующие поля версий 1 и 2 поверх начальных настроек */
void Settings_Decode(Settings_t *settings, const void *blob, size_t size);
unsigned Setting_Min(Setting_t setting);
unsigned Setting_Max(Setting_t setting);
