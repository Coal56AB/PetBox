#pragma once

#include "lvgl.h"

typedef struct {
    const char *text;       // Текст записки UTF-8 до возврата Update либо NULL
    bool voice_available;  // Доступна локальная голосовая запись
    bool playing;          // Идет воспроизведение голосовой записи
    bool playback_allowed; // Аудиотракт готов к запуску записи
} PersonalScreenSnapshot_t;

/* Поток графики создает виджеты и передает прикладную команду при касании. */
void PersonalScreen_Build(lv_obj_t *root, bool (*input_allowed)(void), void (*play_or_stop)(void));

/* Поток графики обновляет содержимое по снимку приложения. */
void PersonalScreen_Update(const PersonalScreenSnapshot_t *snapshot);
