#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "audio/track_page.h"
#include "radio_stream.h"

enum { HOSTED_MUSIC_COVER_SIZE = 96, HOSTED_MUSIC_COVER_BYTES = HOSTED_MUSIC_COVER_SIZE * HOSTED_MUSIC_COVER_SIZE * 2 };
enum { HOSTED_MUSIC_TRACK_LIMIT = 100, HOSTED_MUSIC_PLAYLISTS = HOSTED_MUSIC_TRACK_LIMIT + 1 }; // Максимальное число композиций серверного списка
enum { HOSTED_MUSIC_LOGIN_URL_BYTES = 512, HOSTED_MUSIC_LOGIN_CODE_BYTES = 32 }; // Размеры строк входа в байтах
typedef enum { HOSTED_MUSIC_IDLE, HOSTED_MUSIC_PENDING, HOSTED_MUSIC_FAILED,
    HOSTED_MUSIC_TRACK_UNAVAILABLE, HOSTED_MUSIC_QUEUE_END } HostedMusicStatus_t;
typedef enum { HOSTED_TRACKS_PENDING, HOSTED_TRACKS_READY, HOSTED_TRACKS_OFFLINE, HOSTED_TRACKS_FAILED } HostedTracksStatus_t;
typedef enum { HOSTED_LOGIN_IDLE, HOSTED_LOGIN_LOADING, HOSTED_LOGIN_WAITING, HOSTED_LOGIN_CONNECTED,
    HOSTED_LOGIN_EXPIRED, HOSTED_LOGIN_UNAVAILABLE, HOSTED_LOGIN_FAILED, HOSTED_LOGIN_DISCONNECTED,
    HOSTED_LOGIN_CODE_REQUIRED, HOSTED_LOGIN_CODE_WRONG, HOSTED_LOGIN_CODE_SUBMITTING } HostedMusicLoginStatus_t;

typedef struct {
    char url[RADIO_URL_BYTES]; // HTTPS-адрес MP3 по позиции байта
    char title[AUDIO_TRACK_TITLE_BYTES]; // Название по позиции байта UTF-8
    const char *ca_pem; // PEM для источника на том же HTTPS-адресе
    uint32_t duration_s; // Длительность в секундах, ноль при неизвестной
    uint32_t position_s; // Начальная позиция в секундах
    int64_t received_us; // Момент получения адреса, мкс
    uint64_t cover_revision; // Версия обложки либо ноль
    uint64_t revision; // Номер сетевого выбора для проверки очереди
    MusicOrigin_t origin; // Сервис, из которого получена композиция
    unsigned playlist; // Ноль для избранного либо номер плейлиста
    bool preserve_state; // Команда с колонки сохраняет состояние пуска или паузы
    bool queue_reset; // Первый трек завершённого списка, звук выключен
    bool remembered; // Метаданные сохранённого выбора без команды запуска
    bool prepared; // Подготовленный при старте адрес того же трека без команды пуска
    unsigned prepared_ttl_s; // Оставшийся срок подготовленного адреса при получении, с
    bool failed; // Ошибка подготовки выбранного трека
    unsigned queue_total; // Число треков в списке либо ноль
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
bool HostedMusic_RequestTracks(unsigned first, unsigned playlist, uint32_t *request_id);
bool HostedMusic_PlayIndex(unsigned index, unsigned playlist);
bool HostedMusic_PlayFound(MusicOrigin_t origin, const char *ticket);
bool HostedMusic_Step(int step);
/* Продолжает текущий список до его последней позиции. */
bool HostedMusic_Advance(const HostedMusicSelection_t *current);
bool HostedMusic_Seek(uint32_t seconds);
bool HostedMusic_Shuffle(void);
/* Результат соответствует запросу. До завершения обновления доступна пригодная страница того же каталога. */
HostedTracksStatus_t HostedMusic_CopyTracks(AudioTrackPage_t *page, unsigned *selected, unsigned first,
    unsigned playlist, uint32_t request_id);
/* Смена источника сбрасывает статус старых команд. */
void HostedMusic_SetOrigin(MusicOrigin_t origin);
HostedMusicStatus_t HostedMusic_Status(void);
/* Сетевая задача публикует маску подключенных аккаунтов, если сервер ее сообщил. */
bool HostedMusic_Configured(void);
/* Получен первый снимок выбора и доступности музыкальных аккаунтов. */
bool HostedMusic_StartupReady(void);
bool HostedMusic_Account(MusicOrigin_t origin, bool *connected);
/* Запускает вход из графического потока без ожидания сетевого ответа. */
bool HostedMusic_LoginStart(MusicOrigin_t origin);
bool HostedMusic_LoginSubmitCode(const char *code);
bool HostedMusic_Disconnect(MusicOrigin_t origin);
/* Адрес и код заполняются при ожидании, если переданных буферов достаточно. */
HostedMusicLoginStatus_t HostedMusic_LoginCopy(char *url, size_t capacity, char *code, size_t code_capacity);
/* Закрывает местный экран входа и прекращает его опрос. */
void HostedMusic_LoginCancel(void);
