#pragma once

#include "lvgl.h"
#include "track_page.h"

/* Добавляет список, навигацию и выбор порядка воспроизведения */
void TracksScreen_Build(lv_obj_t *root, void (*page_step)(int step), void (*choose)(unsigned one_based_number),
    void (*cycle_order)(void));
/* Показывает текущую страницу, номера композиций начинаются с единицы */
void TracksScreen_Show(unsigned first, unsigned total, unsigned selected,
    const char titles[AUDIO_TRACK_PAGE_SIZE][AUDIO_TRACK_TITLE_BYTES]);
/* Показывает подтвержденный порядок воспроизведения */
void TracksScreen_Order(PlayOrder_t order);
/* Выделение следует за текущим треком во время автоматического перехода. */
void TracksScreen_Selected(unsigned selected);
