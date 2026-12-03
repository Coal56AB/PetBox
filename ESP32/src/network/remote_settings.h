#pragma once

#include <stdbool.h>

/* Владелец карты передает учётные данные независимого сервиса настроек. */
bool RemoteSettings_Configure(const char *json, const char *ca_pem);

enum { REMOTE_PAIR_CODE_BYTES = 15 };

typedef enum {
    REMOTE_PAIR_DISABLED, // Сервис не задан на карте
    REMOTE_PAIR_IDLE,     // Новый код доступен по запросу
    REMOTE_PAIR_WAIT,     // Сервер получает запрос регистрации
    REMOTE_PAIR_READY,    // Код действует
    REMOTE_PAIR_FAILED    // Запрос не подтвержден
} RemotePairStatus_t;

/* Экран запрашивает код и читает снимок без ожидания сети. */
void RemoteSettings_RequestPair(void);
RemotePairStatus_t RemoteSettings_PairStatus(char code[REMOTE_PAIR_CODE_BYTES]);
