#pragma once

#include "speech_status.h"
#include "speech_message.h"
#include "lvgl.h"

/* Добавляет элементы ручной речевой сессии и передает нажатия владельцу. */
void SpeechScreen_Build(lv_obj_t *root, void (*capture_or_cancel)(void), void (*replay_or_stop)(void),
    void (*send_clip)(void), void (*change_kind)(void));
/* Переключает наложение управления, сохраняя экран лица. */
void SpeechScreen_Visible(bool visible);
/* Проверяет попадание в область прокручиваемого текста. */
bool SpeechScreen_AnswerAt(int x, int y);
/* Показывает кольцо, ответ и доступные действия сессии. */
void SpeechScreen_Show(SpeechStatus_t status, bool playing, bool can_send,
    bool replying, const char *answer, SpeechMessageKind_t kind, bool conversation,
    unsigned microphone_level, unsigned playback_level, bool personal, unsigned duration_ms, bool complete);
