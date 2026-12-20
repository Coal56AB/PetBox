#pragma once

#include <stdbool.h>
#include "lvgl.h"
#include "message_waveform.h"

/* Одна накладка на корневой странице истории. */
void MessageTransition_Build(lv_obj_t *parent);

/* Список и детали видимы до вызова. Обе области заданы в абсолютных координатах.
 * Общий элемент движется между карточкой и страницей деталей. */
bool MessageTransition_Start(const lv_area_t *row_rect, const lv_area_t *element_rect,
    lv_obj_t *source_element, lv_obj_t *detail_page, lv_obj_t *detail_element,
    const MessageWaveform_t *waveform, lv_obj_t *text_body, bool opening, void (*completed)(void));

/* История и меню видимы до вызова. Две цельные композиции сдвигаются вместе. */
bool MessageTransition_Menu(lv_obj_t *menu, bool opening, void (*completed)(void));

/* Останавливает анимацию с конечной видимостью без вызова обработчика. */
void MessageTransition_Cancel(void);
