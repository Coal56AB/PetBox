#pragma once

#include "app/message_archive.h"
#include "lvgl.h"

typedef struct {
    lv_obj_t *object;                          // Графическая область шкалы
    uint8_t peaks[MESSAGE_WAVEFORM_BARS];       // Уровень по временной корзине
    unsigned progress;                        // Прослушанная часть, проценты
    bool ready;                               // Данные получены из записи
} MessageWaveform_t;

/* Шкала рисуется одним объектом и меняет размеры без растрового масштабирования. */
void MessageWaveform_Build(MessageWaveform_t *view, lv_obj_t *parent, int x, int y, int width, int height);
void MessageWaveform_Set(MessageWaveform_t *view, const uint8_t peaks[MESSAGE_WAVEFORM_BARS], bool ready, unsigned progress);
/* Рисует тот же сигнал в заданной области кадра при прямой выдаче. */
void MessageWaveform_Draw(const MessageWaveform_t *view, lv_draw_ctx_t *context, const lv_area_t *bounds);
