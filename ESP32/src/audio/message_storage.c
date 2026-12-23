#define _POSIX_C_SOURCE 200809L

#include "message_storage.h"

#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "wav.h"

enum {
    STORAGE_PATH_BYTES = 256,   // Путь с завершающим нулем, байты
    STORAGE_TEMP_SLOTS = 32,    // Число имен для незавершенных записей
    COMPARE_BYTES = 256,        // Буфер сверки сохраненного WAV, байты
    WAVEFORM_SAMPLE_LIMIT = 512, // Предел чтения прежнего WAV на корзину, отсчеты
    WAVEFORM_RECORD_BYTES = 12 + MESSAGE_WAVEFORM_BARS // Размер производной записи, байты
};

/* Штатный анализатор проверяет PCM. Длина RIFF также охватывает весь файл. */
static bool VoiceHeader(const uint8_t *wav, size_t size, uint32_t *samples, size_t *pcm_offset)
{
    if (!wav || size < WAV_HEADER_BYTES || size > MESSAGE_STORAGE_MAX_WAV_BYTES)
        return false;
    uint32_t chunk = wav[4] | (uint32_t)wav[5] << 8 | (uint32_t)wav[6] << 16 | (uint32_t)wav[7] << 24;
    if (chunk != size - 8)
        return false;
    FILE *stream = fmemopen((void *)wav, size, "rb");
    if (!stream)
        return false;
    bool valid = Wav_Open(stream, samples) && *samples <= MESSAGE_STORAGE_MAX_SAMPLES;
    long offset = ftell(stream);
    if (fclose(stream) || !valid || offset < 0 || (size_t)offset > size ||
            *samples * 2 > size - (size_t)offset)
        return false;
    *pcm_offset = offset;
    return true;
}

/* Пик учитывает отрицательную половину PCM16 вплоть до -32768. */
static uint16_t Peak(const uint8_t *pcm, uint32_t samples)
{
    uint16_t peak = 0;
    for (uint32_t index = 0; index < samples; ++index) {
        uint16_t sample = pcm[2 * index] | ((uint16_t)pcm[2 * index + 1] << 8);
        uint16_t magnitude = sample > INT16_MAX ? 0u - sample : sample;
        if (magnitude > peak)
            peak = magnitude;
    }
    return peak;
}

static void Normalize(const uint16_t peaks[MESSAGE_WAVEFORM_BARS], uint8_t waveform[MESSAGE_WAVEFORM_BARS])
{
    uint16_t maximum = 0;
    for (unsigned index = 0; index < MESSAGE_WAVEFORM_BARS; ++index)
        if (peaks[index] > maximum)
            maximum = peaks[index];
    for (unsigned index = 0; index < MESSAGE_WAVEFORM_BARS; ++index) {
        unsigned value = maximum ? ((unsigned)peaks[index] * UINT8_MAX + maximum / 2) / maximum : 0;
        waveform[index] = !value && peaks[index] ? 1 : value;
    }
}

/* Равные интервалы времени охватывают все отсчеты, включая остаток последней корзины. */
static void Waveform(const uint8_t *pcm, uint32_t samples, uint8_t waveform[MESSAGE_WAVEFORM_BARS])
{
    uint16_t peaks[MESSAGE_WAVEFORM_BARS]; // Максимум по индексу временной корзины
    for (unsigned index = 0; index < MESSAGE_WAVEFORM_BARS; ++index) {
        uint32_t begin = samples * index / MESSAGE_WAVEFORM_BARS;
        uint32_t end = samples * (index + 1) / MESSAGE_WAVEFORM_BARS;
        peaks[index] = Peak(pcm + 2 * begin, end - begin);
    }
    Normalize(peaks, waveform);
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
    /* Единственный владелец архива сохраняет свободное имя до публикации. */
    if (WriteVoiceTemp(fd, wav, size) && !rename(temporary, path))
        return MESSAGE_ARCHIVE_OK;
    unlink(temporary);
    return MESSAGE_ARCHIVE_IO;
}

/* Производный файл использует тот же посимвольный ключ аудио на FAT. */
static bool WaveformPath(char path[STORAGE_PATH_BYTES], const char *directory, const char *id)
{
    if (!Messages_AudioPath(path, STORAGE_PATH_BYTES, directory, id))
        return false;
    size_t length = strlen(path);
    if (length + sizeof(".wave") > STORAGE_PATH_BYTES)
        return false;
    memcpy(path + length, ".wave", sizeof(".wave"));
    return true;
}

/* Короткий производный формат имеет собственную сигнатуру, размер WAV и контрольную сумму. */
static uint32_t WaveformChecksum(const uint8_t *record)
{
    uint32_t hash = UINT32_C(2166136261);
    for (unsigned index = 0; index < WAVEFORM_RECORD_BYTES - 4; ++index)
        hash = (hash ^ record[index]) * UINT32_C(16777619);
    return hash;
}

static bool LoadWaveform(const char *path, uint32_t wav_size, uint8_t waveform[MESSAGE_WAVEFORM_BARS])
{
    uint8_t record[WAVEFORM_RECORD_BYTES]; // Производная запись по позиции байта
    FILE *file = fopen(path, "rb");
    if (!file)
        return false;
    bool valid = fread(record, 1, sizeof(record), file) == sizeof(record) && fgetc(file) == EOF && !ferror(file);
    if (fclose(file) || !valid || memcmp(record, "PBW1", 4))
        return false;
    uint32_t size = 0, hash = 0;
    for (unsigned index = 0; index < 4; ++index) {
        size |= (uint32_t)record[4 + index] << (8 * index);
        hash |= (uint32_t)record[WAVEFORM_RECORD_BYTES - 4 + index] << (8 * index);
    }
    if (size != wav_size || hash != WaveformChecksum(record))
        return false;
    memcpy(waveform, record + 8, MESSAGE_WAVEFORM_BARS);
    return true;
}

static void SaveWaveform(const char *path, uint32_t wav_size, const uint8_t waveform[MESSAGE_WAVEFORM_BARS])
{
    uint8_t record[WAVEFORM_RECORD_BYTES] = {'P', 'B', 'W', '1'}; // Производная запись по позиции байта
    for (unsigned index = 0; index < 4; ++index)
        record[4 + index] = wav_size >> (8 * index);
    memcpy(record + 8, waveform, MESSAGE_WAVEFORM_BARS);
    uint32_t hash = WaveformChecksum(record);
    for (unsigned index = 0; index < 4; ++index)
        record[WAVEFORM_RECORD_BYTES - 4 + index] = hash >> (8 * index);

    // Испорченный производный файл допускает удаление. Ошибка кэша не отменяет архивную запись.
    MessageArchiveResult_t previous = MatchVoice(path, record, sizeof(record));
    if (previous == MESSAGE_ARCHIVE_INVALID && !unlink(path))
        previous = MESSAGE_ARCHIVE_NOT_FOUND;
    if (previous == MESSAGE_ARCHIVE_NOT_FOUND)
        SaveVoice(path, record, sizeof(record));
}

/* Для прежнего WAV короткий участок середины каждой корзины ограничивает чтение с карты. */
static bool SampleWaveform(FILE *file, uint32_t samples, long offset, uint8_t waveform[MESSAGE_WAVEFORM_BARS])
{
    uint16_t peaks[MESSAGE_WAVEFORM_BARS] = {0}; // Пики по индексу корзины
    uint8_t pcm[2 * WAVEFORM_SAMPLE_LIMIT]; // Отсчеты выбранного участка PCM16, байты little endian
    uint32_t position = 0;
    for (unsigned index = 0; index < MESSAGE_WAVEFORM_BARS; ++index) {
        uint32_t begin = samples * index / MESSAGE_WAVEFORM_BARS;
        uint32_t end = samples * (index + 1) / MESSAGE_WAVEFORM_BARS;
        uint32_t count = end - begin;
        if (count > WAVEFORM_SAMPLE_LIMIT) {
            begin += (count - WAVEFORM_SAMPLE_LIMIT) / 2;
            count = WAVEFORM_SAMPLE_LIMIT;
        }
        if (!count)
            continue;
        if ((begin != position && fseek(file, offset + 2 * begin, SEEK_SET)) || fread(pcm, 2, count, file) != count)
            return false;
        position = begin + count;
        peaks[index] = Peak(pcm, count);
    }
    Normalize(peaks, waveform);
    return true;
}

void MessageStorage_Waveform(const char *directory, MessageArchiveEntry_t *entry)
{
    entry->waveform_ready = false;
    memset(entry->waveform, 0, sizeof(entry->waveform));
    const char *id = entry->message.audio_id;
    char wav_path[STORAGE_PATH_BYTES], cache_path[STORAGE_PATH_BYTES]; // Пути по позиции символа
    if (!id[0] || !Messages_AudioPath(wav_path, sizeof(wav_path), directory, id) ||
            !WaveformPath(cache_path, directory, id))
        return;
    struct stat status;
    if (stat(wav_path, &status) &&
            (!MessageArchive_LegacyAudioPath(wav_path, sizeof(wav_path), directory, id) || stat(wav_path, &status)))
        return;
    if (!S_ISREG(status.st_mode) || status.st_size < WAV_HEADER_BYTES || status.st_size > MESSAGE_STORAGE_MAX_WAV_BYTES)
        return;

    // Даже готовая волна относится к существующему WAV с исправным заголовком PCM.
    FILE *file = fopen(wav_path, "rb");
    if (!file)
        return;
    uint32_t samples;
    bool valid = Wav_Open(file, &samples) && samples <= MESSAGE_STORAGE_MAX_SAMPLES;
    long offset = ftell(file);
    bool cached = valid && offset >= 0 && LoadWaveform(cache_path, status.st_size, entry->waveform);
    if (!cached)
        valid = valid && offset >= 0 && SampleWaveform(file, samples, offset, entry->waveform);
    if (fclose(file) || !valid) {
        memset(entry->waveform, 0, sizeof(entry->waveform));
        return;
    }
    if (!cached)
        SaveWaveform(cache_path, status.st_size, entry->waveform);
    entry->waveform_ready = true;
}

MessageArchiveResult_t MessageStorage_Delete(const char *directory, const char *id)
{
    MessageArchiveResult_t result = MessageArchive_Delete(directory, id);
    char path[STORAGE_PATH_BYTES]; // Имя производного файла по позиции символа
    if ((result == MESSAGE_ARCHIVE_OK || result == MESSAGE_ARCHIVE_DELETED) && WaveformPath(path, directory, id))
        unlink(path);
    return result;
}

/* Расширения принадлежат архиву, вложениям и очереди сообщений. */
static bool HistoryFile(const char *name)
{
    static const char *const extensions[] = {".msg", ".del", ".heard", ".wav", ".wave", ".tmp", ".route", ".sent", ".receipt"};
    const char *extension = strrchr(name, '.');
    if (!extension)
        return false;
    if (!strcasecmp(extension, ".part") ||
        (strlen(extension) == 7 && !strncasecmp(extension, ".part", 5) &&
            extension[5] >= '0' && extension[5] <= '9' && extension[6] >= '0' && extension[6] <= '9'))
        return true;
    for (unsigned index = 0; index < sizeof(extensions) / sizeof(*extensions); ++index)
        if (!strcasecmp(extension, extensions[index]))
            return true;
    return false;
}

/* После каждого удаления каталог открывается заново: FAT может менять позиции записей. */
static bool ClearHistoryDirectory(const char *directory)
{
    for (;;) {
        DIR *listing = opendir(directory);
        if (!listing)
            return errno == ENOENT;
        char path[STORAGE_PATH_BYTES] = ""; // Путь найденной записи по позиции символа
        bool valid = true;
        struct dirent *entry;
        errno = 0;
        while ((entry = readdir(listing))) {
            if (!HistoryFile(entry->d_name))
                continue;
            int length = snprintf(path, sizeof(path), "%s/%s", directory, entry->d_name);
            valid = length > 0 && (size_t)length < sizeof(path);
            break;
        }
        bool failed = errno != 0;
        if (closedir(listing) || failed)
            return false;
        if (!valid)
            return false;
        if (!path[0])
            return true;
        if (unlink(path) && errno != ENOENT)
            return false;
    }
}

bool MessageStorage_ClearHistory(const char *directory)
{
    if (!directory || !*directory)
        return false;
    char outbox[STORAGE_PATH_BYTES]; // Путь исходящей очереди по позиции символа
    int length = snprintf(outbox, sizeof(outbox), "%s/OUTBOX", directory);
    if (length <= 0 || (size_t)length >= sizeof(outbox))
        return false;
    struct stat status;
#ifdef ESP_PLATFORM
    int found = stat(outbox, &status);
#else
    int found = lstat(outbox, &status);
#endif
    if (!found) {
        if (!S_ISDIR(status.st_mode) || !ClearHistoryDirectory(outbox))
            return false;
    } else if (errno != ENOENT)
        return false;
    return ClearHistoryDirectory(directory);
}

/* ID опубликованного сообщения связывает прежнее вложение с теми же метаданными. */
static bool SameMessage(const Message_t *old, const Message_t *entry)
{
    return !strcmp(old->sender_id, entry->sender_id) && !strcmp(old->audio_id, entry->audio_id) &&
        !strcmp(old->text, entry->text) && old->type == entry->type && old->created_at == entry->created_at &&
        old->duration_ms == entry->duration_ms && old->outgoing == entry->outgoing;
}

typedef struct {
    const void *wav; // Данные входящего WAV
    size_t size;    // Размер WAV, байты
    uint8_t waveform[MESSAGE_WAVEFORM_BARS]; // Пики по временному интервалу
    bool waveform_ready; // Волна рассчитана для истории
} MessageAttachment_t;

/* Повтор может восстановить вложение, если метаданные уже сохранены. */
static MessageArchiveResult_t SaveAttachment(const char *directory, const Message_t *entry,
    const Message_t *previous, const void *context)
{
    if (previous && !SameMessage(previous, entry))
        return MESSAGE_ARCHIVE_INVALID;
    if (!entry->audio_id[0])
        return MESSAGE_ARCHIVE_OK;
    char path[STORAGE_PATH_BYTES]; // Путь опубликованного WAV по позиции символа
    if (!Messages_AudioPath(path, sizeof(path), directory, entry->audio_id))
        return MESSAGE_ARCHIVE_INVALID;
    const MessageAttachment_t *attachment = context;
    MessageArchiveResult_t result = SaveVoice(path, attachment->wav, attachment->size);
    if (result == MESSAGE_ARCHIVE_OK && attachment->waveform_ready && WaveformPath(path, directory, entry->audio_id))
        SaveWaveform(path, attachment->size, attachment->waveform);
    return result;
}

static MessageArchiveResult_t SaveMessage(const char *directory, const Message_t *entry,
    const void *wav, size_t size, bool archive)
{
    if (!directory || !*directory || !Messages_Validate(entry))
        return MESSAGE_ARCHIVE_INVALID;
    bool has_audio = entry->audio_id[0] != 0;
    Message_t accepted = *entry;
    MessageAttachment_t attachment = {.wav = wav, .size = size};
    if (has_audio) {
        uint32_t samples;
        size_t pcm_offset;
        if (!VoiceHeader(wav, size, &samples, &pcm_offset) ||
                (entry->duration_ms && entry->duration_ms != samples / 16))
            return MESSAGE_ARCHIVE_INVALID;
        accepted.duration_ms = samples / 16;
        if (archive) {
            Waveform((const uint8_t *)wav + pcm_offset, samples, attachment.waveform);
            attachment.waveform_ready = true;
        }
    } else if (wav || size || entry->duration_ms) {
        return MESSAGE_ARCHIVE_INVALID;
    }

    return MessageArchive_SaveAttached(directory, &accepted, SaveAttachment, &attachment);
}

MessageArchiveResult_t MessageStorage_Save(const char *directory, const Message_t *entry,
    const void *wav, size_t size)
{
    return SaveMessage(directory, entry, wav, size, false);
}

MessageArchiveResult_t MessageStorage_SaveArchived(const char *directory, const Message_t *entry,
    const void *wav, size_t size)
{
    return SaveMessage(directory, entry, wav, size, true);
}
