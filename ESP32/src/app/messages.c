#include "messages.h"

#include <stdio.h>
#include <string.h>

const char *Messages_EventText(MessageEvent_t event)
{
    switch (event) {
    case MESSAGE_EVENT_HEART: return "Сердечко";
    case MESSAGE_EVENT_HUG: return "Обнимаю";
    case MESSAGE_EVENT_FLOWER: return "Цветок для тебя";
    case MESSAGE_EVENT_KISS: return "Целую 😘";
    default: return NULL;
    }
}

MessageEvent_t Messages_Event(const Message_t *entry)
{
    if (entry->type == SPEECH_MESSAGE_WISH && !entry->audio_id[0])
        for (MessageEvent_t event = MESSAGE_EVENT_HEART; event <= MESSAGE_EVENT_KISS; ++event)
            if (!strcmp(entry->text, Messages_EventText(event)))
                return event;
    return MESSAGE_EVENT_NONE;
}

/* Ограниченный алфавит не допускает разделителей пути в идентификаторах. */
bool Messages_ValidId(const char id[MESSAGE_ID_BYTES], bool empty_allowed)
{
    if (!id)
        return false;
    for (unsigned index = 0; index < MESSAGE_ID_BYTES; ++index) {
        char ch = id[index];
        if (!ch)
            return index != 0 || empty_allowed;
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                (ch >= '0' && ch <= '9') || ch == '_' || ch == '-'))
            return false;
    }
    return false;
}

bool Messages_AudioPath(char *path, size_t capacity, const char *directory, const char *id)
{
    if (!path || !capacity || !directory || !*directory || !id || !Messages_ValidId(id, false))
        return false;
    static const char digits[] = "0123456789abcdef";
    char name[2 * (MESSAGE_ID_BYTES - 1) + 1]; // Шестнадцатеричные байты имени по позиции
    size_t index = 0;
    for (; id[index]; ++index) {
        unsigned value = (unsigned char)id[index];
        name[2 * index] = digits[value >> 4];
        name[2 * index + 1] = digits[value & 15];
    }
    name[2 * index] = 0;
    const char *separator = directory[strlen(directory) - 1] == '/' ? "" : "/";
    int bytes = snprintf(path, capacity, "%s%sa-%s.WAV", directory, separator, name);
    return bytes > 0 && (size_t)bytes < capacity;
}

/* Позиция с единицы оставляет ноль для отсутствующего сообщения. */
static unsigned Find(const Messages_t *messages, const char *id)
{
    for (unsigned index = 0; index < messages->count; ++index) {
        if (!strcmp(messages->entries[index].id, id))
            return index + 1;
    }
    return 0;
}

bool Messages_Validate(const Message_t *entry)
{
    return entry && Messages_ValidId(entry->id, false) && Messages_ValidId(entry->sender_id, false) &&
        Messages_ValidId(entry->audio_id, true) && memchr(entry->text, 0, sizeof(entry->text)) &&
        (entry->audio_id[0] || entry->text[0]) &&
        (entry->type == SPEECH_MESSAGE_MESSAGE || entry->type == SPEECH_MESSAGE_WISH);
}

/* Полная история остается на карте. Вытесняется только прочитанная запись. */
static bool ReclaimableAt(const Messages_t *messages, unsigned position)
{
    return messages->entries[position - 1].heard && position != messages->current && position != messages->last;
}

static unsigned Reclaimable(const Messages_t *messages)
{
    for (unsigned position = 1; position <= messages->count; ++position) {
        if (ReclaimableAt(messages, position))
            return position;
    }
    return 0;
}

bool Messages_CanReceive(const Messages_t *messages)
{
    unsigned occupied = messages->count;
    for (unsigned position = 1; position <= messages->count && occupied >= MESSAGES_CAPACITY; ++position) {
        if (ReclaimableAt(messages, position))
            --occupied;
    }
    return occupied < MESSAGES_CAPACITY;
}

/* Резерв даёт открыть запись с карты при полном окне входящих. */
static MessageReceive_t Receive(Messages_t *messages, const Message_t *entry, bool archive)
{
    if (!entry || !Messages_ValidId(entry->id, false))
        return MESSAGE_INVALID;
    if (Find(messages, entry->id))
        return MESSAGE_DUPLICATE;
    if (!Messages_Validate(entry))
        return MESSAGE_INVALID;
    if (!archive && !Messages_CanReceive(messages))
        return MESSAGE_FULL;
    while (messages->count >= MESSAGES_CAPACITY) {
        unsigned discard = Reclaimable(messages);
        if (discard) {
            Messages_Forget(messages, messages->entries[discard - 1].id);
            continue;
        }
        if (!archive || messages->count == MESSAGES_CAPACITY + MESSAGE_ARCHIVE_RESERVE)
            return MESSAGE_FULL;
        messages->archive_overflow = true;
        break;
    }

    messages->entries[messages->count] = *entry;
    messages->entries[messages->count].heard = false;
    ++messages->count;
    return MESSAGE_ACCEPTED;
}

MessageReceive_t Messages_Receive(Messages_t *messages, const Message_t *entry)
{
    return Receive(messages, entry, false);
}

const Message_t *Messages_Next(const Messages_t *messages)
{
    for (unsigned index = 0; index < messages->count; ++index) {
        if (index + 1 != messages->current && !messages->entries[index].heard)
            return &messages->entries[index];
    }
    return NULL;
}

const Message_t *Messages_Current(const Messages_t *messages)
{
    return messages->current ? &messages->entries[messages->current - 1] : NULL;
}

const Message_t *Messages_Last(const Messages_t *messages)
{
    return messages->last ? &messages->entries[messages->last - 1] : NULL;
}

unsigned Messages_Unheard(const Messages_t *messages)
{
    unsigned count = 0;
    for (unsigned index = 0; index < messages->count; ++index)
        count += !messages->entries[index].heard;
    return count;
}

uint32_t Messages_Start(Messages_t *messages, const char *id)
{
    if (messages->current || !id)
        return 0;

    unsigned position = Find(messages, id);
    if (!position)
        return 0;

    messages->current = position;
    if (!++messages->attempt)
        ++messages->attempt;
    return messages->attempt;
}

uint32_t Messages_StartArchive(Messages_t *messages, const Message_t *entry)
{
    if (messages->current)
        return 0;
    MessageReceive_t result = Receive(messages, entry, true);
    if (result != MESSAGE_ACCEPTED && result != MESSAGE_DUPLICATE)
        return 0;
    if (result == MESSAGE_ACCEPTED)
        messages->entries[messages->count - 1].heard = entry->heard;
    return Messages_Start(messages, entry->id);
}

bool Messages_Stop(Messages_t *messages, uint32_t attempt)
{
    if (!messages->current || messages->attempt != attempt)
        return false;
    unsigned position = messages->current;
    messages->current = 0;
    // После отмены в резерве остаётся только предыдущая цель повтора.
    if (messages->archive_overflow) {
        messages->archive_overflow = false;
        Messages_Forget(messages, messages->entries[position - 1].id);
    }
    return true;
}

bool Messages_Finish(Messages_t *messages, uint32_t attempt)
{
    unsigned position = messages->current;
    if (!position || messages->attempt != attempt)
        return false;
    messages->current = 0;
    messages->archive_overflow = false;
    messages->entries[position - 1].heard = true;
    messages->last = position;
    return true;
}

void Messages_Forget(Messages_t *messages, const char *id)
{
    unsigned position = id ? Find(messages, id) : 0;
    if (!position || messages->current == position)
        return;
    if (messages->current > position)
        --messages->current;
    if (messages->last == position)
        messages->last = 0;
    else if (messages->last > position)
        --messages->last;
    memmove(&messages->entries[position - 1], &messages->entries[position],
        (messages->count - position) * sizeof(*messages->entries));
    --messages->count;
}
