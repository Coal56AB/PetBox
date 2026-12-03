#pragma once

#include <stdbool.h>
#include "app/messages.h"

/* Вызывается один раз владельцем microSD после чтения конфигурации пары. */
bool MessageService_Configure(const char *json, const char *ca_pem);
/* Долгоживущая пара опубликована после успешного старта сетевого владельца. */
bool MessageService_CopyPair(char device[MESSAGE_ID_BYTES], char peer[MESSAGE_ID_BYTES]);
/* Подписка MQTT подтверждена брокером. */
bool MessageService_Connected(void);
