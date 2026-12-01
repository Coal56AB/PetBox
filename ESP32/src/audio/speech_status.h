#pragma once

/* Состояние ручной сессии, опубликованное аудиозадачей. */
typedef enum {
    SPEECH_STATUS_IDLE,
    SPEECH_STATUS_WAITING,
    SPEECH_STATUS_ACTIVE,
    SPEECH_STATUS_READY,
    SPEECH_STATUS_EMPTY,
    SPEECH_STATUS_BUSY,
    SPEECH_STATUS_INTERRUPTED,
    SPEECH_STATUS_ERROR
} SpeechStatus_t;
