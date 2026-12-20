#pragma once

#include "mp3_source.h"
#include "network/radio_stream.h"

enum { RADIO_RETRY_DELAY_US = 1000000, RADIO_RETRY_LIMIT_US = 12000000 };

typedef struct {
    Mp3Source_t *decoder;        // Декодер текущего подключения, NULL между попытками
    char url[RADIO_URL_BYTES];   // Байты адреса выбранной станции
    const char *ca_pem;          // Постоянный PEM локального плеера или NULL
    unsigned setup_timeout_ms;  // Срок установки соединения и получения заголовков, мс
    int64_t retry_at_us;         // Время начала повторного подключения, мкс
    int64_t retry_limit_us;      // Срок получения новых кадров, мкс
    int64_t paused_at_us;        // Время начала паузы, мкс
    bool played;                 // Станция уже выдала кадры PCM
    bool reconnect;              // Прямой эфир может открыться повторно
    bool retried;                // Повторное подключение в этой сессии израсходовано
    bool transport_failed;       // Декодер получил ошибку от сетевого транспорта
} RadioPlayback_t;

/* Выбирает станцию и начинает отдельную сессию воспроизведения. */
bool RadioPlayback_Start(RadioPlayback_t *station, const char *url, const char *ca_pem, bool reconnect, unsigned setup_timeout_ms);
/* Отменяет подключение и освобождает декодер. */
void RadioPlayback_Stop(RadioPlayback_t *station);
/* Учитывает ручную паузу в сроке повторной попытки. */
void RadioPlayback_Pause(RadioPlayback_t *station, int64_t now);
void RadioPlayback_Resume(RadioPlayback_t *station, int64_t now);
/* Выдает доступные PCM-кадры, ожидание дает ноль без конца и ошибки. */
unsigned RadioPlayback_Read(RadioPlayback_t *station, int16_t *mono, unsigned capacity, int64_t now,
    bool *ended, bool *failed);
