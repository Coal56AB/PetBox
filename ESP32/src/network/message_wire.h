#pragma once

#include <stddef.h>
#include "app/messages.h"

typedef struct {
    Message_t message;                   // Тип, автор и содержимое сообщения
    char recipient_id[MESSAGE_ID_BYTES]; // Байты ID устройства получателя
    char reply_to[MESSAGE_ID_BYTES];     // Байты ID исходного сообщения либо пустая строка
} MessageWireEnvelope_t;

/* Проверяет плоский JSON версии 1 и принадлежность входящего сообщения устройству. */
bool MessageWire_Decode(const char *data, size_t size, const char *own_id, MessageWireEnvelope_t *out);
/* Записывает JSON версии 1. Емкость включает завершающий ноль. */
bool MessageWire_Encode(const MessageWireEnvelope_t *entry, char *data, size_t capacity, size_t *size);
