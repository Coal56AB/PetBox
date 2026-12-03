#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "app/messages.h"

/* Порядок прихода сохраняется независимо от часов отправителя. */
static void Playback(void)
{
    Messages_t messages = {0};
    Message_t first = { .id = "one", .sender_id = "sender_1", .audio_id = "voice-one",
        .type = SPEECH_MESSAGE_MESSAGE, .created_at = 20, .duration_ms = 200 };
    Message_t second = { .id = "two", .sender_id = "sender_2", .text = "Hi",
        .type = SPEECH_MESSAGE_WISH, .created_at = 10, .heard = true };
    Message_t third = { .id = "three", .sender_id = "sender_3", .text = "Hello",
        .type = SPEECH_MESSAGE_MESSAGE };
    assert(!Messages_Next(&messages) && !Messages_Current(&messages) && !Messages_Last(&messages));
    assert(!Messages_Unheard(&messages) && !Messages_Start(&messages, "missing"));
    assert(Messages_Receive(&messages, &first) == MESSAGE_ACCEPTED);
    assert(Messages_Receive(&messages, &second) == MESSAGE_ACCEPTED);
    assert(!strcmp(Messages_Next(&messages)->id, "one"));

    uint32_t first_try = Messages_Start(&messages, first.id);
    assert(first_try && !Messages_Start(&messages, second.id));
    assert(!strcmp(Messages_Next(&messages)->id, "two"));
    assert(Messages_Receive(&messages, &third) == MESSAGE_ACCEPTED);
    assert(!strcmp(Messages_Current(&messages)->id, "one"));
    assert(Messages_Unheard(&messages) == 3 && !Messages_Last(&messages));
    assert(Messages_Stop(&messages, first_try));
    assert(!Messages_Finish(&messages, first_try));
    assert(!strcmp(Messages_Next(&messages)->id, "one"));

    uint32_t retry = Messages_Start(&messages, first.id);
    assert(retry && retry != first_try);
    assert(!Messages_Finish(&messages, first_try) && !Messages_Stop(&messages, first_try));
    assert(Messages_Finish(&messages, retry) && !Messages_Finish(&messages, retry));
    assert(Messages_Unheard(&messages) == 2);
    assert(!strcmp(Messages_Last(&messages)->sender_id, "sender_1"));
    assert(Messages_Last(&messages)->heard && !strcmp(Messages_Next(&messages)->id, "two"));

    uint32_t repeat = Messages_Start(&messages, Messages_Last(&messages)->id);
    assert(repeat && Messages_Finish(&messages, repeat));
    assert(Messages_Unheard(&messages) == 2);
    uint32_t next = Messages_Start(&messages, Messages_Next(&messages)->id);
    assert(next && !strcmp(Messages_Last(&messages)->id, "one"));
    assert(Messages_Finish(&messages, next));
    assert(!strcmp(Messages_Last(&messages)->sender_id, "sender_2"));
    assert(!strcmp(Messages_Next(&messages)->id, "three"));
}

/* Дубликат и переполнение не изменяют принятые метаданные. */
static void Receive(void)
{
    Messages_t messages = {0};
    Message_t entry = { .sender_id = "sender", .text = "Hi", .type = SPEECH_MESSAGE_MESSAGE };
    assert(Messages_Receive(&messages, &entry) == MESSAGE_INVALID);
    strcpy(entry.id, "../bad");
    assert(Messages_Receive(&messages, &entry) == MESSAGE_INVALID);
    memset(entry.id, 'x', sizeof(entry.id));
    assert(Messages_Receive(&messages, &entry) == MESSAGE_INVALID);
    strcpy(entry.id, "first");
    entry.type = SPEECH_MESSAGE_AUTO;
    assert(Messages_Receive(&messages, &entry) == MESSAGE_INVALID);
    entry.type = SPEECH_MESSAGE_MESSAGE;
    memset(entry.text, 'x', sizeof(entry.text));
    assert(Messages_Receive(&messages, &entry) == MESSAGE_INVALID);
    entry.text[0] = 0;
    assert(Messages_Receive(&messages, &entry) == MESSAGE_INVALID);
    strcpy(entry.text, "Hello");
    assert(Messages_Receive(&messages, &entry) == MESSAGE_ACCEPTED);
    for (unsigned index = 1; index < MESSAGES_CAPACITY; ++index) {
        snprintf(entry.id, sizeof(entry.id), "message-%u", index);
        assert(Messages_Receive(&messages, &entry) == MESSAGE_ACCEPTED);
    }

    strcpy(entry.id, "overflow");
    assert(Messages_Receive(&messages, &entry) == MESSAGE_FULL);
    strcpy(entry.id, "first");
    strcpy(entry.text, "Changed");
    assert(Messages_Receive(&messages, &entry) == MESSAGE_DUPLICATE);
    assert(Messages_Unheard(&messages) == MESSAGES_CAPACITY);
    assert(!strcmp(Messages_Next(&messages)->text, "Hello"));
}

int main(void)
{
    Playback();
    Receive();
    return 0;
}
