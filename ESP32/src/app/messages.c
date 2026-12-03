#include "messages.h"

#include <string.h>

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

MessageReceive_t Messages_Receive(Messages_t *messages, const Message_t *entry)
{
    if (!entry || !Messages_ValidId(entry->id, false))
        return MESSAGE_INVALID;
    if (Find(messages, entry->id))
        return MESSAGE_DUPLICATE;
    if (!Messages_Validate(entry))
        return MESSAGE_INVALID;
    if (messages->count == MESSAGES_CAPACITY)
        return MESSAGE_FULL;

    messages->entries[messages->count] = *entry;
    messages->entries[messages->count].heard = false;
    ++messages->count;
    return MESSAGE_ACCEPTED;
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

bool Messages_Stop(Messages_t *messages, uint32_t attempt)
{
    if (!messages->current || messages->attempt != attempt)
        return false;
    messages->current = 0;
    return true;
}

bool Messages_Finish(Messages_t *messages, uint32_t attempt)
{
    unsigned position = messages->current;
    if (!Messages_Stop(messages, attempt))
        return false;
    messages->entries[position - 1].heard = true;
    messages->last = position;
    return true;
}
