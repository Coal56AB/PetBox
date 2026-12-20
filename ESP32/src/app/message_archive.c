#define _POSIX_C_SOURCE 200809L

#include "message_archive.h"

#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    ARCHIVE_PATH_BYTES = 256,                      // Путь с завершающим нулем, байты
    SEQUENCE_DIGITS = 16,                          // Разряды шестнадцатеричного номера
    KEY_BYTES = 2 * (MESSAGE_ID_BYTES - 1) + 1,    // Код ID с завершающим нулем, байты
    ARCHIVE_NAME_BYTES = SEQUENCE_DIGITS + KEY_BYTES + 7, // Имя с расширением и нулем, байты
    PAGE_CANDIDATES = 8 // Имена страницы и запас на поврежденные записи
};

typedef struct {
    uint64_t sequence; // Порядковый номер приема сообщения
    char name[ARCHIVE_NAME_BYTES]; // Имя файла метаданных по позиции байта
} ArchiveCandidate_t;

typedef struct {
    uint8_t format[4];           // Сигнатура и версия записи по позиции байта
    uint8_t sequence[8];         // Номер приема по разряду little endian
    uint8_t created_at[8];       // UTC, секунды, по разряду little endian
    uint8_t duration_ms[4];      // Длительность, мс, по разряду little endian
    uint8_t type;                // Код типа сообщения
    char id[MESSAGE_ID_BYTES];   // Байты ID сообщения
    char sender_id[MESSAGE_ID_BYTES]; // Байты ID отправителя
    char audio_id[MESSAGE_ID_BYTES];  // Байты ссылки на сохраненное аудио
    char text[MESSAGE_TEXT_BYTES];    // Байты текста UTF-8
    uint8_t checksum[4];         // CRC32 по разряду little endian
} ArchiveRecord_t;

static const uint8_t record_format[] = {'P', 'B', 'M', 1}; // Сигнатура и версия по байтам
static const uint8_t heard_format[] = {'P', 'B', 'H', 1};  // Сигнатура отметки по байтам
static const uint8_t deleted_format[] = {'P', 'B', 'D', 1}; // Сигнатура удаления по байтам
static const char hex[] = "0123456789abcdef"; // Цифра по значению полубайта

/* Разряды сериализуются явно и не зависят от выравнивания структуры C. */
static void PutNumber(uint8_t *bytes, size_t length, uint64_t value)
{
    for (size_t index = 0; index < length; ++index) {
        bytes[index] = (uint8_t)value;
        value >>= 8;
    }
}

static uint64_t GetNumber(const uint8_t *bytes, size_t length)
{
    uint64_t value = 0;
    for (size_t index = length; index > 0; --index)
        value = (value << 8) | bytes[index - 1];
    return value;
}

/* Контрольная сумма отделяет опубликованную запись от поврежденного файла. */
static uint32_t RecordChecksum(const ArchiveRecord_t *record)
{
    const uint8_t *bytes = (const uint8_t *)record;
    uint32_t crc = UINT32_MAX;
    for (size_t index = 0; index < offsetof(ArchiveRecord_t, checksum); ++index) {
        crc ^= bytes[index];
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1) ? UINT32_C(0xedb88320) : 0);
    }
    return ~crc;
}

/* Код двух полубайтов сохраняет различие регистра на FAT. */
static void EncodeKey(const char *id, char key[KEY_BYTES])
{
    size_t index = 0;
    for (; id[index]; ++index) {
        unsigned value = (unsigned char)id[index];
        key[2 * index] = hex[value >> 4];
        key[2 * index + 1] = hex[value & 15];
    }
    key[2 * index] = 0;
}

static bool BuildPath(char path[ARCHIVE_PATH_BYTES], const char *directory, const char *name)
{
    if (!directory || !*directory)
        return false;
    const char *separator = directory[strlen(directory) - 1] == '/' ? "" : "/";
    int bytes = snprintf(path, ARCHIVE_PATH_BYTES, "%s%s%s", directory, separator, name);
    return bytes > 0 && bytes < ARCHIVE_PATH_BYTES;
}

bool MessageArchive_LegacyAudioPath(char *path, size_t capacity, const char *directory, const char *id)
{
    if (!path || !capacity || !directory || !*directory || !Messages_ValidId(id, false))
        return false;
    DIR *listing = opendir(directory);
    if (!listing)
        return false;
    char name[MESSAGE_ID_BYTES + sizeof(".WAV")]; // Прежнее имя файла по позиции символа
    snprintf(name, sizeof(name), "%s.WAV", id);
    bool found = false;
    struct dirent *item;
    while ((item = readdir(listing))) {
        if (!strcmp(item->d_name, name)) {
            found = true;
            break;
        }
    }
    if (closedir(listing) || !found)
        return false;
    const char *separator = directory[strlen(directory) - 1] == '/' ? "" : "/";
    int bytes = snprintf(path, capacity, "%s%s%s", directory, separator, name);
    return bytes > 0 && (size_t)bytes < capacity;
}

/* Имя опубликованного файла служит записью индекса. Временный файл сюда не попадает. */
static uint64_t RecordSequence(const char *name)
{
    size_t length = strlen(name);
    if (length < SEQUENCE_DIGITS + 7 || length >= ARCHIVE_NAME_BYTES ||
        name[SEQUENCE_DIGITS] != '-' || (strcmp(name + length - 4, ".msg") && strcmp(name + length - 4, ".del")))
        return 0;
    size_t key_length = length - SEQUENCE_DIGITS - 5;
    if ((key_length & 1) || key_length >= KEY_BYTES)
        return 0;
    uint64_t sequence = 0;
    for (size_t index = 0; index < length - 4; ++index) {
        if (index == SEQUENCE_DIGITS)
            continue;
        const char *digit = strchr(hex, name[index]);
        if (!digit)
            return 0;
        if (index < SEQUENCE_DIGITS)
            sequence = (sequence << 4) | (unsigned)(digit - hex);
    }
    return sequence;
}

static MessageArchiveResult_t ReadExact(const char *path, void *data, size_t size);

static MessageArchiveResult_t ReadDeleted(const char *path)
{
    uint8_t marker[sizeof(deleted_format)]; // Сигнатура удаления по позиции байта
    MessageArchiveResult_t result = ReadExact(path, marker, sizeof(marker));
    if (result == MESSAGE_ARCHIVE_OK && memcmp(marker, deleted_format, sizeof(marker)))
        return MESSAGE_ARCHIVE_INVALID;
    return result;
}

/* Позиция файла восстанавливается из каталога, отдельный указатель на карте не нужен. */
static MessageArchiveResult_t Locate(const char *directory, const char *id,
    char name[ARCHIVE_NAME_BYTES], uint64_t *sequence)
{
    DIR *listing = opendir(directory);
    if (!listing)
        return errno == ENOENT ? MESSAGE_ARCHIVE_NOT_FOUND : MESSAGE_ARCHIVE_IO;
    char key[KEY_BYTES]; // Шестнадцатеричный ID по позиции символа
    EncodeKey(id, key);
    size_t key_length = strlen(key);
    MessageArchiveResult_t result = MESSAGE_ARCHIVE_NOT_FOUND;
    *sequence = 0;
    uint64_t found = 0;
    for (;;) {
        errno = 0;
        struct dirent *item = readdir(listing);
        if (!item) {
            if (errno)
                result = MESSAGE_ARCHIVE_IO;
            break;
        }
        uint64_t candidate = RecordSequence(item->d_name);
        if (!candidate)
            continue;
        if (candidate > *sequence)
            *sequence = candidate;
        const char *item_key = item->d_name + SEQUENCE_DIGITS + 1;
        if (strlen(item_key) == key_length + 4 && !memcmp(key, item_key, key_length)) {
            if (!strcmp(item_key + key_length, ".del")) {
                char path[ARCHIVE_PATH_BYTES]; // Путь к отметке по позиции символа
                MessageArchiveResult_t read = BuildPath(path, directory, item->d_name) ?
                    ReadDeleted(path) : MESSAGE_ARCHIVE_INVALID;
                if (read == MESSAGE_ARCHIVE_OK || read == MESSAGE_ARCHIVE_IO) {
                    result = read == MESSAGE_ARCHIVE_OK ? MESSAGE_ARCHIVE_DELETED : read;
                    break;
                }
                if (result == MESSAGE_ARCHIVE_NOT_FOUND)
                    result = MESSAGE_ARCHIVE_INVALID;
                continue;
            }
            strcpy(name, item->d_name);
            found = candidate;
            result = MESSAGE_ARCHIVE_OK;
        }
    }
    if (found)
        *sequence = found;
    return closedir(listing) ? MESSAGE_ARCHIVE_IO : result;
}

static MessageArchiveResult_t ReadExact(const char *path, void *data, size_t size)
{
    struct stat status;
    if (stat(path, &status))
        return errno == ENOENT ? MESSAGE_ARCHIVE_NOT_FOUND : MESSAGE_ARCHIVE_IO;
    if (!S_ISREG(status.st_mode))
        return MESSAGE_ARCHIVE_INVALID;
    FILE *file = fopen(path, "rb");
    if (!file)
        return errno == ENOENT ? MESSAGE_ARCHIVE_NOT_FOUND : MESSAGE_ARCHIVE_IO;
    bool exact = fread(data, 1, size, file) == size && fgetc(file) == EOF;
    bool error = ferror(file) != 0;
    if (fclose(file) || error)
        return MESSAGE_ARCHIVE_IO;
    return exact ? MESSAGE_ARCHIVE_OK : MESSAGE_ARCHIVE_INVALID;
}

static bool HeardPath(char path[ARCHIVE_PATH_BYTES], const char *directory, const char *name)
{
    char marker[ARCHIVE_NAME_BYTES]; // Имя отметки по позиции символа
    size_t stem = strlen(name) - 4;
    memcpy(marker, name, stem);
    memcpy(marker + stem, ".heard", sizeof(".heard"));
    return BuildPath(path, directory, marker);
}

static MessageArchiveResult_t ReadHeard(const char *path)
{
    uint8_t format[sizeof(heard_format)]; // Сигнатура прочитанной отметки по байтам
    MessageArchiveResult_t result = ReadExact(path, format, sizeof(format));
    if (result == MESSAGE_ARCHIVE_OK && memcmp(format, heard_format, sizeof(format)))
        return MESSAGE_ARCHIVE_INVALID;
    return result;
}

static bool DeletedPath(char path[ARCHIVE_PATH_BYTES], const char *directory, const char *name)
{
    char marker[ARCHIVE_NAME_BYTES]; // Имя отметки по позиции символа
    size_t stem = strlen(name) - 4;
    memcpy(marker, name, stem);
    memcpy(marker + stem, ".del", sizeof(".del"));
    return BuildPath(path, directory, marker);
}

/* Полное имя, номер и данные сверяются до передачи записи вызывающему. */
static MessageArchiveResult_t ReadRecord(const char *directory, const char *name, uint64_t sequence,
    MessageArchiveEntry_t *entry)
{
    char path[ARCHIVE_PATH_BYTES]; // Путь к записи по позиции символа
    if (!DeletedPath(path, directory, name))
        return MESSAGE_ARCHIVE_INVALID;
    MessageArchiveResult_t result = ReadDeleted(path);
    if (result == MESSAGE_ARCHIVE_OK)
        return MESSAGE_ARCHIVE_DELETED;
    if (result == MESSAGE_ARCHIVE_IO)
        return result;
    if (!BuildPath(path, directory, name))
        return MESSAGE_ARCHIVE_INVALID;
    ArchiveRecord_t record;
    result = ReadExact(path, &record, sizeof(record));
    if (result != MESSAGE_ARCHIVE_OK)
        return result;
    if (memcmp(record.format, record_format, sizeof(record_format)) ||
        GetNumber(record.sequence, sizeof(record.sequence)) != sequence ||
        GetNumber(record.checksum, sizeof(record.checksum)) != RecordChecksum(&record))
        return MESSAGE_ARCHIVE_INVALID;

    Message_t message = {0};
    memcpy(message.id, record.id, sizeof(record.id));
    memcpy(message.sender_id, record.sender_id, sizeof(record.sender_id));
    memcpy(message.audio_id, record.audio_id, sizeof(record.audio_id));
    memcpy(message.text, record.text, sizeof(record.text));
    /* Старший бит кода типа хранит направление. Прежние записи остаются входящими. */
    message.outgoing = (record.type & 0x80) != 0;
    message.type = (SpeechMessageKind_t)(record.type & 0x7f);
    message.duration_ms = (uint32_t)GetNumber(record.duration_ms, sizeof(record.duration_ms));
    uint64_t utc = GetNumber(record.created_at, sizeof(record.created_at));
    message.created_at = utc <= INT64_MAX ? (int64_t)utc : -1 - (int64_t)(UINT64_MAX - utc);
    if (!Messages_Validate(&message))
        return MESSAGE_ARCHIVE_INVALID;
    char key[KEY_BYTES]; // Код ID из содержимого по позиции символа
    EncodeKey(message.id, key);
    const char *name_key = name + SEQUENCE_DIGITS + 1;
    if (strlen(name_key) != strlen(key) + 4 || strncmp(name_key, key, strlen(key)))
        return MESSAGE_ARCHIVE_INVALID;
    if (!HeardPath(path, directory, name))
        return MESSAGE_ARCHIVE_INVALID;
    result = ReadHeard(path);
    if (result == MESSAGE_ARCHIVE_IO)
        return result;
    /* Неполная отметка оставляет сообщение непрослушанным. */
    message.heard = message.outgoing || result == MESSAGE_ARCHIVE_OK;
    *entry = (MessageArchiveEntry_t){ .message = message, .sequence = sequence };
    return MESSAGE_ARCHIVE_OK;
}

/* Публикация FAT идет в свободное имя после синхронизации и закрытия. */
static bool Publish(const char *path, const char *temporary, const void *data, size_t size, bool replace_invalid)
{
    FILE *file = fopen(temporary, "wb");
    if (!file)
        return false;
    bool flushed = fwrite(data, 1, size, file) == size && fflush(file) == 0 && fsync(fileno(file)) == 0;
    if (!fclose(file) && flushed && (!replace_invalid || !unlink(path)) && !rename(temporary, path))
        return true;
    unlink(temporary);
    return false;
}

MessageArchiveResult_t MessageArchive_SaveAttached(const char *directory, const Message_t *entry,
    MessageArchiveAttachment_t save_attachment, const void *context)
{
    char path[ARCHIVE_PATH_BYTES], temporary[ARCHIVE_PATH_BYTES]; // Пути по позиции символа
    if (!Messages_Validate(entry) || !BuildPath(temporary, directory, ".message.tmp"))
        return MESSAGE_ARCHIVE_INVALID;
    if (mkdir(directory, 0777) && errno != EEXIST)
        return MESSAGE_ARCHIVE_IO;
    char name[ARCHIVE_NAME_BYTES]; // Имя опубликованной записи по позиции символа
    uint64_t sequence = 0;
    MessageArchiveResult_t result = Locate(directory, entry->id, name, &sequence);
    bool replace_invalid = false;
    if (result == MESSAGE_ARCHIVE_DELETED)
        return MESSAGE_ARCHIVE_DUPLICATE;
    if (result == MESSAGE_ARCHIVE_OK) {
        MessageArchiveEntry_t previous;
        result = ReadRecord(directory, name, sequence, &previous);
        if (result == MESSAGE_ARCHIVE_DELETED)
            return MESSAGE_ARCHIVE_DUPLICATE;
        if (result == MESSAGE_ARCHIVE_OK) {
            if (save_attachment) {
                result = save_attachment(directory, entry, &previous.message, context);
                if (result != MESSAGE_ARCHIVE_OK)
                    return result;
            }
            return MESSAGE_ARCHIVE_DUPLICATE;
        }
        if (result != MESSAGE_ARCHIVE_INVALID)
            return result;
        replace_invalid = true;
    } else {
        if (result != MESSAGE_ARCHIVE_NOT_FOUND || sequence == UINT64_MAX)
            return MESSAGE_ARCHIVE_IO;
        char key[KEY_BYTES]; // Шестнадцатеричный ID по позиции символа
        EncodeKey(entry->id, key);
        ++sequence;
        snprintf(name, sizeof(name), "%016" PRIx64 "-%s.msg", sequence, key);
    }
    if (!BuildPath(path, directory, name))
        return MESSAGE_ARCHIVE_INVALID;
    /* Повторная доставка заменяет только поврежденный файл записи. */
    if (replace_invalid) {
        struct stat status;
        if (stat(path, &status) || !S_ISREG(status.st_mode))
            return MESSAGE_ARCHIVE_IO;
    }

    if (save_attachment) {
        result = save_attachment(directory, entry, NULL, context);
        if (result != MESSAGE_ARCHIVE_OK)
            return result;
    }

    ArchiveRecord_t record = {0};
    memcpy(record.format, record_format, sizeof(record_format));
    PutNumber(record.sequence, sizeof(record.sequence), sequence);
    PutNumber(record.created_at, sizeof(record.created_at), (uint64_t)entry->created_at);
    PutNumber(record.duration_ms, sizeof(record.duration_ms), entry->duration_ms);
    record.type = (uint8_t)entry->type | (entry->outgoing ? 0x80 : 0);
    strcpy(record.id, entry->id);
    strcpy(record.sender_id, entry->sender_id);
    strcpy(record.audio_id, entry->audio_id);
    strcpy(record.text, entry->text);
    PutNumber(record.checksum, sizeof(record.checksum), RecordChecksum(&record));
    return Publish(path, temporary, &record, sizeof(record), replace_invalid) ? MESSAGE_ARCHIVE_OK : MESSAGE_ARCHIVE_IO;
}

MessageArchiveResult_t MessageArchive_Save(const char *directory, const Message_t *entry)
{
    return MessageArchive_SaveAttached(directory, entry, NULL, NULL);
}

MessageArchiveResult_t MessageArchive_Get(const char *directory, const char *id, MessageArchiveEntry_t *entry)
{
    if (!directory || !*directory || !entry || !Messages_ValidId(id, false))
        return MESSAGE_ARCHIVE_INVALID;
    char name[ARCHIVE_NAME_BYTES]; // Имя опубликованной записи по позиции символа
    uint64_t sequence;
    MessageArchiveResult_t result = Locate(directory, id, name, &sequence);
    return result == MESSAGE_ARCHIVE_OK ? ReadRecord(directory, name, sequence, entry) : result;
}

MessageArchiveResult_t MessageArchive_MarkHeard(const char *directory, const char *id)
{
    if (!directory || !*directory || !Messages_ValidId(id, false))
        return MESSAGE_ARCHIVE_INVALID;
    char name[ARCHIVE_NAME_BYTES]; // Имя опубликованной записи по позиции символа
    uint64_t sequence;
    MessageArchiveResult_t result = Locate(directory, id, name, &sequence);
    if (result != MESSAGE_ARCHIVE_OK)
        return result;
    MessageArchiveEntry_t entry;
    result = ReadRecord(directory, name, sequence, &entry);
    if (result != MESSAGE_ARCHIVE_OK || entry.message.heard)
        return result;
    char path[ARCHIVE_PATH_BYTES], temporary[ARCHIVE_PATH_BYTES]; // Пути по позиции символа
    if (!HeardPath(path, directory, name) || !BuildPath(temporary, directory, ".heard.tmp"))
        return MESSAGE_ARCHIVE_INVALID;
    /* Некорректная отметка заменяется только после удаления поврежденного файла. */
    result = ReadHeard(path);
    if (result == MESSAGE_ARCHIVE_OK || result == MESSAGE_ARCHIVE_IO)
        return result;
    if (result == MESSAGE_ARCHIVE_INVALID) {
        struct stat status;
        if (stat(path, &status) || !S_ISREG(status.st_mode) || unlink(path))
            return MESSAGE_ARCHIVE_IO;
    }
    return Publish(path, temporary, heard_format, sizeof(heard_format), false) ? MESSAGE_ARCHIVE_OK : MESSAGE_ARCHIVE_IO;
}

MessageArchiveResult_t MessageArchive_Delete(const char *directory, const char *id)
{
    if (!directory || !*directory || !Messages_ValidId(id, false))
        return MESSAGE_ARCHIVE_INVALID;
    char name[ARCHIVE_NAME_BYTES]; // Имя удаляемой записи по позиции символа
    uint64_t sequence;
    MessageArchiveResult_t result = Locate(directory, id, name, &sequence);
    if (result != MESSAGE_ARCHIVE_OK)
        return result;
    MessageArchiveEntry_t entry;
    result = ReadRecord(directory, name, sequence, &entry);
    if (result != MESSAGE_ARCHIVE_OK)
        return result;
    char path[ARCHIVE_PATH_BYTES], temporary[ARCHIVE_PATH_BYTES]; // Пути по позиции символа
    if (!DeletedPath(path, directory, name) || !BuildPath(temporary, directory, ".delete.tmp"))
        return MESSAGE_ARCHIVE_INVALID;
    result = ReadDeleted(path);
    if (result == MESSAGE_ARCHIVE_IO)
        return result;
    if (result == MESSAGE_ARCHIVE_INVALID) {
        struct stat status;
        if (stat(path, &status) || !S_ISREG(status.st_mode) || unlink(path))
            return MESSAGE_ARCHIVE_IO;
    }
    if (result != MESSAGE_ARCHIVE_OK && !Publish(path, temporary, deleted_format, sizeof(deleted_format), false))
        return MESSAGE_ARCHIVE_IO;
    if (!BuildPath(path, directory, name) || unlink(path))
        return MESSAGE_ARCHIVE_IO;
    if (HeardPath(path, directory, name))
        unlink(path);
    /* Идентификатор совпадает только у принадлежащего этой записи вложения. */
    if (!strcmp(entry.message.audio_id, id)) {
        if (Messages_AudioPath(path, sizeof(path), directory, id))
            unlink(path);
        if (MessageArchive_LegacyAudioPath(path, sizeof(path), directory, id))
            unlink(path);
    }
    return MESSAGE_ARCHIVE_OK;
}

/* Сравнение включает единственный местный номер для сообщений с одинаковым временем. */
static bool Older(const MessageArchiveEntry_t *entry, MessageArchiveCursor_t cursor)
{
    return entry->message.created_at < cursor.created_at ||
        (entry->message.created_at == cursor.created_at && entry->sequence < cursor.sequence);
}

/* На каждой итерации сохраняется только лучшая часть страницы. */
static MessageArchiveResult_t ReadPage(const char *directory, MessageArchiveCursor_t before, bool oldest_unheard, bool chronological,
    MessageArchiveEntry_t *entries, size_t capacity, size_t *count)
{
    if (!directory || !*directory || !entries || !capacity || !count)
        return MESSAGE_ARCHIVE_INVALID;
    *count = 0;
    uint64_t cursor = before.sequence;
    DIR *listing = opendir(directory);
    if (!listing)
        return errno == ENOENT ? MESSAGE_ARCHIVE_OK : MESSAGE_ARCHIVE_IO;
    MessageArchiveResult_t result = MESSAGE_ARCHIVE_OK;
    for (;;) {
        errno = 0;
        struct dirent *item = readdir(listing);
        if (!item) {
            if (errno)
                result = MESSAGE_ARCHIVE_IO;
            break;
        }
        uint64_t sequence = RecordSequence(item->d_name);
        if (!sequence || strcmp(item->d_name + strlen(item->d_name) - 4, ".msg") ||
            (!chronological && (oldest_unheard ? sequence <= cursor : cursor && sequence >= cursor)))
            continue;
        if (!chronological && *count == capacity) {
            uint64_t edge = entries[capacity - 1].sequence;
            if (oldest_unheard ? sequence >= edge : sequence <= edge)
                continue;
        }
        MessageArchiveEntry_t candidate;
        MessageArchiveResult_t read = ReadRecord(directory, item->d_name, sequence, &candidate);
        if (read == MESSAGE_ARCHIVE_IO) {
            result = read;
            break;
        }
        if (read != MESSAGE_ARCHIVE_OK || (oldest_unheard && candidate.message.heard))
            continue;
        MessageArchiveCursor_t key = {candidate.message.created_at, candidate.sequence};
        if (chronological && ((cursor && !Older(&candidate, before)) ||
                (*count == capacity && !Older(&entries[capacity - 1], key))))
            continue;
        size_t index = *count < capacity ? (*count)++ : capacity - 1;
        while (index && (chronological ? Older(&entries[index - 1], key) :
                oldest_unheard ? entries[index - 1].sequence > sequence : entries[index - 1].sequence < sequence)) {
            entries[index] = entries[index - 1];
            --index;
        }
        entries[index] = candidate;
    }
    return closedir(listing) ? MESSAGE_ARCHIVE_IO : result;
}

MessageArchiveResult_t MessageArchive_ReadPage(const char *directory, uint64_t before_sequence,
    MessageArchiveEntry_t *entries, size_t capacity, size_t *count)
{
    if (!directory || !*directory || !entries || !capacity || !count)
        return MESSAGE_ARCHIVE_INVALID;
    if (capacity > PAGE_CANDIDATES)
        return ReadPage(directory, (MessageArchiveCursor_t){.sequence = before_sequence}, false, false, entries, capacity, count);

    *count = 0;
    DIR *listing = opendir(directory);
    if (!listing)
        return errno == ENOENT ? MESSAGE_ARCHIVE_OK : MESSAGE_ARCHIVE_IO;

    ArchiveCandidate_t candidates[PAGE_CANDIDATES]; // Имена по убыванию номера приема
    unsigned used = 0;
    bool fallback = false;
    bool failed = false;
    /* Имена задают порядок, поэтому карта читает содержимое только выбранных записей. */
    for (;;) {
        errno = 0;
        struct dirent *item = readdir(listing);
        if (!item) {
            failed = errno != 0;
            break;
        }
        uint64_t sequence = RecordSequence(item->d_name);
        if (!sequence || strcmp(item->d_name + strlen(item->d_name) - 4, ".msg") ||
            (before_sequence && sequence >= before_sequence))
            continue;
        unsigned position = 0;
        while (position < used && candidates[position].sequence > sequence)
            ++position;
        if (position < used && candidates[position].sequence == sequence) {
            fallback = true;
            break;
        }
        if (position == PAGE_CANDIDATES)
            continue;
        if (used < PAGE_CANDIDATES)
            ++used;
        memmove(&candidates[position + 1], &candidates[position], (used - position - 1) * sizeof(*candidates));
        candidates[position].sequence = sequence;
        strcpy(candidates[position].name, item->d_name);
    }
    if (closedir(listing) || failed)
        return MESSAGE_ARCHIVE_IO;
    if (fallback)
        return ReadPage(directory, (MessageArchiveCursor_t){.sequence = before_sequence}, false, false, entries, capacity, count);

    for (unsigned index = 0; index < used && *count < capacity; ++index) {
        ArchiveCandidate_t *candidate = &candidates[index];
        MessageArchiveResult_t result = ReadRecord(directory, candidate->name, candidate->sequence, &entries[*count]);
        if (result == MESSAGE_ARCHIVE_IO)
            return result;
        if (result == MESSAGE_ARCHIVE_OK)
            ++*count;
    }
    /* За поврежденными записями полной пачки могут оставаться более старые сообщения. */
    if (*count < capacity && used == PAGE_CANDIDATES)
        return ReadPage(directory, (MessageArchiveCursor_t){.sequence = before_sequence}, false, false, entries, capacity, count);
    return MESSAGE_ARCHIVE_OK;
}

MessageArchiveResult_t MessageArchive_ReadChronological(const char *directory, MessageArchiveCursor_t before,
    MessageArchiveEntry_t *entries, size_t capacity, size_t *count)
{
    return ReadPage(directory, before, false, true, entries, capacity, count);
}

MessageArchiveResult_t MessageArchive_ReadUnheardAfter(const char *directory, uint64_t after_sequence,
    MessageArchiveEntry_t *entries, size_t capacity, size_t *count)
{
    return ReadPage(directory, (MessageArchiveCursor_t){.sequence = after_sequence}, true, false, entries, capacity, count);
}
