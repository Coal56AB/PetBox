#pragma once

enum { AUDIO_TRACK_PAGE_SIZE = 4, AUDIO_TRACK_TITLE_BYTES = 96 };

typedef struct {
    unsigned first; // Номер первой композиции страницы от 1
    unsigned total; // Число композиций вместе со встроенной
    char titles[AUDIO_TRACK_PAGE_SIZE][AUDIO_TRACK_TITLE_BYTES]; // Индекс строки на странице, UTF-8
} AudioTrackPage_t;
