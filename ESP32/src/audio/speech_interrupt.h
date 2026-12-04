#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { SPEECH_INTERRUPT_SAMPLES = 160 }; // Отсчётов PCM16 16 кГц, 10 мс

/* Вызывает только аудиозадача. Инициализация запускает отдельную задачу DSP. */
bool SpeechInterrupt_Init(void);
/* Новая сессия или разрыв выравнивания отменяет прошлые блоки и срабатывание. */
void SpeechInterrupt_Reset(void);
/* Микрофон и реальный вывод совпадают по времени. При перегрузке ожидания нет. */
bool SpeechInterrupt_Feed(const int16_t mic[SPEECH_INTERRUPT_SAMPLES],
    const int16_t reference[SPEECH_INTERRUPT_SAMPLES]);
/* Однократное подтверждение перебивания делает доступной очищенную предысторию. */
bool SpeechInterrupt_Triggered(void);
/* После срабатывания выдаёт очищенные блоки и признак речи по порядку. */
bool SpeechInterrupt_Read(int16_t clean[SPEECH_INTERRUPT_SAMPLES], bool *speech);
