#define _POSIX_C_SOURCE 200809L

#include "audio/message_storage.h"
#include "audio/wav.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void Path(char result[256], const char *directory, const char *name)
{
    int bytes = snprintf(result, 256, "%s/%s", directory, name);
    assert(bytes > 0 && bytes < 256);
}

static void Write(const char *directory, const char *name, const void *bytes, size_t size)
{
    char path[256]; // Путь тестового файла по позиции символа
    Path(path, directory, name);
    FILE *file = fopen(path, "wb");
    assert(file && fwrite(bytes, 1, size, file) == size && !fclose(file));
}

static void AssertFile(const char *directory, const char *name, const void *bytes, size_t size)
{
    char path[256]; // Путь тестового файла по позиции символа
    Path(path, directory, name);
    uint8_t actual[512]; // Содержимое тестового файла по позиции байта
    assert(size <= sizeof(actual));
    FILE *file = fopen(path, "rb");
    assert(file && fread(actual, 1, sizeof(actual), file) == size && !ferror(file) && !fclose(file));
    assert(!memcmp(actual, bytes, size));
}

static void Remove(const char *directory, const char *name)
{
    char path[256]; // Путь удаляемого тестового файла по позиции символа
    Path(path, directory, name);
    assert(!unlink(path));
}

/* Две амплитуды, тишина и крайний отсчет проходят через новое и прежнее вложение. */
static void Waveforms(const char *directory)
{
    enum { SAMPLES_PER_BAR = 600, SAMPLES = SAMPLES_PER_BAR * MESSAGE_WAVEFORM_BARS };
    uint8_t wav[WAV_HEADER_BYTES + SAMPLES * 2] = {0}; // PCM16 моно по позиции байта
    assert(Wav_MakeHeader(wav, SAMPLES));
    for (unsigned index = 0; index < SAMPLES; ++index) {
        unsigned bar = index / SAMPLES_PER_BAR;
        int16_t amplitude = bar < 8 ? 8192 : bar < 24 ? INT16_MIN : 0;
        wav[WAV_HEADER_BYTES + index * 2] = (uint16_t)amplitude;
        wav[WAV_HEADER_BYTES + index * 2 + 1] = (uint16_t)amplitude >> 8;
    }
    Message_t current = {.id = "N", .sender_id = "sender", .audio_id = "N",
        .type = SPEECH_MESSAGE_MESSAGE};
    assert(MessageStorage_SaveArchived(directory, &current, wav, sizeof(wav)) == MESSAGE_ARCHIVE_OK);
    MessageArchiveEntry_t actual;
    assert(MessageArchive_Get(directory, current.id, &actual) == MESSAGE_ARCHIVE_OK);
    MessageStorage_Waveform(directory, &actual);
    assert(actual.waveform_ready);
    for (unsigned index = 0; index < MESSAGE_WAVEFORM_BARS; ++index)
        assert(actual.waveform[index] == (index < 8 ? 64 : index < 24 ? 255 : 0));

    Message_t legacy = current;
    strcpy(legacy.id, "L");
    strcpy(legacy.audio_id, "L");
    assert(MessageArchive_Save(directory, &legacy) == MESSAGE_ARCHIVE_OK);
    Write(directory, "L.WAV", wav, sizeof(wav));
    MessageArchiveEntry_t old;
    assert(MessageArchive_Get(directory, legacy.id, &old) == MESSAGE_ARCHIVE_OK);
    MessageStorage_Waveform(directory, &old);
    assert(old.waveform_ready && !memcmp(old.waveform, actual.waveform, sizeof(old.waveform)));
    Write(directory, "a-4c.WAV.wave", "broken", sizeof("broken"));
    MessageStorage_Waveform(directory, &old);
    assert(old.waveform_ready && !memcmp(old.waveform, actual.waveform, sizeof(old.waveform)));
    Remove(directory, "L.WAV");
    MessageStorage_Waveform(directory, &old);
    assert(!old.waveform_ready);
    assert(MessageStorage_Delete(directory, legacy.id) == MESSAGE_ARCHIVE_OK);
    assert(MessageStorage_Delete(directory, current.id) == MESSAGE_ARCHIVE_OK);
    char path[256]; // Путь удаленного производного файла по позиции символа
    Path(path, directory, "a-4e.WAV.wave");
    assert(access(path, F_OK) != 0);
    Path(path, directory, "a-4c.WAV.wave");
    assert(access(path, F_OK) != 0);
    Remove(directory, "0000000000000001-4e.del");
    Remove(directory, "0000000000000002-4c.del");

    // Полная тишина имеет готовый нулевой растр, испорченное вложение остается недоступным.
    memset(wav + WAV_HEADER_BYTES, 0, sizeof(wav) - WAV_HEADER_BYTES);
    assert(MessageStorage_SaveArchived(directory, &current, wav, sizeof(wav)) == MESSAGE_ARCHIVE_OK);
    assert(MessageArchive_Get(directory, current.id, &actual) == MESSAGE_ARCHIVE_OK);
    MessageStorage_Waveform(directory, &actual);
    assert(actual.waveform_ready);
    for (unsigned index = 0; index < MESSAGE_WAVEFORM_BARS; ++index)
        assert(!actual.waveform[index]);
    wav[0] = 'X';
    Write(directory, "a-4e.WAV", wav, sizeof(wav));
    MessageStorage_Waveform(directory, &actual);
    assert(!actual.waveform_ready);
    assert(MessageStorage_Delete(directory, current.id) == MESSAGE_ARCHIVE_OK);
    Remove(directory, "0000000000000001-4e.del");
}

int main(void)
{
    char scratch[] = "/tmp/petbox-message-storage-XXXXXX";
    assert(mkdtemp(scratch));
    char directory[256], blocked[256]; // Пути тестовых объектов по позиции символа
    Path(directory, scratch, "MESSAGES");
    Path(blocked, directory, ".message.tmp");
    assert(!mkdir(directory, 0777));
    uint8_t wav[WAV_HEADER_BYTES + 160 * 2] = {0}; // Заголовок и 10 мс PCM по позиции байта
    assert(Wav_MakeHeader(wav, 160));
    wav[WAV_HEADER_BYTES] = 3;
    Message_t entry = {.id = "A", .sender_id = "sender", .audio_id = "clip", .type = SPEECH_MESSAGE_WISH};
    MessageArchiveEntry_t actual;
    assert(MessageStorage_Save(directory, &entry, NULL, 0) == MESSAGE_ARCHIVE_INVALID);
    assert(MessageStorage_Save(directory, &entry, wav, sizeof(wav) - 1) == MESSAGE_ARCHIVE_INVALID);
    entry.duration_ms = 9;
    assert(MessageStorage_Save(directory, &entry, wav, sizeof(wav)) == MESSAGE_ARCHIVE_INVALID);
    entry.duration_ms = 0;
    wav[22] = 2;
    assert(MessageStorage_Save(directory, &entry, wav, sizeof(wav)) == MESSAGE_ARCHIVE_INVALID);
    wav[22] = 1;
    assert(MessageArchive_Get(directory, entry.id, &actual) == MESSAGE_ARCHIVE_NOT_FOUND);

    /* Старый временный файл сохраняется, а исправное вложение остается после сбоя метаданных. */
    const char stale[] = "stale";
    Write(directory, "a-636c6970.WAV.part00", stale, sizeof(stale));
    assert(!mkdir(blocked, 0777));
    assert(MessageStorage_Save(directory, &entry, wav, sizeof(wav)) == MESSAGE_ARCHIVE_IO);
    AssertFile(directory, "a-636c6970.WAV", wav, sizeof(wav));
    AssertFile(directory, "a-636c6970.WAV.part00", stale, sizeof(stale));
    assert(MessageArchive_Get(directory, entry.id, &actual) == MESSAGE_ARCHIVE_NOT_FOUND);
    assert(!rmdir(blocked));
    assert(MessageStorage_Save(directory, &entry, wav, sizeof(wav)) == MESSAGE_ARCHIVE_OK);
    assert(MessageArchive_Get(directory, entry.id, &actual) == MESSAGE_ARCHIVE_OK);
    assert(actual.message.duration_ms == 10 && !strcmp(actual.message.audio_id, "clip"));
    assert(MessageStorage_Save(directory, &entry, wav, sizeof(wav)) == MESSAGE_ARCHIVE_DUPLICATE);

    /* Дубликат с измененным звуком не трогает файл, а отсутствующий звук восстанавливается. */
    wav[WAV_HEADER_BYTES] = 4;
    assert(MessageStorage_Save(directory, &entry, wav, sizeof(wav)) == MESSAGE_ARCHIVE_INVALID);
    wav[WAV_HEADER_BYTES] = 3;
    AssertFile(directory, "a-636c6970.WAV", wav, sizeof(wav));
    Remove(directory, "a-636c6970.WAV");
    assert(MessageStorage_Save(directory, &entry, wav, sizeof(wav)) == MESSAGE_ARCHIVE_DUPLICATE);
    AssertFile(directory, "a-636c6970.WAV", wav, sizeof(wav));

    Message_t text = {.id = "B", .sender_id = "sender", .text = "Текст", .type = SPEECH_MESSAGE_MESSAGE};
    assert(MessageStorage_Save(directory, &text, wav, sizeof(wav)) == MESSAGE_ARCHIVE_INVALID);
    assert(MessageStorage_Save(directory, &text, NULL, 0) == MESSAGE_ARCHIVE_OK);
    assert(MessageStorage_Save(directory, &text, NULL, 0) == MESSAGE_ARCHIVE_DUPLICATE);
    strcpy(text.text, "Другой текст");
    assert(MessageStorage_Save(directory, &text, NULL, 0) == MESSAGE_ARCHIVE_INVALID);

    /* Повторная доставка исправляет оборванную запись на прежнем месте архива. */
    assert(MessageArchive_MarkHeard(directory, entry.id) == MESSAGE_ARCHIVE_OK);
    Write(directory, "0000000000000001-41.msg", stale, sizeof(stale));
    assert(MessageArchive_Get(directory, entry.id, &actual) == MESSAGE_ARCHIVE_INVALID);
    wav[WAV_HEADER_BYTES] = 4;
    assert(MessageStorage_Save(directory, &entry, wav, sizeof(wav)) == MESSAGE_ARCHIVE_INVALID);
    AssertFile(directory, "0000000000000001-41.msg", stale, sizeof(stale));
    wav[WAV_HEADER_BYTES] = 3;
    assert(!mkdir(blocked, 0777));
    assert(MessageStorage_Save(directory, &entry, wav, sizeof(wav)) == MESSAGE_ARCHIVE_IO);
    AssertFile(directory, "0000000000000001-41.msg", stale, sizeof(stale));
    assert(!rmdir(blocked));
    assert(MessageStorage_Save(directory, &entry, wav, sizeof(wav)) == MESSAGE_ARCHIVE_OK);
    assert(MessageArchive_Get(directory, entry.id, &actual) == MESSAGE_ARCHIVE_OK);
    assert(actual.sequence == 1 && actual.message.heard);
    assert(MessageStorage_Save(directory, &entry, wav, sizeof(wav)) == MESSAGE_ARCHIVE_DUPLICATE);
    assert(MessageArchive_Get(directory, text.id, &actual) == MESSAGE_ARCHIVE_OK && actual.sequence == 2);
    AssertFile(directory, "a-636c6970.WAV", wav, sizeof(wav));
    Remove(directory, "0000000000000001-41.heard");
    Remove(directory, "0000000000000002-42.msg");
    Remove(directory, "0000000000000001-41.msg");
    Message_t upper = {.id = "C", .sender_id = "sender", .audio_id = "Clip", .type = SPEECH_MESSAGE_MESSAGE};
    wav[WAV_HEADER_BYTES] = 4;
    assert(MessageStorage_Save(directory, &upper, wav, sizeof(wav)) == MESSAGE_ARCHIVE_OK);
    AssertFile(directory, "a-436c6970.WAV", wav, sizeof(wav));
    wav[WAV_HEADER_BYTES] = 3;
    AssertFile(directory, "a-636c6970.WAV", wav, sizeof(wav));
    Remove(directory, "0000000000000001-43.msg");
    Remove(directory, "a-436c6970.WAV");
    Remove(directory, "a-636c6970.WAV.part00");
    Remove(directory, "a-636c6970.WAV");

    /* Заполненные имена после перезапусков не блокируют повторную доставку. */
    char temporary[32]; // Имя черновика по позиции символа
    for (unsigned slot = 0; slot < 32; ++slot) {
        snprintf(temporary, sizeof(temporary), "a-636c6970.WAV.part%02u", slot);
        Write(directory, temporary, stale, sizeof(stale));
    }
    assert(MessageStorage_Save(directory, &entry, wav, sizeof(wav)) == MESSAGE_ARCHIVE_OK);
    AssertFile(directory, "a-636c6970.WAV", wav, sizeof(wav));
    assert(MessageStorage_Save(directory, &entry, wav, sizeof(wav)) == MESSAGE_ARCHIVE_DUPLICATE);
    for (unsigned slot = 1; slot < 32; ++slot) {
        snprintf(temporary, sizeof(temporary), "a-636c6970.WAV.part%02u", slot);
        AssertFile(directory, temporary, stale, sizeof(stale));
        Remove(directory, temporary);
    }
    Remove(directory, "a-636c6970.WAV");
    Remove(directory, "0000000000000001-41.msg");
    /* Исходящее голосовое использует общий архив и восстанавливает вложение при повторе. */
    Message_t sent = {.id = "D", .sender_id = "sender", .audio_id = "D",
        .type = SPEECH_MESSAGE_MESSAGE, .outgoing = true};
    assert(MessageStorage_SaveArchived(directory, &sent, wav, sizeof(wav)) == MESSAGE_ARCHIVE_OK);
    assert(MessageArchive_Get(directory, sent.id, &actual) == MESSAGE_ARCHIVE_OK);
    assert(actual.message.heard && actual.message.outgoing);
    AssertFile(directory, "a-44.WAV", wav, sizeof(wav));
    assert(MessageStorage_SaveArchived(directory, &sent, wav, sizeof(wav)) == MESSAGE_ARCHIVE_DUPLICATE);
    sent.outgoing = false;
    assert(MessageStorage_SaveArchived(directory, &sent, wav, sizeof(wav)) == MESSAGE_ARCHIVE_INVALID);
    sent.outgoing = true;
    assert(MessageStorage_Delete(directory, sent.id) == MESSAGE_ARCHIVE_OK);
    char path[256]; // Путь удаленного вложения по позиции символа
    Path(path, directory, "a-44.WAV");
    assert(access(path, F_OK) != 0);
    assert(MessageStorage_SaveArchived(directory, &sent, wav, sizeof(wav)) == MESSAGE_ARCHIVE_DUPLICATE);
    assert(access(path, F_OK) != 0);
    Path(path, directory, "a-44.WAV.wave");
    assert(access(path, F_OK) != 0);
    Remove(directory, "0000000000000001-44.del");
    Waveforms(directory);
    assert(!rmdir(directory) && !rmdir(scratch));
    puts("Message storage OK");
    return 0;
}
