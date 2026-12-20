#define _POSIX_C_SOURCE 200809L

#include "app/message_archive.h"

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

static void WriteBroken(const char *directory, const char *name)
{
    char path[256]; // Путь созданного тестового файла по позиции символа
    Path(path, directory, name);
    FILE *file = fopen(path, "wb");
    assert(file && fputc('x', file) == 'x' && !fclose(file));
}

static void Remove(const char *directory, const char *name)
{
    char path[256]; // Путь удаляемого тестового файла по позиции символа
    Path(path, directory, name);
    assert(!unlink(path));
}

int main(void)
{
    char scratch[] = "/tmp/petbox-message-archive-XXXXXX";
    assert(mkdtemp(scratch));
    char directory[256], temporary[256]; // Пути тестового архива по позиции символа
    Path(directory, scratch, "MESSAGES");
    Path(temporary, directory, ".message.tmp");
    Message_t first = {.id = "Ab", .sender_id = "one", .audio_id = "audio-one", .text = "Привет",
        .type = SPEECH_MESSAGE_MESSAGE, .created_at = 1796280000, .duration_ms = 80};
    Message_t second = {.id = "ab", .sender_id = "two", .audio_id = "ab", .text = "Пожелание",
        .type = SPEECH_MESSAGE_WISH, .duration_ms = 10};
    Message_t third = {.id = "3", .sender_id = "one", .text = "Третье", .type = SPEECH_MESSAGE_MESSAGE};
    MessageArchiveEntry_t page[2]; // Записи выбранной страницы от новых к старым
    size_t count = 1;
    assert(MessageArchive_ReadPage(directory, 0, page, 2, &count) == MESSAGE_ARCHIVE_OK && count == 0);
    assert(MessageArchive_Get(directory, first.id, &page[0]) == MESSAGE_ARCHIVE_NOT_FOUND);
    assert(MessageArchive_Save(directory, &first) == MESSAGE_ARCHIVE_OK);
    assert(MessageArchive_Save(directory, &first) == MESSAGE_ARCHIVE_DUPLICATE);
    assert(MessageArchive_Save(directory, &second) == MESSAGE_ARCHIVE_OK);

    /* Ошибка временного файла не публикует запись; повтор сохраняет ее один раз. */
    assert(!mkdir(temporary, 0777));
    assert(MessageArchive_Save(directory, &third) == MESSAGE_ARCHIVE_IO);
    assert(MessageArchive_Get(directory, third.id, &page[0]) == MESSAGE_ARCHIVE_NOT_FOUND);
    assert(!rmdir(temporary));
    WriteBroken(directory, ".message.tmp");
    WriteBroken(directory, ".heard.tmp");
    assert(MessageArchive_Save(directory, &third) == MESSAGE_ARCHIVE_OK);

    /* Список собирается из каталога, курсор не меняется при новых записях. */
    assert(MessageArchive_ReadPage(directory, 0, page, 2, &count) == MESSAGE_ARCHIVE_OK && count == 2);
    assert(page[0].sequence == 3 && !strcmp(page[0].message.id, third.id));
    assert(page[1].sequence == 2 && !strcmp(page[1].message.id, second.id));
    assert(MessageArchive_ReadPage(directory, page[1].sequence, page, 2, &count) == MESSAGE_ARCHIVE_OK && count == 1);
    assert(page[0].sequence == 1 && !strcmp(page[0].message.id, first.id));
    assert(!strcmp(page[0].message.audio_id, first.audio_id) && !strcmp(page[0].message.text, first.text));
    assert(page[0].message.created_at == first.created_at && page[0].message.duration_ms == first.duration_ms);
    assert(!page[0].message.heard);

    /* Поврежденная отметка оставляет запись непрослушанной и восстанавливается. */
    WriteBroken(directory, "0000000000000001-4162.heard");
    assert(MessageArchive_Get(directory, first.id, &page[0]) == MESSAGE_ARCHIVE_OK && !page[0].message.heard);
    assert(MessageArchive_MarkHeard(directory, first.id) == MESSAGE_ARCHIVE_OK);
    assert(MessageArchive_MarkHeard(directory, first.id) == MESSAGE_ARCHIVE_OK);
    assert(MessageArchive_Get(directory, first.id, &page[0]) == MESSAGE_ARCHIVE_OK && page[0].message.heard);
    assert(MessageArchive_Get(directory, second.id, &page[0]) == MESSAGE_ARCHIVE_OK && !page[0].message.heard);
    assert(MessageArchive_ReadUnheardAfter(directory, 0, page, 1, &count) == MESSAGE_ARCHIVE_OK && count == 1);
    assert(page[0].sequence == 2 && !strcmp(page[0].message.id, second.id));
    assert(MessageArchive_ReadUnheardAfter(directory, page[0].sequence, page, 2, &count) == MESSAGE_ARCHIVE_OK && count == 1);
    assert(page[0].sequence == 3 && !strcmp(page[0].message.id, third.id));

    /* До повторной доставки поврежденная запись отсутствует на странице. */
    WriteBroken(directory, "0000000000000003-33.msg");
    assert(MessageArchive_Get(directory, third.id, &page[0]) == MESSAGE_ARCHIVE_INVALID);
    assert(MessageArchive_ReadPage(directory, 0, page, 2, &count) == MESSAGE_ARCHIVE_OK && count == 2);
    assert(page[0].sequence == 2 && page[1].sequence == 1 && page[1].message.heard);
    assert(MessageArchive_ReadUnheardAfter(directory, 0, page, 2, &count) == MESSAGE_ARCHIVE_OK && count == 1);
    assert(page[0].sequence == 2);

    WriteBroken(directory, "Ab.WAV");
    char legacy[256]; // Путь найденной записи по позиции символа
    assert(MessageArchive_LegacyAudioPath(legacy, sizeof(legacy), directory, "Ab"));
    assert(!MessageArchive_LegacyAudioPath(legacy, sizeof(legacy), directory, "ab"));

    /* После незавершенного удаления чтение и повторное удаление доступны. */
    WriteBroken(directory, "0000000000000002-6162.del");
    assert(MessageArchive_Get(directory, second.id, &page[0]) == MESSAGE_ARCHIVE_OK && page[0].sequence == 2);
    assert(MessageArchive_ReadUnheardAfter(directory, 0, page, 2, &count) == MESSAGE_ARCHIVE_OK && count == 1);
    assert(page[0].sequence == 2);

    /* Удаление сохраняет номер и подавляет повторную доставку записи. */
    assert(MessageArchive_Delete(directory, second.id) == MESSAGE_ARCHIVE_OK);
    assert(MessageArchive_LegacyAudioPath(legacy, sizeof(legacy), directory, "Ab"));
    Remove(directory, "Ab.WAV");
    assert(MessageArchive_Get(directory, second.id, &page[0]) == MESSAGE_ARCHIVE_DELETED);
    assert(MessageArchive_Save(directory, &second) == MESSAGE_ARCHIVE_DUPLICATE);
    assert(MessageArchive_ReadPage(directory, 0, page, 2, &count) == MESSAGE_ARCHIVE_OK && count == 1);
    Message_t fourth = third;
    strcpy(fourth.id, "4");
    assert(MessageArchive_Save(directory, &fourth) == MESSAGE_ARCHIVE_OK);
    assert(MessageArchive_Get(directory, fourth.id, &page[0]) == MESSAGE_ARCHIVE_OK && page[0].sequence == 4);
    assert(MessageArchive_Delete(directory, fourth.id) == MESSAGE_ARCHIVE_OK);

    /* Полная пачка новых поврежденных файлов оставляет доступной старую запись. */
    for (unsigned index = 0; index < 12; ++index) {
        char broken[32]; // Имя файла с номером приема по позиции символа
        snprintf(broken, sizeof(broken), "%016x-31.msg", index + 10);
        WriteBroken(directory, broken);
    }
    assert(MessageArchive_ReadPage(directory, 0, page, 2, &count) == MESSAGE_ARCHIVE_OK && count == 1);
    assert(page[0].sequence == 1 && page[0].message.heard);
    assert(MessageArchive_ReadPage(directory, 1, page, 2, &count) == MESSAGE_ARCHIVE_OK && count == 0);
    for (unsigned index = 0; index < 12; ++index) {
        char broken[32]; // Имя файла с номером приема по позиции символа
        snprintf(broken, sizeof(broken), "%016x-31.msg", index + 10);
        Remove(directory, broken);
    }

    /* Старое исходящее поступает после нового входящего, равное время разбирает номер приема. */
    Message_t sent = first;
    strcpy(sent.id, "5");
    sent.outgoing = true;
    sent.created_at--;
    Message_t tie = sent;
    strcpy(tie.id, "6");
    assert(MessageArchive_Save(directory, &sent) == MESSAGE_ARCHIVE_OK);
    assert(MessageArchive_Save(directory, &tie) == MESSAGE_ARCHIVE_OK);
    assert(MessageArchive_Save(directory, &sent) == MESSAGE_ARCHIVE_DUPLICATE);
    assert(MessageArchive_ReadUnheardAfter(directory, 0, page, 2, &count) == MESSAGE_ARCHIVE_OK && count == 0);
    assert(MessageArchive_ReadChronological(directory, (MessageArchiveCursor_t){0}, page, 2, &count) ==
        MESSAGE_ARCHIVE_OK && count == 2);
    assert(page[0].sequence == 1 && !page[0].message.outgoing && page[0].message.heard);
    assert(page[1].sequence == 6 && page[1].message.outgoing && page[1].message.heard);
    MessageArchiveCursor_t before = {page[1].message.created_at, page[1].sequence};
    assert(MessageArchive_Delete(directory, tie.id) == MESSAGE_ARCHIVE_OK);
    assert(MessageArchive_ReadChronological(directory, before, page, 2, &count) == MESSAGE_ARCHIVE_OK && count == 1);
    assert(page[0].sequence == 5 && page[0].message.outgoing && page[0].message.heard);
    assert(MessageArchive_Save(directory, &tie) == MESSAGE_ARCHIVE_DUPLICATE);
    assert(MessageArchive_Delete(directory, sent.id) == MESSAGE_ARCHIVE_OK);
    Remove(directory, "0000000000000005-35.del");
    Remove(directory, "0000000000000006-36.del");

    Remove(directory, "0000000000000003-33.msg");
    Remove(directory, "0000000000000002-6162.del");
    Remove(directory, "0000000000000004-34.del");
    Remove(directory, "0000000000000001-4162.heard");
    Remove(directory, "0000000000000001-4162.msg");
    assert(!rmdir(directory) && !rmdir(scratch));
    puts("Message archive OK");
    return 0;
}
