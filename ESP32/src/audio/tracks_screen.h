#pragma once

#include "lvgl.h"
#include "track_page.h"

/* Добавляет список и прикладные действия навигации и выбора */
void TracksScreen_Build(lv_obj_t *root, void (*page_step)(int step), void (*choose)(unsigned one_based_number));
/* Показывает текущую страницу, номера композиций начинаются с единицы */
void TracksScreen_Show(unsigned first, unsigned total, unsigned selected,
    const char titles[AUDIO_TRACK_PAGE_SIZE][AUDIO_TRACK_TITLE_BYTES]);
