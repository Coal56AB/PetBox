#include "message_wire.h"

#include <string.h>
#include "cJSON.h"
#include "message_transport.h"

typedef enum {
    FIELD_VERSION, FIELD_ID, FIELD_TYPE, FIELD_SENDER, FIELD_RECIPIENT,
    FIELD_REPLY, FIELD_TIME, FIELD_TEXT, FIELD_AUDIO, FIELD_DURATION, FIELD_COUNT
} Field_t;

/* Имена неизменяемых полей конверта версии 1, по индексу Field_t. */
static const char *const field_names[FIELD_COUNT] = {
    "version", "id", "type", "sender_id", "recipient_id",
    "reply_to", "created_at", "text", "audio_id", "duration_ms"
};
static const uint64_t max_safe_time = UINT64_C(9007199254740991); // Точная целая часть JSON double, секунды

static bool Space(unsigned char byte)
{
    return byte == ' ' || byte == '\t' || byte == '\r' || byte == '\n';
}

/* Вложенные значения не входят в конверт. Встроенный ноль не является частью его строк. */
static bool Flat(const char *data, size_t size)
{
    bool opened = false, closed = false, quoted = false;
    for (size_t index = 0; index < size; ++index) {
        unsigned char byte = (unsigned char)data[index];
        if (byte < ' ' && (quoted || !Space(byte)))
            return false;
        if (quoted) {
            if (byte == '\\' && index + 1 < size) {
                if (size - index >= 6 && !memcmp(data + index + 1, "u0000", 5))
                    return false;
                ++index;
            } else if (byte == '"') {
                quoted = false;
            }
        } else if (byte == '{') {
            if (opened)
                return false;
            opened = true;
        } else if (byte == '}') {
            if (!opened || closed)
                return false;
            closed = true;
        } else if (!Space(byte)) {
            if (!opened || closed || byte == '[' || byte == ']')
                return false;
            quoted = byte == '"';
        }
    }
    return closed && !quoted;
}

/* Проверка исходных байтов дополняет обработку экранирования в cJSON. */
static bool Utf8(const char *data, size_t size)
{
    for (size_t index = 0; index < size;) {
        unsigned char lead = (unsigned char)data[index++];
        if (lead < 0x80)
            continue;
        if (lead < 0xc2 || lead > 0xf4)
            return false;
        unsigned tail = lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
        if (tail > size - index)
            return false;
        unsigned char second = (unsigned char)data[index];
        if ((lead == 0xe0 && second < 0xa0) || (lead == 0xed && second > 0x9f) ||
                (lead == 0xf0 && second < 0x90) || (lead == 0xf4 && second > 0x8f))
            return false;
        for (unsigned offset = 0; offset < tail; ++offset) {
            if (((unsigned char)data[index++] & 0xc0) != 0x80)
                return false;
        }
    }
    return true;
}

/* Дубли известных полей не должны менять автора, адресата или идентификатор. */
static bool Fields(const cJSON *root, const cJSON *fields[FIELD_COUNT])
{
    const cJSON *field;
    if (!cJSON_IsObject(root))
        return false;
    cJSON_ArrayForEach(field, root) {
        for (unsigned index = 0; index < FIELD_COUNT; ++index) {
            if (!strcmp(field->string, field_names[index])) {
                if (fields[index])
                    return false;
                fields[index] = field;
                break;
            }
        }
    }
    return true;
}

static bool String(const cJSON *field, char *value, size_t capacity, bool optional)
{
    if ((!field || cJSON_IsNull(field)) && optional)
        return true;
    if (!cJSON_IsString(field))
        return false;
    size_t size = strlen(field->valuestring);
    if (size >= capacity || (!optional && !size))
        return false;
    memcpy(value, field->valuestring, size + 1);
    return true;
}

static bool Number(const cJSON *field, uint64_t max, uint64_t *value, bool optional)
{
    if (!field && optional)
        return true;
    if (!cJSON_IsNumber(field) || !(field->valuedouble >= 0 && field->valuedouble <= (double)max))
        return false;
    *value = (uint64_t)field->valuedouble;
    return (double)*value == field->valuedouble;
}

static bool ValidEnvelope(const MessageWireEnvelope_t *entry)
{
    return Messages_Validate(&entry->message) &&
        entry->message.created_at >= 0 && (uint64_t)entry->message.created_at <= max_safe_time &&
        Messages_ValidId(entry->recipient_id, false) && Messages_ValidId(entry->reply_to, true) &&
        Utf8(entry->message.text, strlen(entry->message.text));
}

static bool Decode(const cJSON *root, const char *own_id, MessageWireEnvelope_t *parsed)
{
    const cJSON *fields[FIELD_COUNT] = {0}; // Поля по индексу Field_t
    uint64_t version, timestamp, duration = 0;
    char type[8]; // Байты значения типа с завершающим нулем
    Message_t *message = &parsed->message;
    if (!Fields(root, fields) || !Number(fields[FIELD_VERSION], 1, &version, false) || version != 1 ||
            !Number(fields[FIELD_TIME], max_safe_time, &timestamp, false) ||
            !Number(fields[FIELD_DURATION], UINT32_MAX, &duration, true) ||
            !String(fields[FIELD_ID], message->id, sizeof(message->id), false) ||
            !String(fields[FIELD_TYPE], type, sizeof(type), false) ||
            !String(fields[FIELD_SENDER], message->sender_id, sizeof(message->sender_id), false) ||
            !String(fields[FIELD_RECIPIENT], parsed->recipient_id, sizeof(parsed->recipient_id), false) ||
            strcmp(parsed->recipient_id, own_id) ||
            !String(fields[FIELD_REPLY], parsed->reply_to, sizeof(parsed->reply_to), true) ||
            !String(fields[FIELD_TEXT], message->text, sizeof(message->text), true) ||
            !String(fields[FIELD_AUDIO], message->audio_id, sizeof(message->audio_id), true))
        return false;

    if (!strcmp(type, "message"))
        message->type = SPEECH_MESSAGE_MESSAGE;
    else if (!strcmp(type, "wish"))
        message->type = SPEECH_MESSAGE_WISH;
    else
        return false;
    message->created_at = (int64_t)timestamp;
    message->duration_ms = (uint32_t)duration;
    return ValidEnvelope(parsed);
}

bool MessageWire_Decode(const char *data, size_t size, const char *own_id, MessageWireEnvelope_t *out)
{
    if (!data || !size || size > MESSAGE_TRANSPORT_BYTES || !own_id || !out ||
            !Flat(data, size) || !Utf8(data, size))
        return false;

    const char *end;
    cJSON *root = cJSON_ParseWithLengthOpts(data, size, &end, false);
    if (!root)
        return false;
    while (end < data + size && Space((unsigned char)*end))
        ++end;
    MessageWireEnvelope_t parsed = {0};
    bool ok = end == data + size && Decode(root, own_id, &parsed);
    cJSON_Delete(root);
    if (ok)
        *out = parsed;
    return ok;
}

/* Пустые необязательные строки записываются единообразно как null. */
static bool AddOptional(cJSON *root, Field_t field, const char *value)
{
    return value[0] ? cJSON_AddStringToObject(root, field_names[field], value) != NULL :
        cJSON_AddNullToObject(root, field_names[field]) != NULL;
}

bool MessageWire_Encode(const MessageWireEnvelope_t *entry, char *data, size_t capacity, size_t *size)
{
    if (size)
        *size = 0;
    if (!entry || !data || !capacity || !size)
        return false;
    MessageWireEnvelope_t validated = *entry;
    if (validated.message.type == SPEECH_MESSAGE_AUTO)
        validated.message.type = SPEECH_MESSAGE_MESSAGE;
    if (!ValidEnvelope(&validated))
        return false;

    const Message_t *message = &entry->message;
    const char *type = message->type == SPEECH_MESSAGE_AUTO ? "auto" :
        message->type == SPEECH_MESSAGE_WISH ? "wish" : "message";
    char encoded[MESSAGE_TRANSPORT_BYTES + 6]; // JSON и служебный запас принтера, байты
    cJSON *root = cJSON_CreateObject();
    if (!root)
        return false;
    bool ok = cJSON_AddNumberToObject(root, field_names[FIELD_VERSION], 1) &&
        cJSON_AddStringToObject(root, field_names[FIELD_ID], message->id) &&
        cJSON_AddStringToObject(root, field_names[FIELD_TYPE], type) &&
        cJSON_AddStringToObject(root, field_names[FIELD_SENDER], message->sender_id) &&
        cJSON_AddStringToObject(root, field_names[FIELD_RECIPIENT], entry->recipient_id) &&
        AddOptional(root, FIELD_REPLY, entry->reply_to) &&
        cJSON_AddNumberToObject(root, field_names[FIELD_TIME], (double)message->created_at) &&
        AddOptional(root, FIELD_TEXT, message->text) && AddOptional(root, FIELD_AUDIO, message->audio_id) &&
        cJSON_AddNumberToObject(root, field_names[FIELD_DURATION], message->duration_ms) &&
        cJSON_PrintPreallocated(root, encoded, sizeof(encoded), false);
    cJSON_Delete(root);
    if (!ok)
        return false;

    size_t length = strlen(encoded);
    if (length > MESSAGE_TRANSPORT_BYTES || length >= capacity)
        return false;
    memcpy(data, encoded, length + 1);
    *size = length;
    return true;
}
