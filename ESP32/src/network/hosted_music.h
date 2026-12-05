#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "audio/track_page.h"
#include "radio_stream.h"

typedef struct {
    char url[RADIO_URL_BYTES]; // HTTPS-адрес MP3 по позиции байта
    char title[AUDIO_TRACK_TITLE_BYTES]; // Название по позиции байта UTF-8
    const char *ca_pem; // PEM для источника на том же HTTPS-адресе
    uint32_t duration_s; // Длительность в секундах, ноль при неизвестной
    int64_t received_us; // Момент получения адреса, мкс
} HostedMusicSelection_t;

/* Параметры передаются после монтирования карты. CA остаётся доступен до перезапуска. */
bool HostedMusic_Start(const char *url, const char *key, const char *ca);
/* Копирует адрес входа владельца без пароля и параметров запроса. */
bool HostedMusic_PortalUrl(char *url, size_t capacity);
/* Аудиозадача забирает последнюю команду без ожидания. */
bool HostedMusic_Take(HostedMusicSelection_t *selection);
