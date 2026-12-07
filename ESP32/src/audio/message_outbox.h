#pragma once

#include "message_storage.h"
#include "network/message_wire.h"

typedef struct {
    MessageWireEnvelope_t envelope; // Конверт, включая исходный выбор типа и адресата
    uint64_t sequence;              // Местный номер постановки в очередь
    bool server_saved;              // Сервер подтвердил сохранение сообщения
    bool device_saved;              // Устройство получателя подтвердило сохранение сообщения
} MessageOutboxEntry_t;

/* Вызывает владелец microSD. WAV готовится в переданном рабочем буфере. */
MessageArchiveResult_t MessageOutbox_Save(const char *directory, const MessageWireEnvelope_t *entry,
    const int16_t *pcm, uint32_t samples, uint8_t *wav, size_t capacity);
/* Сохраняет текст и маршрут без аудиовложения. Вызывает владелец microSD. */
MessageArchiveResult_t MessageOutbox_SaveText(const char *directory, const MessageWireEnvelope_t *entry);
/* Читает следующую запись текущей пары без подтверждения сервера. */
MessageArchiveResult_t MessageOutbox_Peek(const char *directory, uint64_t after,
    const char *device, const char *peer, MessageOutboxEntry_t *entry);
/* Читает следующую запись текущей пары без подтверждения получателя. */
MessageArchiveResult_t MessageOutbox_PeekAwaitingReceipt(const char *directory, uint64_t after,
    const char *device, const char *peer, MessageOutboxEntry_t *entry);
/* Читает сохраненную запись и ее состояние по ID. */
MessageArchiveResult_t MessageOutbox_Get(const char *directory, const char *id, MessageOutboxEntry_t *entry);
/* Читает проверенный WAV в буфер, которым владеет вызывающая сторона. */
MessageArchiveResult_t MessageOutbox_ReadWav(const char *directory, const char *id,
    void *wav, size_t capacity, size_t *size);
/* Вызывается после прикладного подтверждения HTTPS POST. */
MessageArchiveResult_t MessageOutbox_MarkServerSaved(const char *directory, const char *id);
/* Сохраняет подтверждение устройства после подтверждения сервера. */
MessageArchiveResult_t MessageOutbox_MarkDeviceSaved(const char *directory, const char *id);
