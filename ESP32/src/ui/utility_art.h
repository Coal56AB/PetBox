#pragma once

#include "lvgl.h"
#include "app/settings.h"

typedef enum { ART_TIMER, ART_RECORDER, ART_PLAYER, ART_SETTINGS, ART_DEVICE } UtilityArt_t;
typedef enum { MEMORY_SRAM, MEMORY_DMA, MEMORY_PSRAM, MEMORY_COUNT } MemoryKind_t;

/* Графика получает значения из снимков приложения. Координаты в пикселях */
void UtilityArt_Attach(lv_obj_t *screen, UtilityArt_t kind);
/* Нулевая заданная длительность отключает дугу отсчета */
void TimerArt_Update(lv_obj_t *screen, unsigned seconds, unsigned duration_min, bool running);
void RecorderArt_Update(lv_obj_t *screen, unsigned level, bool active, bool recording, int64_t now_ms);
void PlayerArt_Update(lv_obj_t *screen, bool playing, unsigned volume, int64_t now_ms);
void SettingsArt_Update(lv_obj_t *screen, Setting_t field, unsigned value, unsigned noise, unsigned gate);
/* Отрицательные заряд и напряжение обозначают отсутствие соответствующего замера. */
void DeviceArt_Update(lv_obj_t *screen, int charge, int voltage_mv, const unsigned free_percent[MEMORY_COUNT]);
