#include "message_service.h"

#include <stdio.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "audio/audio.h"
#include "audio/message_storage.h"
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "message_transport.h"
#include "message_wire.h"
#include "network.h"
#include "network_clock.h"
#include "network_https.h"
#include "nvs.h"

enum { URL_BYTES = 256, SECRET_BYTES = 97, ARCHIVE_BODY_BYTES = 1024, RETRY_MS = 5000,
    SYNC_MS = 60000, CURSOR_BYTES = 12 };

typedef struct {
    char device[MESSAGE_ID_BYTES]; // ID владельца соединения
    char peer[MESSAGE_ID_BYTES]; // ID сопряженного устройства
    char mqtt_uri[URL_BYTES]; // Адрес брокера UTF-8
    char https_base[URL_BYTES]; // Базовый адрес архива UTF-8
    char api_token[SECRET_BYTES]; // Пароль доступа к архиву
    char mqtt_user[SECRET_BYTES]; // Учетная запись брокера
    char mqtt_password[SECRET_BYTES]; // Пароль брокера
    char inbox[MESSAGE_TRANSPORT_TOPIC_BYTES]; // Входящая тема
    char outbox[MESSAGE_TRANSPORT_TOPIC_BYTES]; // Исходящая тема
    char *ca; // Дополнительный локальный CA для обоих клиентов либо NULL
} MessageConfig_t;

typedef struct {
    MessageWireEnvelope_t envelope; // Проверенное сообщение с сервера
    uint64_t cursor; // Позиция, подтверждаемая после записи
} MessageDelivery_t;

static _Atomic(const MessageConfig_t *) configured; // Неизменяемая конфигурация после монтирования

/* Из конфигурации читаются только ограниченные строки. */
static bool ConfigString(const cJSON *record, const char *name, char *out, size_t capacity)
{
    const cJSON *field = cJSON_GetObjectItemCaseSensitive(record, name);
    return cJSON_IsString(field) && field->valuestring[0] &&
        strlcpy(out, field->valuestring, capacity) < capacity;
}

static bool ParseConfig(const char *json, MessageConfig_t *config)
{
    cJSON *root = cJSON_ParseWithOpts(json, NULL, true);
    bool ok = cJSON_IsObject(root) &&
        ConfigString(root, "device_id", config->device, sizeof(config->device)) &&
        ConfigString(root, "peer_id", config->peer, sizeof(config->peer)) &&
        ConfigString(root, "mqtt_uri", config->mqtt_uri, sizeof(config->mqtt_uri)) &&
        ConfigString(root, "https_base", config->https_base, sizeof(config->https_base)) &&
        ConfigString(root, "api_token", config->api_token, sizeof(config->api_token)) &&
        ConfigString(root, "mqtt_user", config->mqtt_user, sizeof(config->mqtt_user)) &&
        ConfigString(root, "mqtt_password", config->mqtt_password, sizeof(config->mqtt_password)) &&
        ConfigString(root, "inbox_topic", config->inbox, sizeof(config->inbox)) &&
        ConfigString(root, "outbox_topic", config->outbox, sizeof(config->outbox));
    cJSON_Delete(root);
    if (!ok || !Messages_ValidId(config->device, false) || !Messages_ValidId(config->peer, false) ||
        !strcmp(config->device, config->peer) || strncmp(config->mqtt_uri, "mqtts://", 8) ||
        strncmp(config->https_base, "https://", 8) || strpbrk(config->https_base, "?#\r\n"))
        return false;
    size_t end = strlen(config->https_base);
    if (end > 8 && config->https_base[end - 1] == '/')
        config->https_base[end - 1] = 0;
    return true;
}

/* При смене пары ее курсор начинается заново. Секреты не участвуют в отметке. */
static uint32_t PairTag(const MessageConfig_t *config)
{
    const char *fields[] = {config->device, config->peer, config->https_base};
    uint32_t tag = UINT32_C(2166136261);
    for (unsigned i = 0; i < sizeof(fields) / sizeof(*fields); ++i) {
        const unsigned char *ch = (const unsigned char *)fields[i];
        do {
            tag = (tag ^ *ch) * UINT32_C(16777619);
        } while (*ch++);
    }
    return tag;
}

static uint64_t LoadCursor(nvs_handle_t nvs, uint32_t tag)
{
    unsigned char bytes[CURSOR_BYTES];
    size_t length = sizeof(bytes);
    uint32_t saved;
    uint64_t cursor;
    if (nvs_get_blob(nvs, "cursor", bytes, &length) != ESP_OK || length != sizeof(bytes))
        return 0;
    memcpy(&saved, bytes, sizeof(saved));
    memcpy(&cursor, bytes + sizeof(saved), sizeof(cursor));
    return saved == tag ? cursor : 0;
}

static void SaveCursor(nvs_handle_t nvs, uint32_t tag, uint64_t cursor)
{
    unsigned char bytes[CURSOR_BYTES];
    memcpy(bytes, &tag, sizeof(tag));
    memcpy(bytes + sizeof(tag), &cursor, sizeof(cursor));
    if (nvs_set_blob(nvs, "cursor", bytes, sizeof(bytes)) == ESP_OK)
        nvs_commit(nvs);
}

static bool NetworkReady(void)
{
    NetworkStatus_t state;
    time_t utc;
    uint32_t serial;
    Network_Status(&state);
    return state.phase == NETWORK_ONLINE && NetworkClock_Now(&utc, &serial);
}

/* Одна запись в запросе ограничивает память и сохраняет серверный порядок. */
static bool FetchEntry(const MessageConfig_t *config, const NetworkHttpsAuth_t *auth,
    uint64_t cursor, MessageDelivery_t *delivery, bool *empty)
{
    char url[URL_BYTES + 64];
    char body[ARCHIVE_BODY_BYTES];
    snprintf(url, sizeof(url), "%s/messages?after=%llu&limit=1", config->https_base, (unsigned long long)cursor);
    int status;
    size_t size;
    if (NetworkHttps_GetAuth(url, auth, body, sizeof(body), &size, &status) != NETWORK_HTTPS_OK)
        return false;
    cJSON *root = cJSON_ParseWithLengthOpts(body, size + 1, NULL, true);
    const cJSON *items = cJSON_GetObjectItemCaseSensitive(root, "messages");
    const cJSON *next = cJSON_GetObjectItemCaseSensitive(root, "next_cursor");
    bool ok = cJSON_IsArray(items) && cJSON_IsNumber(next) &&
        next->valuedouble >= 0 && next->valuedouble <= 9007199254740991.0;
    if (ok) {
        delivery->cursor = (uint64_t)next->valuedouble;
        ok = (double)delivery->cursor == next->valuedouble;
        int count = cJSON_GetArraySize(items);
        *empty = count == 0;
        if (count != 0) {
            ok = ok && count == 1 && delivery->cursor > cursor &&
                cJSON_PrintPreallocated(cJSON_GetArrayItem(items, 0), body, sizeof(body), false) &&
                MessageWire_Decode(body, strlen(body), config->device, &delivery->envelope) &&
                !strcmp(config->peer, delivery->envelope.message.sender_id);
        }
    }
    cJSON_Delete(root);
    return ok;
}

static bool FetchAndStore(const MessageConfig_t *config, const NetworkHttpsAuth_t *auth, const Message_t *entry)
{
    AudioMessageStore_t request = { .entry = *entry };
    if (entry->audio_id[0]) {
        request.wav = heap_caps_malloc(MESSAGE_STORAGE_MAX_WAV_BYTES + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!request.wav)
            return false;
        char url[URL_BYTES + MESSAGE_ID_BYTES + 24];
        int status;
        snprintf(url, sizeof(url), "%s/messages/%s/audio", config->https_base, entry->id);
        if (NetworkHttps_GetAuth(url, auth, request.wav, MESSAGE_STORAGE_MAX_WAV_BYTES + 1,
                &request.wav_size, &status) != NETWORK_HTTPS_OK) {
            heap_caps_free(request.wav);
            return false;
        }
    }
    if (!Audio_StoreMessage(&request)) {
        heap_caps_free(request.wav);
        return false;
    }
    return true;
}

static bool Confirm(const MessageConfig_t *config, const NetworkHttpsAuth_t *auth, const char *id)
{
    char url[URL_BYTES + MESSAGE_ID_BYTES + 24];
    char body[128];
    NetworkHttpsPayload_t payload = { .content_type = "application/json" };
    int status;
    size_t size;
    snprintf(url, sizeof(url), "%s/messages/%s/received", config->https_base, id);
    return NetworkHttps_SendAuth(url, false, auth, &payload, body, sizeof(body), &size, &status) == NETWORK_HTTPS_OK;
}

/* Оба запроса и повторные попытки используют один идентификатор. */
static bool SendOutgoing(const MessageConfig_t *config, const NetworkHttpsAuth_t *auth,
    const AudioMessageOutgoing_t *outgoing)
{
    const MessageWireEnvelope_t *entry = &outgoing->envelope;
    if (strcmp(entry->message.sender_id, config->device) || strcmp(entry->recipient_id, config->peer))
        return false;
    char json[MESSAGE_TRANSPORT_BYTES + 1];
    size_t json_size;
    if (!MessageWire_Encode(entry, json, sizeof(json), &json_size))
        return false;
    char url[URL_BYTES + MESSAGE_ID_BYTES + 24];
    char body[256];
    int status;
    size_t size;
    NetworkHttpsPayload_t wav = { .content_type = "audio/wav", .data = outgoing->wav, .data_size = outgoing->wav_size };
    snprintf(url, sizeof(url), "%s/messages/%s/audio", config->https_base, entry->message.id);
    if (NetworkHttps_SendAuth(url, true, auth, &wav, body, sizeof(body), &size, &status) != NETWORK_HTTPS_OK)
        return false;
    NetworkHttpsPayload_t metadata = { .content_type = "application/json", .data = json, .data_size = json_size };
    snprintf(url, sizeof(url), "%s/messages", config->https_base);
    return NetworkHttps_SendAuth(url, false, auth, &metadata, body, sizeof(body), &size, &status) == NETWORK_HTTPS_OK;
}

static bool Delivered(const MessageConfig_t *config, const NetworkHttpsAuth_t *auth, const char *id)
{
    char url[URL_BYTES + MESSAGE_ID_BYTES + 24];
    char body[ARCHIVE_BODY_BYTES];
    int status;
    size_t size;
    snprintf(url, sizeof(url), "%s/messages/%s", config->https_base, id);
    if (NetworkHttps_GetAuth(url, auth, body, sizeof(body), &size, &status) != NETWORK_HTTPS_OK)
        return false;
    cJSON *root = cJSON_ParseWithLengthOpts(body, size + 1, NULL, true);
    const cJSON *state = cJSON_GetObjectItemCaseSensitive(root, "state");
    const cJSON *entry = cJSON_GetObjectItemCaseSensitive(root, "message");
    const cJSON *returned_id = cJSON_GetObjectItemCaseSensitive(entry, "id");
    bool received = cJSON_IsString(state) && !strcmp(state->valuestring, "device_saved") &&
        cJSON_IsString(returned_id) && !strcmp(returned_id->valuestring, id);
    cJSON_Delete(root);
    return received;
}

/* Событие MQTT ускоряет сверку. Пропущенные сообщения восстанавливает архив. */
static void MessageTask(void *context)
{
    MessageConfig_t *config = context;
    NetworkHttpsAuth_t auth = { config->device, config->api_token, config->ca };
    MessageTransportConfig_t mqtt = { config->mqtt_uri, config->device, config->mqtt_user,
        config->mqtt_password, config->inbox, config->outbox, config->ca };
    nvs_handle_t nvs;
    bool has_nvs = nvs_open("petboxmsg", NVS_READWRITE, &nvs) == ESP_OK;
    uint32_t tag = PairTag(config);
    uint64_t cursor = has_nvs ? LoadCursor(nvs, tag) : 0;
    uint32_t reconnect = 0, overflow = 0;
    int64_t sync_at = 0, start_at = 0, outgoing_at = 0, receipt_at = 0;
    bool started = false, writing = false, confirm = false;
    MessageDelivery_t delivery;
    for (;;) {
        int64_t now = esp_timer_get_time() / 1000;
        bool ready = NetworkReady();
        if (!started && ready && now >= start_at) {
            started = MessageTransport_Start(&mqtt);
            if (!started)
                start_at = now + RETRY_MS;
        }
        MessageTransportStatus_t status;
        MessageTransport_Status(&status);
        if (status.reconnect_generation != reconnect || status.overflow_generation != overflow) {
            reconnect = status.reconnect_generation;
            overflow = status.overflow_generation;
            sync_at = now;
        }
        MessageTransportEvent_t event;
        if (MessageTransport_Next(&event)) {
            MessageWireEnvelope_t signal;
            if (MessageWire_Decode(event.data, event.size, config->device, &signal) &&
                !strcmp(config->peer, signal.message.sender_id))
                sync_at = now;
        }
        bool stored;
        if (writing && Audio_StoreMessageResult(&stored)) {
            writing = false;
            confirm = stored;
            sync_at = stored ? now : now + RETRY_MS;
        }
        if (ready && !writing && now >= sync_at) {
            if (confirm) {
                if (Confirm(config, &auth, delivery.envelope.message.id)) {
                    cursor = delivery.cursor;
                    if (has_nvs)
                        SaveCursor(nvs, tag, cursor);
                    confirm = false;
                    sync_at = now;
                } else {
                    sync_at = now + RETRY_MS;
                }
            } else {
                bool empty;
                if (!FetchEntry(config, &auth, cursor, &delivery, &empty))
                    sync_at = now + RETRY_MS;
                else if (empty)
                    sync_at = now + SYNC_MS;
                else if (FetchAndStore(config, &auth, &delivery.envelope.message))
                    writing = true;
                else
                    sync_at = now + RETRY_MS;
            }
        }
        if (ready && now >= outgoing_at) {
            AudioMessageOutgoing_t outgoing;
            if (Audio_TakeOutgoing(&outgoing)) {
                bool sent = SendOutgoing(config, &auth, &outgoing);
                heap_caps_free(outgoing.wav);
                if (sent)
                    Audio_MarkOutgoingSaved(outgoing.envelope.message.id);
                outgoing_at = now + (sent ? 1000 : RETRY_MS);
            } else {
                Audio_RequestOutgoing();
                outgoing_at = now + 1000;
            }
        }
        if (ready && now >= receipt_at) {
            char id[MESSAGE_ID_BYTES];
            if (Audio_TakeMessageReceipt(id)) {
                if (Delivered(config, &auth, id))
                    Audio_MarkMessageDelivered(id);
                receipt_at = now + RETRY_MS;
            } else {
                Audio_RequestMessageReceipt();
                receipt_at = now + RETRY_MS;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(160));
    }
}

bool MessageService_Configure(const char *json, const char *ca_pem)
{
    if (!json || atomic_load_explicit(&configured, memory_order_acquire))
        return false;
    MessageConfig_t *config = calloc(1, sizeof(*config));
    if (!config)
        return false;
    if (ca_pem)
        config->ca = strdup(ca_pem);
    if ((!ca_pem || config->ca) && ParseConfig(json, config) &&
        xTaskCreate(MessageTask, "message_net", 6144, config, 3, NULL) == pdPASS) {
        atomic_store_explicit(&configured, config, memory_order_release);
        return true;
    }
    free(config->ca);
    free(config);
    return false;
}

bool MessageService_CopyPair(char device[MESSAGE_ID_BYTES], char peer[MESSAGE_ID_BYTES])
{
    const MessageConfig_t *config = atomic_load_explicit(&configured, memory_order_acquire);
    if (!config)
        return false;
    if (device)
        memcpy(device, config->device, sizeof(config->device));
    if (peer)
        memcpy(peer, config->peer, sizeof(config->peer));
    return true;
}

bool MessageService_Connected(void)
{
    MessageTransportStatus_t status;
    MessageTransport_Status(&status);
    return status.online;
}
