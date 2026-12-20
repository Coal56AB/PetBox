#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "audio/speech_message.h"
#include "network_https.h"

enum {
    SPEECH_GATEWAY_URL_BYTES = 256,
    SPEECH_GATEWAY_TEXT_BYTES = 104,
    SPEECH_GATEWAY_CA_BYTES = 8192, // Максимальный размер доверенного PEM на карте, байты
    SPEECH_GATEWAY_RESPONSE_WAIT_MS = 12000, // Срок ожидания заголовков после отправки WAV, мс
    SPEECH_GATEWAY_REPLY_MAX_SAMPLES = 16000 * 20, // Отсчеты WAV за 20 секунд
    SPEECH_GATEWAY_REPLY_MAX_BYTES = SPEECH_GATEWAY_REPLY_MAX_SAMPLES * sizeof(int16_t) + 1024, // Байты WAV
    SPEECH_GATEWAY_MUSIC_REPLY_MAX_SAMPLES = 16000 * 6, // Отсчёты короткого фонового WAV
    SPEECH_GATEWAY_MUSIC_REPLY_MAX_BYTES = SPEECH_GATEWAY_MUSIC_REPLY_MAX_SAMPLES * sizeof(int16_t) + 1024,
    SPEECH_GATEWAY_PCM_MAX_SECONDS = 60 // Предел озвучки при чтении из кольца, секунд
};

typedef struct {
    uint32_t request; // Номер отправки фразы
    NetworkHttpsResult_t result; // Итог запроса или проверки ответа
    SpeechMessageKind_t kind; // Ручной выбор либо тип, определенный шлюзом
    bool audio; // Очередь приняла звук для этой отправки
    bool speech_unrecognized; // Шлюз принял запись, но не распознал слов
    bool music_only; // Результат фоновой команды плеера, расшифровка обращения или NO_COMMAND
    char text[SPEECH_GATEWAY_TEXT_BYTES]; // UTF-8 по позиции байта с завершающим нулем
} SpeechGatewayResponse_t;

typedef struct {
    uint32_t request;    // Номер отправки, которой принадлежал буфер
    int16_t *allocation; // Возвращенный буфер захвата в PSRAM
} SpeechGatewayClip_t;

typedef struct SpeechGatewayPcm SpeechGatewayPcm_t;

typedef struct {
    uint32_t request; // Номер отправки, которой принадлежит ответ
    FILE *stream;     // Поток в памяти на первом отсчете
    void *allocation; // Буфер WAV в PSRAM до закрытия потока
    uint32_t samples; // Число отсчетов PCM16 на 16 кГц
    SpeechGatewayPcm_t *pcm; // Кольцо ответа HTTPS вместо буфера WAV
    bool music_only;  // Короткое подтверждение фоновой команды плеера
} SpeechGatewayReply_t;

/* Работник принимает буфер PCM16. Необязательные PEM и ключ доступны до выключения. */
bool SpeechGateway_Start(const char *url, const char *ca_pem, const char *key, uint32_t request, int16_t *allocation,
    unsigned offset, unsigned samples, SpeechMessageKind_t kind, const char *entry_reason);
/* Фоновая проба не занимает номер запроса. Возвращает завершение проверки. */
bool SpeechGateway_Probe(const char *url, const char *ca_pem, const char *key);
/* Первый успешный ответ пробного запроса подтверждает готовность шлюза. */
bool SpeechGateway_ProbeReady(void);
/* Поток доступен после подтверждения шлюзом. */
bool SpeechGateway_BeginStream(const char *url, const char *ca_pem, const char *key, uint32_t request,
    const char *entry_reason);
bool SpeechGateway_FeedStream(uint32_t request, const int16_t *pcm, unsigned samples);
void SpeechGateway_EndStream(uint32_t request);
/* Общая очередь принимает PCM16 от первого отсчёта и всегда освобождает его после успешной передачи владения. */
bool SpeechGateway_Music(const char *url, const char *ca_pem, const char *key, uint32_t request,
    int16_t *allocation, unsigned samples);
/* Отмечает отмену текущей отправки, сохраняя занятый слот до закрытия клиента. */
void SpeechGateway_Cancel(uint32_t request);
bool SpeechGateway_Busy(void);
/* Следующая отправка начинает диалог без контекста прежнего экрана. */
void SpeechGateway_ReplyInterrupted(unsigned played_frames);
bool SpeechGateway_HasInterruptedReply(void);
void SpeechGateway_EndConversation(void);
/* Имя из настроек публикуется для следующих запросов диалога. */
void SpeechGateway_SetPetMale(bool male);
void SpeechGateway_SetName(const char *name);
/* Читает завершенный ответ без ожидания. */
bool SpeechGateway_Response(SpeechGatewayResponse_t *response);
/* Передает аудиозадаче буфер после неуспешной отправки. */
bool SpeechGateway_TakeClip(SpeechGatewayClip_t *clip);
/* Передает аудиозадаче WAV или право чтения кольца PCM. */
bool SpeechGateway_TakeReply(SpeechGatewayReply_t *reply);
/* Читает до samples отсчётов из кольца без ожидания. */
unsigned SpeechGateway_ReadPcm(SpeechGatewayPcm_t *pcm, int16_t *samples, unsigned count, bool *ended, bool *failed);
/* Освобождает право чтения. После остановки сети освобождается кольцо. */
void SpeechGateway_ClosePcm(SpeechGatewayPcm_t *pcm);
bool SpeechGateway_PcmEnded(SpeechGatewayPcm_t *pcm);
