#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { AUDIO_TRACK_PAGE_SIZE = 4, AUDIO_TRACK_TITLE_BYTES = 96, AUDIO_TRACK_LIMIT = 33, MUSIC_TICKET_BYTES = 33 };
typedef enum { MUSIC_ORIGIN_LOCAL, MUSIC_ORIGIN_YANDEX, MUSIC_ORIGIN_VK, MUSIC_ORIGIN_COUNT } MusicOrigin_t;

typedef enum {
    PLAY_ORDER_SINGLE, PLAY_ORDER_REPEAT, PLAY_ORDER_SHUFFLE, PLAY_ORDER_REPEAT_ALL, PLAY_ORDER_COUNT
} PlayOrder_t;

typedef struct {
    unsigned first; // Номер первой композиции страницы от 1
    unsigned total; // Число композиций вместе со встроенной
    char titles[AUDIO_TRACK_PAGE_SIZE][AUDIO_TRACK_TITLE_BYTES]; // Индекс строки на странице, UTF-8
} AudioTrackPage_t;

typedef struct {
    uint32_t generation; // Поколение списка, 0 до первого снимка
    unsigned count; // Число композиций вместе со встроенной
    unsigned selected; // Индекс выбранной композиции от 0
    PlayOrder_t order; // Порядок автоматического воспроизведения
    bool playing; // Музыка сейчас воспроизводится
    MusicOrigin_t origin; // Текущий источник воспроизведения
    char titles[AUDIO_TRACK_LIMIT][AUDIO_TRACK_TITLE_BYTES]; // Название UTF-8 по индексу композиции от 0
} AudioMusicCatalog_t;
