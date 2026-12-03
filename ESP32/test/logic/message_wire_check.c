#include <assert.h>
#include <string.h>
#include "network/message_transport.h"
#include "network/message_wire.h"

static bool Decode(const char *text, MessageWireEnvelope_t *entry)
{
    return MessageWire_Decode(text, strlen(text), "box-2", entry);
}

int main(void)
{
    const char sample[] =
        " \t{\"id\":\"hello-1\",\"version\":1,\"type\":\"wish\",\"sender_id\":\"box-1\","
        "\"recipient_id\":\"box-2\",\"reply_to\":null,\"created_at\":1796280000,"
        "\"text\":\"Доброе утро!\",\"audio_id\":\"hello-wav\",\"duration_ms\":2400}\r\n";
    MessageWireEnvelope_t entry = {0}, roundtrip = {0};
    assert(Decode(sample, &entry));
    assert(!strcmp(entry.message.id, "hello-1") && !strcmp(entry.message.sender_id, "box-1"));
    assert(!strcmp(entry.recipient_id, "box-2") && !entry.reply_to[0]);
    assert(entry.message.created_at == 1796280000 && entry.message.duration_ms == 2400);
    assert(entry.message.type == SPEECH_MESSAGE_WISH && !entry.message.heard);
    assert(!strcmp(entry.message.text, "Доброе утро!") && !strcmp(entry.message.audio_id, "hello-wav"));

    strcpy(entry.reply_to, "old-message");
    entry.message.type = SPEECH_MESSAGE_MESSAGE;
    strcpy(entry.message.text, "Привет! \"цитата\" и \\u0000");
    char buffer[MESSAGE_TRANSPORT_BYTES + 1];
    size_t count;
    assert(MessageWire_Encode(&entry, buffer, sizeof(buffer), &count));
    assert(count == strlen(buffer) && MessageWire_Decode(buffer, count, "box-2", &roundtrip));
    assert(!strcmp(roundtrip.reply_to, "old-message") && !strcmp(roundtrip.message.text, entry.message.text));
    assert(roundtrip.message.type == SPEECH_MESSAGE_MESSAGE);
    assert(!MessageWire_Decode(buffer, count, "box-3", &roundtrip));
    assert(!MessageWire_Decode(buffer, count + 1, "box-2", &roundtrip));
    assert(!MessageWire_Encode(&entry, buffer, 12, &count) && count == 0);
    entry.message.type = SPEECH_MESSAGE_AUTO;
    assert(MessageWire_Encode(&entry, buffer, sizeof(buffer), &count));
    assert(strstr(buffer, "\"type\":\"auto\"") && !MessageWire_Decode(buffer, count, "box-2", &roundtrip));

    const char prefix[] = "{\"id\":\"one\",\"type\":\"message\",\"sender_id\":\"box-1\","
        "\"recipient_id\":\"box-2\",\"created_at\":0,\"text\":\"yes\",";
    char invalid[256];
    strcpy(invalid, prefix);
    strcat(invalid, "\"version\":1,\"recipient\\u005fid\":\"box-2\"}");
    assert(!Decode(invalid, &roundtrip));
    strcpy(invalid, prefix);
    strcat(invalid, "\"version\":2}");
    assert(!Decode(invalid, &roundtrip));
    strcpy(invalid, prefix);
    strcat(invalid, "\"version\":1,\"duration_ms\":1.25}");
    assert(!Decode(invalid, &roundtrip));
    strcpy(invalid, prefix);
    strcat(invalid, "\"version\":1,\"reply_to\":\"../invalid\"}");
    assert(!Decode(invalid, &roundtrip));
    strcpy(invalid, prefix);
    strcat(invalid, "\"version\":1,\"audio_id\":\"audio\\u0000other\"}");
    assert(!Decode(invalid, &roundtrip));
    strcpy(invalid, prefix);
    strcat(invalid, "\"version\":1,\"unknown\":[1,[2]]}");
    assert(!Decode(invalid, &roundtrip));
    strcpy(invalid, prefix);
    strcat(invalid, "\"version\":1,\"unknown\":\"\xc0\x80\"}");
    assert(!Decode(invalid, &roundtrip));
    assert(!strcmp(roundtrip.message.id, "hello-1"));
    return 0;
}
