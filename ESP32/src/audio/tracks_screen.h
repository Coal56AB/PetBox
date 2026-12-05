#pragma once

#include "lvgl.h"
#include "track_page.h"

typedef enum { TRACKS_LOCAL, TRACKS_SAVED, TRACKS_PLAYLISTS, TRACKS_PLAYLIST } TracksView_t;

/* Добавляет список и действия для навигации по музыкальной библиотеке. */
void TracksScreen_Build(lv_obj_t *root, void (*page_step)(int step), void (*choose)(unsigned one_based_number),
    void (*switch_tab)(TracksView_t view), void (*back)(void));
void TracksScreen_View(TracksView_t view, const char *name, bool animate);
void TracksScreen_Status(const char *text);
/* Показывает текущую страницу, номера композиций начинаются с единицы */
void TracksScreen_Show(unsigned first, unsigned total, unsigned selected,
    const char titles[AUDIO_TRACK_PAGE_SIZE][AUDIO_TRACK_TITLE_BYTES]);
void TracksScreen_Selected(unsigned selected);
