#pragma once

#include "speech_status.h"
#include "speech_message.h"
#include "app/settings.h"
#include "lvgl.h"

/* Добавляет элементы ручной речевой сессии и передает нажатия владельцу. */
void SpeechScreen_Build(lv_obj_t *root, void (*capture_or_cancel)(void), void (*replay_or_stop)(void),
    void (*send_clip)(void), void (*change_kind)(void));
/* Показывает снимок с уровнем 0..100 и длительностью фразы в мс. */
void SpeechScreen_Show(SpeechStatus_t status, unsigned level, unsigned milliseconds, bool playing, bool can_send,
    bool replying, const char *answer, SpeechMessageKind_t kind, bool wish,
    const uint32_t palette[PET_COLOR_COUNT]);
