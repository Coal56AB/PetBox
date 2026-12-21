#pragma once

#include "lvgl.h"
#include "track_page.h"

typedef enum { TRACKS_LOCAL, TRACKS_SAVED, TRACKS_PLAYLISTS, TRACKS_PLAYLIST } TracksView_t;

/* Добавляет список и действия для навигации по музыкальной библиотеке. */
void TracksScreen_Build(lv_obj_t *root, void (*visible)(unsigned first, unsigned last), void (*choose)(unsigned one_based_number),
    void (*switch_tab)(TracksView_t view), void (*retry)(void));
void TracksScreen_View(TracksView_t view, const char *name, bool animate);
void TracksScreen_Status(const char *text);
void TracksScreen_Error(const char *text);
/* Названия видимых строк запрашиваются по номерам от единицы, NULL оставляет незагруженную строку. */
void TracksScreen_Show(unsigned total, unsigned selected, const char *(*title)(unsigned number));
/* Перемещает указанную строку в видимую область списка. */
void TracksScreen_ScrollTo(unsigned number);
/* Вертикальный контакт внутри области прокрутки принадлежит списку. */
bool TracksScreen_DragAt(int x, int y, bool horizontal);
/* Касание останавливает инерцию. Скорость отпускания задана в пикселях/с. */
void TracksScreen_PointerDown(int x, int y);
void TracksScreen_Fling(int speed);
void TracksScreen_StopFling(void);
/* Освобождает временный снимок и завершает движение при уходе с экрана. */
void TracksScreen_Leave(void);
