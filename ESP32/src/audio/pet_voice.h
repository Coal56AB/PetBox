#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "audio.h"

typedef struct {
    const uint8_t *pcm;  // Отсчеты PCM16 во Flash по два байта
    unsigned frames;     // Длина источника в отсчетах
    unsigned position;   // Следующий отсчет источника
    unsigned attack;     // Выданные отсчеты атаки
    unsigned release;    // Оставшиеся отсчеты затухания
    unsigned release_total; // Полная длительность затухания, отсчеты
    unsigned gain;       // Относительная громкость реакции, проценты
    bool loop;           // Источник повторяется до отпускания
    bool ending;         // Огибающая завершает реакцию
} PetVoice_t;

/* Выбирает PCM и сбрасывает огибающую новой реакции */
bool PetVoice_Start(PetVoice_t *voice, Sound_t sound, bool held, unsigned gain);
void PetVoice_StartAction(PetVoice_t *voice, AudioActionVoice_t action);
/* Начинает плавное завершение с текущего положения источника */
void PetVoice_End(PetVoice_t *voice, bool quick);
/* Заполняет блок до границы завершения, сохраняя фазу огибающей */
unsigned PetVoice_Read(PetVoice_t *voice, int16_t *output, unsigned count);
