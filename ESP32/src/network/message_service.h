#pragma once

#include <stdbool.h>
#include "app/messages.h"

/* Проверка приглашения не запускает обмен и не меняет текущую пару. */
bool MessageService_ConfigValid(const char *json);
/* Владелец аудиозадачи передает профиль пары при запуске. */
bool MessageService_Configure(const char *json, const char *ca_pem, bool archive_available);
/* Долгоживущая пара опубликована после успешного старта сетевого владельца. */
bool MessageService_CopyPair(char device[MESSAGE_ID_BYTES], char peer[MESSAGE_ID_BYTES]);
/* Пользовательский снимок взаимного согласия и доступности сервера. */
typedef enum {
    MESSAGE_PAIR_UNCONFIGURED, MESSAGE_PAIR_UNAVAILABLE, MESSAGE_PAIR_OFFLINE_CONSENT, MESSAGE_PAIR_OFFLINE_ACTIVE,
    MESSAGE_PAIR_AVAILABLE,
    MESSAGE_PAIR_WAITING, MESSAGE_PAIR_ACTIVE, MESSAGE_PAIR_CHANGING
} MessagePairState_t;

/* Снимок согласия обновляется сетевой задачей. */
MessagePairState_t MessageService_PairState(void);
/* Графика передает запрос, а сетевая задача выполняет HTTPS. */
bool MessageService_SetConsent(bool consent);
