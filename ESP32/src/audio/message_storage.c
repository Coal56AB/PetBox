#define _POSIX_C_SOURCE 200809L

#include "message_storage.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "wav.h"

enum {
    STORAGE_PATH_BYTES = 256,   // Путь с завершающим нулем, байты
    STORAGE_TEMP_SLOTS = 32,    // Число имен для незавершенных записей
    COMPARE_BYTES = 256         // Буфер сверки сохраненного WAV, байты
};

/* Штатный анализатор проверяет PCM. Длина RIFF также охватывает весь файл. */
static bool VoiceHeader(const uint8_t *wav, size_t size, uint32_t *duration_ms)
{
    if (!wav || size < WAV_HEADER_BYTES || size > MESSAGE_STORAGE_MAX_WAV_BYTES)
        return false;
    uint32_t chunk = wav[4] | (uint32_t)wav[5] << 8 | (uint32_t)wav[6] << 16 | (uint32_t)wav[7] << 24;
    if (chunk != size - 8)
        return false;
    FILE *stream = fmemopen((void *)wav, size, "rb");
    if (!stream)
        return false;
    uint32_t samples = 0;
    bool valid = Wav_Open(stream, &samples) && samples <= MESSAGE_STORAGE_MAX_SAMPLES;
    if (fclose(stream) || !valid)
        return false;
    *duration_ms = samples / 16;
    return true;
}

/* Повтор использует существующее вложение только при полном совпадении байтов. */
static MessageArchiveResult_t MatchVoice(const char *path, const uint8_t *wav, size_t size)
{
    struct stat status;
    if (stat(path, &status))
        return errno == ENOENT ? MESSAGE_ARCHIVE_NOT_FOUND : MESSAGE_ARCHIVE_IO;
    if (!S_ISREG(status.st_mode) || status.st_size < 0 || (uintmax_t)status.st_size != size)
        return MESSAGE_ARCHIVE_INVALID;
    FILE *file = fopen(path, "rb");
    if (!file)
        return MESSAGE_ARCHIVE_IO;
    uint8_t buffer[COMPARE_BYTES]; // Байты текущего участка WAV
    bool exact = true;
    for (size_t offset = 0; offset < size;) {
        size_t count = size - offset;
        if (count > sizeof(buffer))
            count = sizeof(buffer);
        if (fread(buffer, 1, count, file) != count || memcmp(buffer, wav + offset, count)) {
            exact = false;
            break;
        }
        offset += count;
    }
    if (exact)
        exact = fgetc(file) == EOF;
    bool error = ferror(file) != 0;
    if (fclose(file) || error)
        return MESSAGE_ARCHIVE_IO;
    return exact ? MESSAGE_ARCHIVE_OK : MESSAGE_ARCHIVE_INVALID;
}

/* Каждый временный файл принадлежит текущему вызову только после успешного O_EXCL. */
static int CreateVoiceTemp(const char *path, char temporary[STORAGE_PATH_BYTES])
{
    int bytes = snprintf(temporary, STORAGE_PATH_BYTES, "%s.part00", path);
    if (bytes <= 0 || bytes >= STORAGE_PATH_BYTES)
        return -1;
    for (unsigned slot = 0; slot < STORAGE_TEMP_SLOTS; ++slot) {
        temporary[bytes - 2] = '0' + slot / 10;
        temporary[bytes - 1] = '0' + slot % 10;
        int fd = open(temporary, O_WRONLY | O_CREAT | O_EXCL, 0666);
        if (fd >= 0 || errno != EEXIST)
            return fd;
    }

    /* Единственный владелец microSD повторно использует черновик после исчерпания имен. */
    temporary[bytes - 2] = temporary[bytes - 1] = '0';
    struct stat status;
    if (stat(temporary, &status) || !S_ISREG(status.st_mode) || unlink(temporary))
        return -1;
    return open(temporary, O_WRONLY | O_CREAT | O_EXCL, 0666);
}

static bool WriteVoiceTemp(int fd, const uint8_t *wav, size_t size)
{
    size_t written = 0;
    while (written < size) {
        ssize_t result = write(fd, wav + written, size - written);
        if (result < 0 && errno == EINTR)
            continue;
        if (result <= 0)
            break;
        written += (size_t)result;
    }
    bool flushed = written == size && fsync(fd) == 0;
    return close(fd) == 0 && flushed;
}

static MessageArchiveResult_t SaveVoice(const char *path, const uint8_t *wav, size_t size)
{
    MessageArchiveResult_t existing = MatchVoice(path, wav, size);
    if (existing != MESSAGE_ARCHIVE_NOT_FOUND)
        return existing;
    char temporary[STORAGE_PATH_BYTES]; // Путь текущего временного файла по позиции символа
    int fd = CreateVoiceTemp(path, temporary);
    if (fd < 0)
        return MESSAGE_ARCHIVE_IO;
    if (WriteVoiceTemp(fd, wav, size)) {
        existing = MatchVoice(path, wav, size);
        if (existing == MESSAGE_ARCHIVE_NOT_FOUND && !rename(temporary, path))
            return MESSAGE_ARCHIVE_OK;
    } else {
        existing = MESSAGE_ARCHIVE_IO;
    }
    unlink(temporary);
    return existing == MESSAGE_ARCHIVE_NOT_FOUND ? MESSAGE_ARCHIVE_IO : existing;
}

/* ID опубликованного сообщения связывает прежнее вложение с теми же метаданными. */
static bool SameMessage(const Message_t *old, const Message_t *entry)
{
    return !strcmp(old->sender_id, entry->sender_id) && !strcmp(old->audio_id, entry->audio_id) &&
        !strcmp(old->text, entry->text) && old->type == entry->type && old->created_at == entry->created_at &&
        old->duration_ms == entry->duration_ms;
}

MessageArchiveResult_t MessageStorage_Save(const char *directory, const Message_t *entry,
    const void *wav, size_t size)
{
    if (!directory || !*directory || !Messages_Validate(entry))
        return MESSAGE_ARCHIVE_INVALID;
    bool has_audio = entry->audio_id[0] != 0;
    Message_t accepted = *entry;
    if (has_audio) {
        uint32_t duration_ms;
        if (!VoiceHeader(wav, size, &duration_ms) || (entry->duration_ms && entry->duration_ms != duration_ms))
            return MESSAGE_ARCHIVE_INVALID;
        accepted.duration_ms = duration_ms;
    } else if (wav || size || entry->duration_ms) {
        return MESSAGE_ARCHIVE_INVALID;
    }

    MessageArchiveEntry_t previous;
    MessageArchiveResult_t known = MessageArchive_Get(directory, accepted.id, &previous);
    if (known == MESSAGE_ARCHIVE_DELETED)
        return MESSAGE_ARCHIVE_DUPLICATE;
    if (known == MESSAGE_ARCHIVE_OK && !SameMessage(&previous.message, &accepted))
        return MESSAGE_ARCHIVE_INVALID;
    if (known != MESSAGE_ARCHIVE_OK && known != MESSAGE_ARCHIVE_NOT_FOUND && known != MESSAGE_ARCHIVE_INVALID)
        return known;
    if (has_audio) {
        char path[STORAGE_PATH_BYTES]; // Путь опубликованного звука по позиции символа
        if (!Messages_AudioPath(path, sizeof(path), directory, accepted.audio_id))
            return MESSAGE_ARCHIVE_INVALID;
        if (mkdir(directory, 0777) && errno != EEXIST)
            return MESSAGE_ARCHIVE_IO;
        MessageArchiveResult_t saved = SaveVoice(path, wav, size);
        if (saved != MESSAGE_ARCHIVE_OK)
            return saved;
    }

    /* Готовое вложение сохраняется при сбое метаданных для следующей попытки. */
    return known == MESSAGE_ARCHIVE_OK ? MESSAGE_ARCHIVE_DUPLICATE : MessageArchive_Save(directory, &accepted);
}
