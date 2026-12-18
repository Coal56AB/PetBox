#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { SPEECH_INTERRUPT_SAMPLES = 160 }; // Отсчётов PCM16 16 кГц, 10 мс
enum { SPEECH_INTERRUPT_REPLY_HISTORY = 48 }; // Блоков перед проверочной паузой ответа

typedef enum {
    SPEECH_INTERRUPT_PROFILE_SINGLE, // Первый микрофон и цифровая опора
    SPEECH_INTERRUPT_PROFILE_WAKE,   // Отдельный двухмикрофонный выход WakeNet
    SPEECH_INTERRUPT_PROFILE_WAKE_12, // Два микрофона с аппаратными 12 дБ, усиление только для WakeNet
    SPEECH_INTERRUPT_PROFILE_ANALOG, // Два микрофона и аналоговая опора динамика
    SPEECH_INTERRUPT_PROFILE_REPLY,  // Полнодуплексное эхоподавление ответа с аналоговой опорой
} SpeechInterruptProfile_t;

bool SpeechInterrupt_ContinuousWake(SpeechInterruptProfile_t profile);

#ifdef PETBOX_AUDIO_DIAG
typedef enum {
    SPEECH_INTERRUPT_DIAG_FIRST,
    SPEECH_INTERRUPT_DIAG_SECOND,
    SPEECH_INTERRUPT_DIAG_AVERAGE,
    SPEECH_INTERRUPT_DIAG_INDEPENDENT_AVERAGE,
    SPEECH_INTERRUPT_DIAG_DUAL_AEC,
    SPEECH_INTERRUPT_DIAG_SPATIAL,
    SPEECH_INTERRUPT_DIAG_LINEAR_AVERAGE,
    SPEECH_INTERRUPT_DIAG_SPATIAL_FIR,
    SPEECH_INTERRUPT_DIAG_ADAPTIVE_FIR,
    SPEECH_INTERRUPT_DIAG_SPATIAL_FIR_AEC,
    SPEECH_INTERRUPT_DIAG_ADAPTIVE_FIR_AEC,
    SPEECH_INTERRUPT_DIAG_WIDE_FIR,
    SPEECH_INTERRUPT_DIAG_WIDE_FIR_AEC,
    SPEECH_INTERRUPT_DIAG_WIDE_FIR_LINEAR,
    SPEECH_INTERRUPT_DIAG_WIDE_FIR_AGGR,
    SPEECH_INTERRUPT_DIAG_WIDE_FIR_SENSITIVE,
    SPEECH_INTERRUPT_DIAG_REFERENCE_NLMS,
    SPEECH_INTERRUPT_DIAG_REFERENCE_FIT,
    SPEECH_INTERRUPT_DIAG_AFE_SR,
    SPEECH_INTERRUPT_DIAG_AFE_FD,
    SPEECH_INTERRUPT_DIAG_REFERENCE_TRACKING,
    SPEECH_INTERRUPT_DIAG_FITTED_TRACKING,
    SPEECH_INTERRUPT_DIAG_AFE_FD_NORMAL,
    SPEECH_INTERRUPT_DIAG_FITTED_VADNET,
    SPEECH_INTERRUPT_DIAG_SPECTRUM,
    SPEECH_INTERRUPT_DIAG_REPLY_CONFIRM,
    SPEECH_INTERRUPT_DIAG_DIRECTIONAL_REPLY,
    SPEECH_INTERRUPT_DIAG_PRODUCT_WAKE,
    SPEECH_INTERRUPT_DIAG_AFE_DENOISE,
    SPEECH_INTERRUPT_DIAG_ECHO_EVIDENCE,
    SPEECH_INTERRUPT_DIAG_MODE_COUNT,
} SpeechInterruptDiagMode_t;

enum {
    SPEECH_INTERRUPT_DIAG_VAD = 1u << 0,
    SPEECH_INTERRUPT_DIAG_COHERENT = 1u << 1,
    SPEECH_INTERRUPT_DIAG_CLIP_GUARD = 1u << 2,
    SPEECH_INTERRUPT_DIAG_LOW_MARGIN = 1u << 3,
    SPEECH_INTERRUPT_DIAG_WARMING = 1u << 4,
    SPEECH_INTERRUPT_DIAG_NEAR = 1u << 5,
    SPEECH_INTERRUPT_DIAG_TRIGGER = 1u << 6,
    SPEECH_INTERRUPT_DIAG_DIRECTION = 1u << 7,
    SPEECH_INTERRUPT_DIAG_WEAK_REPLY = 1u << 8,
    SPEECH_INTERRUPT_DIAG_DUCK_FLOOR = 1u << 9,
    SPEECH_INTERRUPT_DIAG_NAME_START = 1u << 10,
};

void SpeechInterrupt_SetDiagMode(SpeechInterruptDiagMode_t mode);
bool SpeechInterrupt_DiagUsesAfe(SpeechInterruptDiagMode_t mode);
void SpeechInterrupt_SetDiagDetection(unsigned votes, bool pause_gate, bool reply, unsigned mic_delay);
void SpeechInterrupt_DiagEchoScore(unsigned first, unsigned last);
void SpeechInterrupt_DiagCounters(unsigned *resets, unsigned *overflows);
#endif

/* Вызывает только аудиозадача. Инициализация запускает отдельную задачу DSP. */
bool SpeechInterrupt_Init(void);
/* Новая сессия или разрыв выравнивания отменяет прошлые блоки и срабатывание. */
void SpeechInterrupt_Reset(void);
/* Следующая фраза использует тот же непрерывный поток DSP. */
void SpeechInterrupt_Rearm(void);
/* Микрофон и реальный вывод совпадают по времени. При перегрузке ожидания нет. */
bool SpeechInterrupt_Feed(const int16_t mic_first[SPEECH_INTERRUPT_SAMPLES],
    const int16_t mic_second[SPEECH_INTERRUPT_SAMPLES],
    const int16_t reference[SPEECH_INTERRUPT_SAMPLES], unsigned sequence, SpeechInterruptProfile_t profile,
    bool loud_reply, bool music_ducked, bool hosted_music);
/* Непрерывный выход для WakeNet. Пропущенные блоки или смена сессии отмечены разрывом. */
bool SpeechInterrupt_ReadClean(int16_t clean[SPEECH_INTERRUPT_SAMPLES], bool *gap, unsigned *sequence, bool *voice, bool *name_voice);
/* Однократное подтверждение перебивания делает доступной очищенную предысторию. */
bool SpeechInterrupt_Triggered(void);
/* После срабатывания выдаёт очищенные блоки и признак речи по порядку. */
bool SpeechInterrupt_Read(int16_t clean[SPEECH_INTERRUPT_SAMPLES], bool *speech, unsigned *sequence);
