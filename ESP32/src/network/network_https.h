#pragma once

#include <stdbool.h>
#include <stddef.h>

typedef enum {
    NETWORK_HTTPS_OK, NETWORK_HTTPS_INVALID_ARGUMENT, NETWORK_HTTPS_OFFLINE,
    NETWORK_HTTPS_CLOCK_UNAVAILABLE, NETWORK_HTTPS_TIMEOUT, NETWORK_HTTPS_BODY_TOO_LARGE,
    NETWORK_HTTPS_HTTP_ERROR, NETWORK_HTTPS_TRANSPORT_ERROR, NETWORK_HTTPS_CANCELED
} NetworkHttpsResult_t;

enum {
    NETWORK_HTTPS_VOICE_TYPE_BYTES = 8,
    NETWORK_HTTPS_VOICE_ANSWER_BYTES = 141,
    NETWORK_HTTPS_VOICE_CONVERSATION_BYTES = 33,
    NETWORK_HTTPS_VOICE_LOCAL_BYTES = 16,
    NETWORK_HTTPS_VOICE_PLACE_BYTES = 205, // До 64 байт имени и кода страны после процентного кодирования
    NETWORK_HTTPS_VOICE_DATE_BYTES = 11,   // Дата ГГГГ-ММ-ДД с завершающим нулём
    NETWORK_HTTPS_VOICE_WEATHER_AT_BYTES = 13, // Секунды UTC с завершающим нулём
    NETWORK_HTTPS_VOICE_SCHEDULE_BYTES = 108, // Шесть расписаний по 17 байт, разделители и нуль
    NETWORK_HTTPS_VOICE_NAME_BYTES = 73, // До 24 байт имени в процентной записи и завершающий нуль
    NETWORK_HTTPS_STREAM_CHUNK_BYTES = 8192 // Максимум одного участка PCM, байты
};

typedef struct {
    const char *entry_reason; // Причина начала голосового захвата, ASCII
    const char *request; // Значение X-PetBox-Voice-Type в POST, строчные латинские буквы
    char response_type[NETWORK_HTTPS_VOICE_TYPE_BYTES]; // Тип ответа в байтах ASCII либо пустая строка
    char response_answer[NETWORK_HTTPS_VOICE_ANSWER_BYTES]; // Подпись ответа в байтах Base64 либо пустая строка
    const char *music_position; // ASCII позиция и длительность трека в секундах либо NULL
    const char *music_accounts; // Маски проверенных и настроенных сервисов либо NULL
    const char *reply_played; // Кадры PCM, услышанные в прерванном ответе, либо NULL
    const char *conversation; // Токен голосового диалога, new или NULL
    char response_conversation[NETWORK_HTTPS_VOICE_CONVERSATION_BYTES]; // Токен ответа ASCII либо пустая строка
    const char *local_info; // ASCII время и текущие условия погоды либо NULL
    const char *place; // Сохранённое место прогноза в процентном кодировании либо NULL
    const char *date; // Местная дата либо NULL
    const char *weather_at; // Метка свежих условий в секундах UTC либо NULL
    const char *schedules; // Снимок будильников и напоминаний в ASCII либо NULL
    const char *gender; // Пол питомца, male или female
    const char *temperament; // Характер питомца, цифра от 0 до 2 в снимке диалога
    const char *name; // Имя колонки в процентном кодировании либо NULL
    const char *state; // Режим передачи снимка full, same либо NULL
    const char *recovery; // Готовность восстановить снимок, токен отложенной реплики либо NULL
    char response_state[3]; // Подтверждение снимка ok либо пустая строка
    char response_stream[6]; // Поддержка pcm16 либо пустая строка
    char response_reply[6]; // Подтверждение потока ответа pcm16 либо пустая строка
    bool response_pcm_type; // Content-Type соответствует сырым отсчётам PCM16
    bool music_only; // POST использует короткий ответ фонового режима плеера
    bool music_reply_wav; // Фоновый запрос принимает короткий WAV с командой в заголовке
} NetworkHttpsVoiceHeaders_t;

/* Токен диалога состоит из 32 строчных шестнадцатеричных цифр. */
bool NetworkHttps_VoiceToken(const char *token);

typedef enum {
    NETWORK_HTTPS_STREAM_WAIT, NETWORK_HTTPS_STREAM_DATA, NETWORK_HTTPS_STREAM_END, NETWORK_HTTPS_STREAM_ERROR
} NetworkHttpsStream_t;

/* Сеанс TLS принадлежит одной задаче и сохраняется между запросами к одному шлюзу. */
typedef struct {
    void *client; // Дескриптор клиента SDK с билетом TLS
    char url[256]; // Проверенный адрес шлюза в байтах UTF-8
    const char *ca_pem; // Долгоживущий PEM или системный пакет при NULL
    const char *key; // Долгоживущий ключ устройства или NULL
    unsigned fresh_at_s; // Время первого подключения без сохраненного клиента, секунды работы
    unsigned renew_after_s; // Предложенный шлюзом срок обновления от полного обмена, с, либо 0
    unsigned auth_fresh_at_s; // Владелец авторизованных запросов: время TLS-сеанса плюс один, с
    bool connection_open; // Предыдущий HTTP-ответ разрешил дальнейшие запросы по тому же сокету
} NetworkHttpsSession_t;

/* Сетевой владелец освобождает клиент и его билет перед полным обновлением TLS. */
void NetworkHttps_ClearSession(NetworkHttpsSession_t *session);

typedef struct {
    const char *content_type; // Content-Type запроса, строка ASCII
    const void *prefix;       // Первый участок тела, доступный до возврата функции
    size_t prefix_size;       // Размер первого участка, байты
    const void *data;         // Второй участок тела, доступный до возврата функции
    size_t data_size;         // Размер второго участка, байты
    bool (*canceled)(void *context); // Неблокирующая проверка отмены либо NULL
    const void *suffix;      // Приложение к данным голосового запроса либо NULL
    size_t suffix_size;      // Размер приложения, байты
    void *context;                   // Аргумент проверки отмены до возврата функции
    NetworkHttpsVoiceHeaders_t *voice; // Необязательные заголовки голосового шлюза
    const char *pair_revision; // Значение ревизии пары в десятичной записи либо NULL
    unsigned response_wait_ms; // Предельное ожидание заголовков, мс, или один вызов SDK при нуле
    unsigned connect_timeout_ms; // Особый предел открытия фонового соединения, мс, либо 0
    bool retry_connect; // Повтор соединения только до передачи команды серверу
    const char *ca_pem; // Необязательный доверенный PEM для запроса без учетных данных
    NetworkHttpsStream_t (*stream)(void *context, const void **data, size_t *size); // Неблокирующий источник PCM либо NULL
    NetworkHttpsResult_t (*receive_pcm)(void *context, const void *data, size_t size, size_t total); // Данные ответа в байтах; NULL открывает поток
    unsigned reply_limit_seconds; // Предел потокового звука, секунд, либо 0 для базового режима
    NetworkHttpsSession_t *session; // Необязательный сеанс HTTPS POST голосовой задачи
} NetworkHttpsPayload_t;

typedef struct {
    const char *username; // Имя устройства для Basic auth внутри TLS
    const char *password; // Пароль устройства, доступный до возврата
    const char *ca_pem; // Корневой сертификат PEM либо NULL для штатного пакета
    NetworkHttpsSession_t *session; // Необязательный TLS-сеанс владельца авторизованных запросов
    bool persistent; // Владелец удерживает проверенное соединение между короткими запросами
} NetworkHttpsAuth_t;

/* Фоновый владелец читает один ответ HTTPS. Емкость в байтах учитывает завершающий нуль */
NetworkHttpsResult_t NetworkHttps_Get(const char *url, char *body, size_t capacity,
    size_t *received, int *http_status);

/* Фоновый владелец отправляет участки тела одним HTTPS POST. Емкость ответа учитывает завершающий нуль */
/* Источник потока возвращает DATA с четным размером в байтах и памятью до следующего вызова. */
NetworkHttpsResult_t NetworkHttps_Post(const char *url, const NetworkHttpsPayload_t *payload,
    char *response, size_t capacity, size_t *received, int *http_status);

/* Обращения к архиву аутентифицируют устройство только внутри проверенного TLS. */
NetworkHttpsResult_t NetworkHttps_GetAuth(const char *url, const NetworkHttpsAuth_t *auth,
    char *response, size_t capacity, size_t *received, int *http_status);
/* Короткое фоновое чтение уступает прикладной команде. Общий предел задаётся в мс. */
NetworkHttpsResult_t NetworkHttps_GetAuthCancelable(const char *url, const NetworkHttpsAuth_t *auth,
    char *response, size_t capacity, size_t *received, int *http_status,
    unsigned timeout_ms, bool (*canceled)(void *context), void *context);
NetworkHttpsResult_t NetworkHttps_SendAuth(const char *url, bool put, const NetworkHttpsAuth_t *auth,
    const NetworkHttpsPayload_t *payload, char *response, size_t capacity, size_t *received, int *http_status);
