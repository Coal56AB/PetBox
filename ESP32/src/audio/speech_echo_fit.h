#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { SPEECH_ECHO_FIT_TAPS = 256 }; // Размер линейной модели динамика, отсчёты
enum { SPEECH_ECHO_TRACK_TAPS = 16 }; // Отводы короткой поправки к оценке эха

typedef struct {
    float history[SPEECH_ECHO_FIT_TAPS * 2]; // Опора в кольце и его непрерывной копии
    float autocorr[SPEECH_ECHO_FIT_TAPS];    // Корреляция опоры с её задержанными отсчётами
    float crosscorr[SPEECH_ECHO_FIT_TAPS];   // Корреляция микрофона с опорой по задержкам
    float weights[SPEECH_ECHO_FIT_TAPS];     // Отводы от текущего отсчёта к прошлым
    float track_history[SPEECH_ECHO_TRACK_TAPS * 2]; // История оценки эха с непрерывной копией
    float track_weights[SPEECH_ECHO_TRACK_TAPS];     // Отводы поправки от текущего отсчёта к прошлым
    float track_power;                    // Мощность истории оценки, PCM16 в квадрате
    float track_echo;                     // Мощность исправленной оценки за блок, PCM16 в квадрате
    float track_error;                    // Мощность остатка за блок, PCM16 в квадрате
    float track_dot;                      // Корреляция оценки и остатка за блок
    unsigned next;                         // Следующая позиция в кольце
    unsigned observed;                     // Отсчёты в окне настройки
    unsigned track_next;                   // Позиция во внутреннем кольце оценки
    unsigned track_samples;                // Число отсчётов при проверке корреляции
    bool ready;                            // Настройка завершилась с действующим решением
    bool tracking;                         // Короткая поправка разрешена для этой пробы
    bool track_update;                     // Предыдущий блок разрешает подстройку
} SpeechEchoFit_t;

/* Вычитает линейное эхо из среднего двух микрофонов. */
int16_t SpeechEchoFit_Sample(SpeechEchoFit_t *fit, int16_t mic, int16_t reference, bool clipped);
