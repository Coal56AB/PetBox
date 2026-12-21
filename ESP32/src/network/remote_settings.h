#pragma once

#include <stdbool.h>
#include <stddef.h>

/* Владелец карты передает учётные данные независимого сервиса настроек. */
bool RemoteSettings_Configure(const char *json, const char *ca_pem);

enum { REMOTE_PAIR_CODE_BYTES = 15, REMOTE_PAIR_LINK_BYTES = 282 }; // Буферы кода и ссылки, байты

/* Выключение приостанавливает обмен, положение переключателя хранится в NVS. */
bool RemoteSettings_Available(void);
bool RemoteSettings_Enabled(void);
void RemoteSettings_SetEnabled(bool enabled);
/* Сетевой сигнал ускоряет чтение очереди, сама команда остается на HTTPS. */
void RemoteSettings_Notify(void);

typedef enum {
    REMOTE_PAIR_DISABLED, // Сервис выключен либо не задан на карте
    REMOTE_PAIR_IDLE,     // Новый код доступен по запросу
    REMOTE_PAIR_WAIT,     // Сервер получает запрос регистрации
    REMOTE_PAIR_READY,    // Код действует
    REMOTE_PAIR_FAILED,   // Запрос не подтвержден
    REMOTE_PAIR_BOUND     // Код принят браузером владельца
} RemotePairStatus_t;

/* Экран запрашивает код и читает снимок без ожидания сети. */
void RemoteSettings_RequestPair(void);
RemotePairStatus_t RemoteSettings_PairStatus(char code[REMOTE_PAIR_CODE_BYTES]);
bool RemoteSettings_PairLink(char *url, size_t capacity);
