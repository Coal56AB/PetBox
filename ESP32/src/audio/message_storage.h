#pragma once

#include "app/message_archive.h"

enum {
    MESSAGE_STORAGE_MAX_SAMPLES = 16000 * 60, // Моно PCM16 за 60 секунд, отсчеты
    MESSAGE_STORAGE_MAX_WAV_BYTES = MESSAGE_STORAGE_MAX_SAMPLES * 2 + 1024 // PCM16 и заголовки RIFF, байты
};

/* Вызывает только владелец microSD. Родитель каталога заранее существует. */
MessageArchiveResult_t MessageStorage_Save(const char *directory, const Message_t *entry,
    const void *wav, size_t size);
/* Сохранение полученного из серверного архива сообщения с производной волной. */
MessageArchiveResult_t MessageStorage_SaveArchived(const char *directory, const Message_t *entry,
    const void *wav, size_t size);

/* Заполняет волну только выбранной записи. Недоступный WAV оставляет пустую волну. */
void MessageStorage_Waveform(const char *directory, MessageArchiveEntry_t *entry);
/* Удаляет запись и производный кэш волны. */
MessageArchiveResult_t MessageStorage_Delete(const char *directory, const char *id);
/* Удаляет локальную историю и исходящую очередь при полном сбросе. */
bool MessageStorage_ClearHistory(const char *directory);
