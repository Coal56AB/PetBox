#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "audio/track_page.h"
#include "radio_stream.h"

enum { HOSTED_MUSIC_COVER_SIZE = 96, HOSTED_MUSIC_COVER_BYTES = HOSTED_MUSIC_COVER_SIZE * HOSTED_MUSIC_COVER_SIZE * 2 };
enum { HOSTED_MUSIC_TRACK_LIMIT = 100, HOSTED_MUSIC_PLAYLISTS = HOSTED_MUSIC_TRACK_LIMIT + 1 }; // Максимальное число композиций серверного списка
typedef enum { HOSTED_MUSIC_IDLE, HOSTED_MUSIC_PENDING, HOSTED_MUSIC_FAILED } HostedMusicStatus_t;

typedef struct {
    char url[RADIO_URL_BYTES]; // HTTPS-адрес MP3 по позиции байта
    char title[AUDIO_TRACK_TITLE_BYTES]; // Название по позиции байта UTF-8
    const char *ca_pem; // PEM для источника на том же HTTPS-адресе
    uint32_t duration_s; // Длительность в секундах, ноль при неизвестной
    uint32_t position_s; // Начальная позиция в секундах
    int64_t received_us; // Момент получения адреса, мкс
    uint64_t cover_revision; // Версия обложки либо ноль
    MusicOrigin_t origin; // Сервис, из которого получена композиция
    bool preserve_state; // Команда с колонки сохраняет состояние пуска или паузы
    bool seekable; // Сервер поддерживает выбор позиции для этой композиции
} HostedMusicSelection_t;

/* Параметры передаются после монтирования карты. CA остаётся доступен до перезапуска. */
bool HostedMusic_Start(const char *url, const char *key, const char *ca);
/* Копирует адрес входа владельца без пароля и параметров запроса. */
bool HostedMusic_PortalUrl(char *url, size_t capacity);
/* Аудиозадача забирает последнюю команду без ожидания. */
bool HostedMusic_Take(HostedMusicSelection_t *selection);
/* Графика копирует RGB565 указанной команды без ожидания сетевой задачи. */
bool HostedMusic_CopyCover(uint64_t revision, void *pixels);
/* Запрос страницы и команды плеера попадают в сетевую очередь без ожидания. */
/* Ноль обозначает избранное, HOSTED_MUSIC_PLAYLISTS обозначает каталог плейлистов. */
bool HostedMusic_RequestTracks(unsigned first, unsigned playlist);
bool HostedMusic_PlayIndex(unsigned index, unsigned playlist);
bool HostedMusic_PlayFound(const char *ticket);
bool HostedMusic_Step(int step);
bool HostedMusic_Seek(uint32_t seconds);
bool HostedMusic_Shuffle(void);
/* Графика копирует последнюю готовую страницу и номер выбранного трека. */
bool HostedMusic_CopyTracks(AudioTrackPage_t *page, unsigned *selected, unsigned playlist);
/* Смена источника сбрасывает статус старых команд. */
void HostedMusic_SetOrigin(MusicOrigin_t origin);
HostedMusicStatus_t HostedMusic_Status(void);
/* Сетевая задача публикует маску подключенных аккаунтов, если сервер ее сообщил. */
bool HostedMusic_Account(MusicOrigin_t origin, bool *connected);
