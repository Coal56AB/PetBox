#pragma once

#include <stddef.h>
#include "messages.h"

typedef enum {
    MESSAGE_ARCHIVE_OK, MESSAGE_ARCHIVE_DUPLICATE, MESSAGE_ARCHIVE_NOT_FOUND,
    MESSAGE_ARCHIVE_INVALID, MESSAGE_ARCHIVE_IO, MESSAGE_ARCHIVE_DELETED
} MessageArchiveResult_t;

enum { MESSAGE_WAVEFORM_BARS = 32 };

typedef struct {
    Message_t message; // Метаданные опубликованного сообщения
    uint64_t sequence; // Порядковый номер местного приема, начиная с 1
    uint8_t waveform[MESSAGE_WAVEFORM_BARS]; // Относительный пик PCM по временной корзине, 0..255
    bool waveform_ready; // Волна рассчитана из доступного вложения
} MessageArchiveEntry_t;

typedef struct {
    int64_t created_at; // Время UTC опорной записи, секунды
    uint64_t sequence; // Порядковый номер опорной записи, 0 для первой страницы
} MessageArchiveCursor_t;

/* Вызывает только владелец microSD. Родитель каталога и указанный audio_id уже существуют. */
MessageArchiveResult_t MessageArchive_Save(const char *directory, const Message_t *entry);
/* Сохраняет вложение перед метаданными, используя результат того же поиска в архиве. */
typedef MessageArchiveResult_t (*MessageArchiveAttachment_t)(const char *directory, const Message_t *entry,
    const Message_t *previous, const void *context);
MessageArchiveResult_t MessageArchive_SaveAttached(const char *directory, const Message_t *entry,
    MessageArchiveAttachment_t save_attachment, const void *context);

/* Читает одну опубликованную запись вместе с отметкой прослушивания. */
MessageArchiveResult_t MessageArchive_Get(const char *directory, const char *id, MessageArchiveEntry_t *entry);
/* Ищет прежнее имя вложения с посимвольной сверкой регистра на FAT. */
bool MessageArchive_LegacyAudioPath(char *path, size_t capacity, const char *directory, const char *id);
/* Публикует отметку после полного проигрывания. Повтор сохраняет прежнюю отметку. */
MessageArchiveResult_t MessageArchive_MarkHeard(const char *directory, const char *id);
/* Удаляет видимое содержимое, сохраняя краткую отметку от повторной доставки. */
MessageArchiveResult_t MessageArchive_Delete(const char *directory, const char *id);
/* Заполняет страницу от новых к старым. before_sequence = 0 открывает первую страницу. */
MessageArchiveResult_t MessageArchive_ReadPage(const char *directory, uint64_t before_sequence,
    MessageArchiveEntry_t *entries, size_t capacity, size_t *count);
/* Страница диалога по времени и номеру приема, включая исходящие. */
MessageArchiveResult_t MessageArchive_ReadChronological(const char *directory, MessageArchiveCursor_t before,
    MessageArchiveEntry_t *entries, size_t capacity, size_t *count);
/* Читает непрослушанные от старых к новым после курсора. Ноль открывает начало. */
MessageArchiveResult_t MessageArchive_ReadUnheardAfter(const char *directory, uint64_t after_sequence,
    MessageArchiveEntry_t *entries, size_t capacity, size_t *count);
