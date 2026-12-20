#include "radio_playback.h"

#include <string.h>

/* Причина конца транспорта учитывается отдельно от ошибки декодера. */
static size_t ReadStation(void *context, uint8_t *dst, size_t capacity, bool *ended, bool *failed)
{
    RadioPlayback_t *station = context;
    size_t read = RadioStream_Read(dst, capacity, ended, failed);
    if (*failed) {
        /* Принятый хвост еще может содержать целые кадры. */
        station->transport_failed = true;
        *failed = false;
        *ended = true;
    }
    return read;
}

/* Новое подключение начинает декодирование с чистыми буферами. */
static bool Connect(RadioPlayback_t *station)
{
    station->transport_failed = false;
    if (!RadioStream_Start(station->url, station->ca_pem, station->setup_timeout_ms))
        return false;
    station->decoder = Mp3Source_OpenInput(ReadStation, station);
    if (!station->decoder)
        RadioStream_Stop();
    return station->decoder != NULL;
}

bool RadioPlayback_Start(RadioPlayback_t *station, const char *url, const char *ca_pem, bool reconnect, unsigned setup_timeout_ms)
{
    size_t length = strnlen(url, sizeof(station->url));
    if (station->url[0] || !length || length == sizeof(station->url))
        return false;
    memcpy(station->url, url, length + 1);
    station->ca_pem = ca_pem;
    station->reconnect = reconnect;
    station->setup_timeout_ms = setup_timeout_ms;
    if (Connect(station))
        return true;
    *station = (RadioPlayback_t){0};
    return false;
}

void RadioPlayback_Stop(RadioPlayback_t *station)
{
    RadioStream_Stop();
    Mp3Source_Close(station->decoder);
    *station = (RadioPlayback_t){0};
}

void RadioPlayback_Pause(RadioPlayback_t *station, int64_t now)
{
    station->paused_at_us = now;
}

void RadioPlayback_Resume(RadioPlayback_t *station, int64_t now)
{
    if (station->retry_limit_us) {
        int64_t paused = now - station->paused_at_us;
        if (station->retry_at_us)
            station->retry_at_us += paused;
        station->retry_limit_us += paused;
    }
}

unsigned RadioPlayback_Read(RadioPlayback_t *station, int16_t *mono, unsigned capacity, int64_t now,
    bool *ended, bool *failed)
{
    *ended = false;
    *failed = station->retry_limit_us && now >= station->retry_limit_us;
    if (*failed)
        return 0;
    if (station->retry_at_us) {
        if (now < station->retry_at_us)
            return 0;
        station->retry_at_us = 0;
        if (!Connect(station)) {
            *failed = true;
            return 0;
        }
    }

    unsigned count = Mp3Source_Read(station->decoder, mono, capacity, ended, failed);
    if (count) {
        station->played = true;
        station->retry_limit_us = 0;
    }
    if (*ended && (station->transport_failed || station->retry_limit_us))
        *failed = true;
    if (*failed && station->reconnect && station->played && !station->retried && station->transport_failed) {
        /* Повтор не склеивает байты, оставшиеся после обрыва. */
        RadioStream_Stop();
        Mp3Source_Close(station->decoder);
        station->decoder = NULL;
        station->retried = true;
        station->retry_at_us = now + RADIO_RETRY_DELAY_US;
        station->retry_limit_us = now + RADIO_RETRY_LIMIT_US;
        *ended = *failed = false;
    }
    return count;
}
