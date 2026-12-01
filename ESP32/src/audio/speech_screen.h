#pragma once

#include "speech_status.h"
#include "lvgl.h"

/* Добавляет элементы ручной речевой сессии и передает нажатия владельцу. */
void SpeechScreen_Build(lv_obj_t *root, void (*capture_or_cancel)(void), void (*replay_or_stop)(void),
    void (*send_clip)(void));
/* Показывает снимок с уровнем 0..100 и длительностью фразы в мс. */
void SpeechScreen_Show(SpeechStatus_t status, unsigned level, unsigned milliseconds, bool playing, bool can_send,
    bool replying, const char *answer);
