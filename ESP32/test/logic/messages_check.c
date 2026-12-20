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

/* Открытая запись архива и цель повтора сохраняются при полном окне входящих. */
static void ArchivePlayback(void)
{
    Messages_t messages = {0};
    Message_t entry = { .sender_id = "sender", .text = "Hi", .type = SPEECH_MESSAGE_MESSAGE };
    for (unsigned index = 0; index < MESSAGES_CAPACITY; ++index) {
        snprintf(entry.id, sizeof(entry.id), "message-%u", index);
        assert(Messages_Receive(&messages, &entry) == MESSAGE_ACCEPTED);
    }
    strcpy(entry.id, "archive-first");
    uint32_t first = Messages_StartArchive(&messages, &entry);
    assert(first && !strcmp(Messages_Current(&messages)->id, entry.id));
    assert(Messages_Finish(&messages, first));
    assert(!Messages_CanReceive(&messages));
    strcpy(entry.id, "archive-second");
    uint32_t second = Messages_StartArchive(&messages, &entry);
    assert(second && !strcmp(Messages_Last(&messages)->id, "archive-first"));
    assert(Messages_Stop(&messages, second));
    assert(messages.count == MESSAGES_CAPACITY + 1);
    second = Messages_StartArchive(&messages, &entry);
    assert(second && Messages_Finish(&messages, second));
    assert(!strcmp(Messages_Last(&messages)->id, "archive-second"));
    strcpy(entry.id, "incoming-while-full");
    assert(!Messages_CanReceive(&messages));
    assert(Messages_Receive(&messages, &entry) == MESSAGE_FULL);
    strcpy(entry.id, "archive-third");
    uint32_t third = Messages_StartArchive(&messages, &entry);
    assert(third && Messages_Finish(&messages, third));
    assert(!strcmp(Messages_Last(&messages)->id, "archive-third"));
    assert(!strcmp(Messages_Next(&messages)->id, "message-0"));
    assert(Messages_Unheard(&messages) == MESSAGES_CAPACITY);
    for (unsigned index = 0; index < 2; ++index) {
        uint32_t next = Messages_Start(&messages, Messages_Next(&messages)->id);
        assert(next && Messages_Finish(&messages, next));
    }
    strcpy(entry.id, "incoming-after-playback");
    assert(Messages_CanReceive(&messages));
    assert(Messages_Receive(&messages, &entry) == MESSAGE_ACCEPTED);
    assert(messages.count == MESSAGES_CAPACITY);
    assert(!strcmp(Messages_Next(&messages)->id, "message-2"));
}

/* Все отправляемые реакции однозначно узнаются среди текстовых пожеланий. */
static void Reactions(void)
{
    Message_t message = { .type = SPEECH_MESSAGE_WISH };
    for (MessageEvent_t event = MESSAGE_EVENT_HEART; event <= MESSAGE_EVENT_KISS; ++event) {
        strcpy(message.text, Messages_EventText(event));
        assert(Messages_Event(&message) == event);
    }
    assert(!strcmp(Messages_EventText(MESSAGE_EVENT_KISS), "Целую 😘"));
    strcpy(message.audio_id, "voice");
    assert(Messages_Event(&message) == MESSAGE_EVENT_NONE);
    message.audio_id[0] = 0;
    message.type = SPEECH_MESSAGE_MESSAGE;
    assert(Messages_Event(&message) == MESSAGE_EVENT_NONE);
}

int main(void)
{
    Reactions();
    Playback();
    Receive();
    ArchivePlayback();
    return 0;
}
