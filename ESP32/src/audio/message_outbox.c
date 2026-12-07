#define _POSIX_C_SOURCE 200809L

#include "message_outbox.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_rom_crc.h"
#include "wav.h"

enum {
    PATH_BYTES = 256,                      // Емкость пути с завершающим нулем, байты
    MARK_BYTES = 4,                        // Длина сигнатуры подтверждения, байты
    PAGE_COUNT = 4,                        // Записи во временной странице
    KEY_BYTES = 2 * (MESSAGE_ID_BYTES - 1) + 1 // Код ID с завершающим нулем, байты
};

typedef struct {
    uint8_t signature[4];               // Версия маршрута по позиции байта
    uint8_t type;                       // Исходный выбор типа
    char recipient_id[MESSAGE_ID_BYTES]; // Байты ID получателя
    char reply_to[MESSAGE_ID_BYTES];     // Байты ID исходного сообщения либо пустая строка
    uint8_t crc[4];                     // CRC32 по разряду little endian
} RouteRecord_t;

static const uint8_t route_format[] = {'P', 'B', 'O', 1}; // Сигнатура маршрута по позиции байта
static const uint8_t saved_format[MARK_BYTES] = {'P', 'B', 'S', 1};   // Сигнатура сервера по позиции байта
static const uint8_t receipt_format[MARK_BYTES] = {'P', 'B', 'D', 1}; // Сигнатура получателя по позиции байта

/* Кодирование сохраняет различие регистра маршрута на FAT. */
static void EncodeKey(const char *id, char key[KEY_BYTES])
{
    static const char hex[] = "0123456789abcdef"; // Цифры по значению полубайта
    size_t index = 0;
    for (; id[index]; ++index) {
        unsigned value = (unsigned char)id[index];
        key[2 * index] = hex[value >> 4];
        key[2 * index + 1] = hex[value & 15];
    }
    key[2 * index] = 0;
}

static bool Path(char path[PATH_BYTES], const char *directory, const char *name, const char *suffix)
{
    const char *separator = directory[strlen(directory) - 1] == '/' ? "" : "/";
    int bytes = snprintf(path, PATH_BYTES, "%s%s%s%s", directory, separator, name, suffix);
    return bytes > 0 && bytes < PATH_BYTES;
}

static bool EntryPath(char path[PATH_BYTES], const char *directory, const char *id, const char *suffix)
{
    char key[KEY_BYTES]; // Код ID по позиции символа
    EncodeKey(id, key);
    return Path(path, directory, key, suffix);
}

static MessageArchiveResult_t ReadExact(const char *path, void *data, size_t size)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return errno == ENOENT ? MESSAGE_ARCHIVE_NOT_FOUND : MESSAGE_ARCHIVE_IO;
    bool exact = fread(data, 1, size, file) == size && fgetc(file) == EOF;
    bool error = ferror(file) != 0;
    if (fclose(file) || error)
        return MESSAGE_ARCHIVE_IO;
    return exact ? MESSAGE_ARCHIVE_OK : MESSAGE_ARCHIVE_INVALID;
}

/* Только владелец карты записывает временный файл перед публикацией. */
static bool Publish(const char *path, const void *data, size_t size)
{
    char temporary[PATH_BYTES]; // Путь временной записи по позиции символа
    int length = snprintf(temporary, sizeof(temporary), "%s.part", path);
    if (length <= 0 || length >= PATH_BYTES)
        return false;
    FILE *file = fopen(temporary, "wb");
    if (!file)
        return false;
    bool flushed = fwrite(data, 1, size, file) == size && fflush(file) == 0 && fsync(fileno(file)) == 0;
    if (!fclose(file) && flushed && !rename(temporary, path))
        return true;
    unlink(temporary);
    return false;
}

static bool ValidType(SpeechMessageKind_t type)
{
    return type == SPEECH_MESSAGE_AUTO || type == SPEECH_MESSAGE_MESSAGE || type == SPEECH_MESSAGE_WISH;
}

/* CRC проверяется до интерпретации ID получателя. */
static uint32_t RouteCrc(const RouteRecord_t *route)
{
    return esp_rom_crc32_le(0, (const uint8_t *)route, offsetof(RouteRecord_t, crc));
}

static void MakeRoute(RouteRecord_t *route, const MessageWireEnvelope_t *entry)
{
    memcpy(route->signature, route_format, sizeof(route_format));
    route->type = (uint8_t)entry->message.type;
    strcpy(route->recipient_id, entry->recipient_id);
    strcpy(route->reply_to, entry->reply_to);
    uint32_t crc = RouteCrc(route);
    for (unsigned index = 0; index < sizeof(route->crc); ++index)
        route->crc[index] = (uint8_t)(crc >> (8 * index));
}

static MessageArchiveResult_t ReadRoute(const char *directory, const char *id, RouteRecord_t *route)
{
    char path[PATH_BYTES]; // Путь маршрута по позиции символа
    if (!EntryPath(path, directory, id, ".route"))
        return MESSAGE_ARCHIVE_INVALID;
    MessageArchiveResult_t result = ReadExact(path, route, sizeof(*route));
    if (result != MESSAGE_ARCHIVE_OK)
        return result;
    if (memcmp(route->signature, route_format, sizeof(route_format)) ||
            !ValidType((SpeechMessageKind_t)route->type) ||
            !Messages_ValidId(route->recipient_id, false) || !Messages_ValidId(route->reply_to, true))
        return MESSAGE_ARCHIVE_INVALID;
    uint32_t crc = RouteCrc(route);
    for (unsigned index = 0; index < sizeof(route->crc); ++index) {
        if (route->crc[index] != (uint8_t)(crc >> (8 * index)))
            return MESSAGE_ARCHIVE_INVALID;
    }
    return MESSAGE_ARCHIVE_OK;
}

/* Маршрут остается согласованным, даже если еще не опубликованы WAV и запись архива. */
static MessageArchiveResult_t SaveRoute(const char *directory, const MessageWireEnvelope_t *entry)
{
    RouteRecord_t route = {0}, previous;
    MakeRoute(&route, entry);
    MessageArchiveResult_t result = ReadRoute(directory, entry->message.id, &previous);
    if (result == MESSAGE_ARCHIVE_OK)
        return memcmp(&route, &previous, sizeof(route)) ? MESSAGE_ARCHIVE_INVALID : MESSAGE_ARCHIVE_OK;
    if (result != MESSAGE_ARCHIVE_NOT_FOUND)
        return result;
    char path[PATH_BYTES]; // Путь маршрута по позиции символа
    if (!EntryPath(path, directory, entry->message.id, ".route"))
        return MESSAGE_ARCHIVE_INVALID;
    return Publish(path, &route, sizeof(route)) ? MESSAGE_ARCHIVE_OK : MESSAGE_ARCHIVE_IO;
}

static bool ValidKey(const char *directory, const char *id)
{
    return directory && *directory && Messages_ValidId(id, false);
}

static bool ValidDraft(const char *directory, const MessageWireEnvelope_t *entry)
{
    return entry && ValidKey(directory, entry->message.id) && ValidType(entry->message.type) &&
        Messages_ValidId(entry->recipient_id, false) && Messages_ValidId(entry->reply_to, true);
}

/* Архив хранит конкретный тип, маршрут сохраняет исходный выбор. */
static SpeechMessageKind_t ArchiveType(SpeechMessageKind_t type)
{
    return type == SPEECH_MESSAGE_AUTO ? SPEECH_MESSAGE_MESSAGE : type;
}

static MessageArchiveResult_t PrepareDraft(const char *directory, const MessageWireEnvelope_t *entry,
    const Message_t *accepted)
{
    if (!Messages_Validate(accepted) || !strcmp(accepted->sender_id, entry->recipient_id))
        return MESSAGE_ARCHIVE_INVALID;
    if (mkdir(directory, 0777) && errno != EEXIST)
        return MESSAGE_ARCHIVE_IO;
    return SaveRoute(directory, entry);
}

MessageArchiveResult_t MessageOutbox_Save(const char *directory, const MessageWireEnvelope_t *entry,
    const int16_t *pcm, uint32_t samples, uint8_t *wav, size_t capacity)
{
    if (!ValidDraft(directory, entry) || !pcm || !wav || !samples || samples > MESSAGE_STORAGE_MAX_SAMPLES)
        return MESSAGE_ARCHIVE_INVALID;
    size_t pcm_bytes = (size_t)samples * sizeof(*pcm);
    if (capacity < WAV_HEADER_BYTES + pcm_bytes)
        return MESSAGE_ARCHIVE_INVALID;

    Message_t accepted = entry->message;
    accepted.type = ArchiveType(accepted.type);
    strcpy(accepted.audio_id, accepted.id);
    accepted.duration_ms = samples / 16;

    MessageArchiveResult_t result = PrepareDraft(directory, entry, &accepted);
    if (result != MESSAGE_ARCHIVE_OK)
        return result;
    memmove(wav + WAV_HEADER_BYTES, pcm, pcm_bytes);
    if (!Wav_MakeHeader(wav, samples))
        return MESSAGE_ARCHIVE_INVALID;
    return MessageStorage_Save(directory, &accepted, wav, WAV_HEADER_BYTES + pcm_bytes);
}

MessageArchiveResult_t MessageOutbox_SaveText(const char *directory, const MessageWireEnvelope_t *entry)
{
    if (!ValidDraft(directory, entry) || entry->message.audio_id[0] || entry->message.duration_ms)
        return MESSAGE_ARCHIVE_INVALID;
    Message_t accepted = entry->message;
    accepted.type = ArchiveType(accepted.type);
    MessageArchiveResult_t result = PrepareDraft(directory, entry, &accepted);
    return result == MESSAGE_ARCHIVE_OK ? MessageStorage_Save(directory, &accepted, NULL, 0) : result;
}

static MessageArchiveResult_t ReadMark(const char *directory, const char *id, const char *suffix,
    const uint8_t format[MARK_BYTES])
{
    char path[PATH_BYTES]; // Путь отметки по позиции символа
    uint8_t bytes[MARK_BYTES]; // Сигнатура по позиции байта
    if (!EntryPath(path, directory, id, suffix))
        return MESSAGE_ARCHIVE_INVALID;
    MessageArchiveResult_t result = ReadExact(path, bytes, sizeof(bytes));
    if (result == MESSAGE_ARCHIVE_OK && memcmp(bytes, format, sizeof(bytes)))
        return MESSAGE_ARCHIVE_INVALID;
    return result;
}

static MessageArchiveResult_t ReadDelivery(const char *directory, const char *id,
    bool *server_saved, bool *device_saved)
{
    MessageArchiveResult_t result = ReadMark(directory, id, ".sent", saved_format);
    if (result != MESSAGE_ARCHIVE_OK && result != MESSAGE_ARCHIVE_NOT_FOUND)
        return result;
    *server_saved = result == MESSAGE_ARCHIVE_OK;
    *device_saved = false;
    if (!*server_saved)
        return MESSAGE_ARCHIVE_OK;
    result = ReadMark(directory, id, ".receipt", receipt_format);
    *device_saved = result == MESSAGE_ARCHIVE_OK;
    return result == MESSAGE_ARCHIVE_NOT_FOUND ? MESSAGE_ARCHIVE_OK : result;
}

static MessageArchiveResult_t Describe(const char *directory, const MessageArchiveEntry_t *archive,
    bool server_saved, bool device_saved, MessageOutboxEntry_t *entry)
{
    RouteRecord_t route;
    MessageArchiveResult_t result = ReadRoute(directory, archive->message.id, &route);
    if (result != MESSAGE_ARCHIVE_OK)
        return result == MESSAGE_ARCHIVE_NOT_FOUND ? MESSAGE_ARCHIVE_INVALID : result;
    const Message_t *message = &archive->message;
    bool valid_content = message->audio_id[0] ? !strcmp(message->audio_id, message->id) :
        message->text[0] && !message->duration_ms;
    if (message->type != ArchiveType((SpeechMessageKind_t)route.type) || !valid_content ||
            !strcmp(message->sender_id, route.recipient_id))
        return MESSAGE_ARCHIVE_INVALID;
    *entry = (MessageOutboxEntry_t){ .envelope.message = archive->message,
        .sequence = archive->sequence, .server_saved = server_saved, .device_saved = device_saved };
    entry->envelope.message.type = (SpeechMessageKind_t)route.type;
    strcpy(entry->envelope.recipient_id, route.recipient_id);
    strcpy(entry->envelope.reply_to, route.reply_to);
    return MESSAGE_ARCHIVE_OK;
}

MessageArchiveResult_t MessageOutbox_Get(const char *directory, const char *id, MessageOutboxEntry_t *entry)
{
    if (!entry || !ValidKey(directory, id))
        return MESSAGE_ARCHIVE_INVALID;
    MessageArchiveEntry_t archive;
    MessageArchiveResult_t result = MessageArchive_Get(directory, id, &archive);
    if (result != MESSAGE_ARCHIVE_OK)
        return result;
    bool server_saved, device_saved;
    result = ReadDelivery(directory, id, &server_saved, &device_saved);
    return result == MESSAGE_ARCHIVE_OK ? Describe(directory, &archive, server_saved, device_saved, entry) : result;
}

/* Отбор обеих очередей идет по одному индексу с ограниченной памятью. */
static MessageArchiveResult_t Peek(const char *directory, bool awaiting_receipt, uint64_t sequence,
    const char *device, const char *peer, MessageOutboxEntry_t *entry)
{
    if (!directory || !*directory || !entry)
        return MESSAGE_ARCHIVE_INVALID;
    for (;;) {
        MessageArchiveEntry_t page[PAGE_COUNT]; // Записи по порядку постановки
        size_t count = 0;
        /* Исходящая папка использует индекс архива, отметки прослушивания в ней отсутствуют. */
        MessageArchiveResult_t result = MessageArchive_ReadUnheardAfter(directory, sequence, page, PAGE_COUNT, &count);
        if (result != MESSAGE_ARCHIVE_OK)
            return result;
        if (!count)
            return MESSAGE_ARCHIVE_NOT_FOUND;
        for (size_t index = 0; index < count; ++index) {
            if (strcmp(page[index].message.sender_id, device))
                continue;
            bool server_saved, device_saved;
            result = ReadDelivery(directory, page[index].message.id, &server_saved, &device_saved);
            if (result == MESSAGE_ARCHIVE_INVALID)
                continue;
            if (result != MESSAGE_ARCHIVE_OK)
                return result;
            if (server_saved != awaiting_receipt || device_saved)
                continue;
            result = Describe(directory, &page[index], server_saved, device_saved, entry);
            if (result == MESSAGE_ARCHIVE_OK && strcmp(entry->envelope.recipient_id, peer))
                continue;
            if (result != MESSAGE_ARCHIVE_INVALID)
                return result;
        }
        sequence = page[count - 1].sequence;
    }
}

MessageArchiveResult_t MessageOutbox_Peek(const char *directory, uint64_t after,
    const char *device, const char *peer, MessageOutboxEntry_t *entry)
{
    return Peek(directory, false, after, device, peer, entry);
}

MessageArchiveResult_t MessageOutbox_PeekAwaitingReceipt(const char *directory, uint64_t after,
    const char *device, const char *peer, MessageOutboxEntry_t *entry)
{
    return Peek(directory, true, after, device, peer, entry);
}

MessageArchiveResult_t MessageOutbox_ReadWav(const char *directory, const char *id,
    void *wav, size_t capacity, size_t *size)
{
    if (!wav || !size)
        return MESSAGE_ARCHIVE_INVALID;
    *size = 0;
    MessageOutboxEntry_t entry;
    MessageArchiveResult_t result = MessageOutbox_Get(directory, id, &entry);
    if (result != MESSAGE_ARCHIVE_OK)
        return result;
    char path[PATH_BYTES]; // Путь звука по позиции символа
    if (!Messages_AudioPath(path, sizeof(path), directory, entry.envelope.message.audio_id))
        return MESSAGE_ARCHIVE_INVALID;
    FILE *file = fopen(path, "rb");
    if (!file)
        return MESSAGE_ARCHIVE_IO;

    uint32_t samples;
    result = MESSAGE_ARCHIVE_INVALID;
    if (Wav_Open(file, &samples) && samples && samples <= MESSAGE_STORAGE_MAX_SAMPLES &&
            samples / 16 == entry.envelope.message.duration_ms) {
        size_t expected = WAV_HEADER_BYTES + samples * sizeof(int16_t);
        if (expected <= capacity && !fseek(file, 0, SEEK_SET) &&
                fread(wav, 1, expected, file) == expected && fgetc(file) == EOF) {
            result = MESSAGE_ARCHIVE_OK;
            *size = expected;
        }
    }
    bool error = ferror(file) != 0;
    if (fclose(file) || error) {
        *size = 0;
        return MESSAGE_ARCHIVE_IO;
    }
    return result;
}

static MessageArchiveResult_t MarkSaved(const char *directory, const char *id, bool received)
{
    MessageOutboxEntry_t entry;
    MessageArchiveResult_t result = MessageOutbox_Get(directory, id, &entry);
    if (result != MESSAGE_ARCHIVE_OK)
        return result;
    if (received && !entry.server_saved)
        return MESSAGE_ARCHIVE_INVALID;
    if (received ? entry.device_saved : entry.server_saved)
        return MESSAGE_ARCHIVE_DUPLICATE;
    char path[PATH_BYTES]; // Путь отметки по позиции символа
    if (!EntryPath(path, directory, id, received ? ".receipt" : ".sent"))
        return MESSAGE_ARCHIVE_INVALID;
    return Publish(path, received ? receipt_format : saved_format, MARK_BYTES) ? MESSAGE_ARCHIVE_OK : MESSAGE_ARCHIVE_IO;
}

MessageArchiveResult_t MessageOutbox_MarkServerSaved(const char *directory, const char *id)
{
    return MarkSaved(directory, id, false);
}

MessageArchiveResult_t MessageOutbox_MarkDeviceSaved(const char *directory, const char *id)
{
    return MarkSaved(directory, id, true);
}
