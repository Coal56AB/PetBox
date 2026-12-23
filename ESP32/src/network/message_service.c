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
#include "remote_settings.h"
#include "diagnostics/diagnostic_log.h"
#include "freertos/idf_additions.h"
#include "sensors/services.h"
#include "mbedtls/platform_util.h"

enum { URL_BYTES = 256, SECRET_BYTES = 97, ARCHIVE_BODY_BYTES = 1024, RETRY_MS = 5000,
    SYNC_MS = 60000, PAIR_SYNC_MS = 5000, PAIR_ACTIVE_SYNC_MS = 30000,
    PUBLISH_RESPONSE_MS = 12000 };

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

typedef struct {
    MessageConfig_t config; // Опубликованные параметры сетевого подключения
    MessageDelivery_t delivery; // Входящее до подтверждения записи
    MessageTransportEvent_t event; // Снимок сигнала MQTT
    AudioMessageOutgoing_t outgoing; // Переданное сетевой задаче исходящее
    char archive_body[ARCHIVE_BODY_BYTES]; // Байты временного JSON-ответа
} MessageTaskContext_t;

static _Atomic(const MessageConfig_t *) configured; // Неизменяемая конфигурация после монтирования
static atomic_int pair_status; // Последний проверенный снимок пары
typedef enum { PAIR_IDLE, PAIR_ACCEPT, PAIR_REVOKE } PairAction_t;
static atomic_int pair_action; // Один запрос графического владельца до завершения HTTPS

typedef struct {
    uint32_t revision; // Ревизия серверного согласия
    bool consent; // Согласие этого устройства
    bool peer_consent; // Согласие второго устройства
} PairSnapshot_t;

static MessagePairState_t OfflinePair(const PairSnapshot_t *pair)
{
    if (!pair->consent)
        return MESSAGE_PAIR_UNAVAILABLE;
    return pair->peer_consent ? MESSAGE_PAIR_OFFLINE_ACTIVE : MESSAGE_PAIR_OFFLINE_CONSENT;
}

/* Проверенный снимок принадлежит устройствам из текущей конфигурации. */
static bool DecodePair(const char *body, size_t size, const MessageConfig_t *config, PairSnapshot_t *pair)
{
    cJSON *root = cJSON_ParseWithLengthOpts(body, size + 1, NULL, true);
    const cJSON *peer = cJSON_GetObjectItemCaseSensitive(root, "peer");
    const cJSON *revision = cJSON_GetObjectItemCaseSensitive(root, "revision");
    const cJSON *consent = cJSON_GetObjectItemCaseSensitive(root, "consent");
    const cJSON *peer_consent = cJSON_GetObjectItemCaseSensitive(root, "peer_consent");
    bool ok = cJSON_IsString(peer) && !strcmp(peer->valuestring, config->peer) &&
        cJSON_IsNumber(revision) && revision->valuedouble >= 0 && revision->valuedouble <= UINT32_MAX &&
        (double)(uint32_t)revision->valuedouble == revision->valuedouble &&
        cJSON_IsBool(consent) && cJSON_IsBool(peer_consent);
    if (ok)
        *pair = (PairSnapshot_t){(uint32_t)revision->valuedouble, cJSON_IsTrue(consent), cJSON_IsTrue(peer_consent)};
    cJSON_Delete(root);
    return ok;
}

static bool ReadPair(const MessageConfig_t *config, const NetworkHttpsAuth_t *auth, PairSnapshot_t *pair)
{
    char url[URL_BYTES + 8], body[192];
    int status;
    size_t size;
    snprintf(url, sizeof(url), "%s/pair", config->https_base);
    return NetworkHttps_GetAuth(url, auth, body, sizeof(body), &size, &status) == NETWORK_HTTPS_OK &&
        DecodePair(body, size, config, pair);
}

static bool UpdatePair(const MessageConfig_t *config, const NetworkHttpsAuth_t *auth,
    PairAction_t action, PairSnapshot_t *pair, int *status)
{
    char url[URL_BYTES + 8], body[192], json[64];
    size_t size;
    snprintf(url, sizeof(url), "%s/pair", config->https_base);
    snprintf(json, sizeof(json), "{\"revision\":%lu,\"consent\":%s}",
        (unsigned long)pair->revision, action == PAIR_ACCEPT ? "true" : "false");
    NetworkHttpsPayload_t payload = { .content_type = "application/json", .data = json, .data_size = strlen(json) };
    return NetworkHttps_SendAuth(url, true, auth, &payload, body, sizeof(body), &size, status) == NETWORK_HTTPS_OK &&
        DecodePair(body, size, config, pair);
}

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
    uint64_t cursor, bool sent, MessageDelivery_t *delivery, bool *empty, char body[ARCHIVE_BODY_BYTES])
{
    char url[URL_BYTES + 64];
    snprintf(url, sizeof(url), "%s/messages?after=%llu&limit=1%s", config->https_base,
        (unsigned long long)cursor, sent ? "&direction=sent" : "");
    int status;
    size_t size;
    if (NetworkHttps_GetAuth(url, auth, body, ARCHIVE_BODY_BYTES, &size, &status) != NETWORK_HTTPS_OK)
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
                cJSON_PrintPreallocated(cJSON_GetArrayItem(items, 0), body, ARCHIVE_BODY_BYTES, false) &&
                MessageWire_Decode(body, strlen(body), sent ? config->peer : config->device, &delivery->envelope) &&
                !strcmp(sent ? config->device : config->peer, delivery->envelope.message.sender_id);
            delivery->envelope.message.outgoing = sent;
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

static bool PairChangePending(void *context)
{
    (void)context;
    return atomic_load(&pair_action) != PAIR_IDLE;
}

/* Оба запроса и повторные попытки используют один идентификатор. */
static bool SendOutgoing(const MessageConfig_t *config, const NetworkHttpsAuth_t *auth,
    const AudioMessageOutgoing_t *outgoing, uint32_t revision)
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
    char revision_header[11]; // Ревизия по позиции десятичной цифры
    snprintf(revision_header, sizeof(revision_header), "%lu", (unsigned long)revision);
    if (entry->message.audio_id[0]) {
        NetworkHttpsPayload_t wav = { .content_type = "audio/wav", .data = outgoing->wav,
            .data_size = outgoing->wav_size, .canceled = PairChangePending, .pair_revision = revision_header };
        snprintf(url, sizeof(url), "%s/messages/%s/audio", config->https_base, entry->message.id);
        if (NetworkHttps_SendAuth(url, true, auth, &wav, body, sizeof(body), &size, &status) != NETWORK_HTTPS_OK)
            return false;
    }
    NetworkHttpsPayload_t metadata = { .content_type = "application/json", .data = json,
        .data_size = json_size, .canceled = PairChangePending, .pair_revision = revision_header,
        .response_wait_ms = PUBLISH_RESPONSE_MS };
    snprintf(url, sizeof(url), "%s/messages", config->https_base);
    return NetworkHttps_SendAuth(url, false, auth, &metadata, body, sizeof(body), &size, &status) == NETWORK_HTTPS_OK;
}

static bool Delivered(const MessageConfig_t *config, const NetworkHttpsAuth_t *auth, const char *id,
    char body[ARCHIVE_BODY_BYTES])
{
    char url[URL_BYTES + MESSAGE_ID_BYTES + 24];
    int status;
    size_t size;
    snprintf(url, sizeof(url), "%s/messages/%s", config->https_base, id);
    if (NetworkHttps_GetAuth(url, auth, body, ARCHIVE_BODY_BYTES, &size, &status) != NETWORK_HTTPS_OK)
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

/* Служебное событие только будит владельца HTTPS-настроек. */
static bool SettingsHint(const char *data, size_t size)
{
    static const char hint[] = "{\"event\":\"settings_changed\"}";
    if (size != sizeof(hint) - 1 || memcmp(data, hint, size))
        return false;
    RemoteSettings_Notify();
    return true;
}

/* Событие MQTT ускоряет сверку. Пропущенные сообщения восстанавливает архив. */
static void MessageTask(void *context)
{
    MessageTaskContext_t *work = context;
    const MessageConfig_t *config = &work->config;
    MessageDelivery_t *delivery = &work->delivery;
    AudioMessageOutgoing_t *outgoing = &work->outgoing;
    NetworkHttpsAuth_t auth = { .username = config->device, .password = config->api_token, .ca_pem = config->ca };
    MessageTransportConfig_t mqtt = { config->mqtt_uri, config->device, config->mqtt_user,
        config->mqtt_password, config->inbox, config->outbox, config->ca, SettingsHint };
    uint32_t tag = PairTag(config);
    MessageNvs_t saved = { .action = MESSAGE_NVS_READ, .tag = tag };
    bool has_nvs = Services_MessageNvs(&saved);
    uint64_t cursors[2] = {saved.cursor, saved.sent_cursor}; // Входящие и исходящие по признаку направления
    bool revoke_saved = saved.revoked;
    if (revoke_saved)
        atomic_store(&pair_action, PAIR_REVOKE);
    PairSnapshot_t pair = {0};
    bool pair_known = false, was_ready = false;
    int64_t pair_at = 0, save_revoke_at = 0;
    uint32_t reconnect = 0, overflow = 0;
    int64_t sync_at[2] = {0}; // Сроки сверки по признаку направления, мс
    int64_t start_at = 0, outgoing_at = 0, receipt_at = 0;
    bool sync_sent = false; // Направление следующей сверки
    bool delivery_sent = false; // Направление записи, принятой владельцем карты
    bool started = false, writing = false, confirm = false;
    bool mqtt_online = false;
    for (;;) {
        int64_t now = esp_timer_get_time() / 1000;
        bool ready = NetworkReady();
        if (ready != was_ready) {
            pair_at = now;
            was_ready = ready;
        }
        MessageTransportStatus_t status;
        MessageTransport_Status(&status);
        if (status.reconnect_generation != reconnect || status.overflow_generation != overflow ||
                status.online != mqtt_online) {
            reconnect = status.reconnect_generation;
            overflow = status.overflow_generation;
            mqtt_online = status.online;
            sync_at[0] = sync_at[1] = now;
            pair_at = now;
        }
        static const char hint[] = "{\"event\":\"messages_changed\"}";
        static const char pair_hint[] = "{\"event\":\"pair_changed\"}";
        if (MessageTransport_Next(&work->event)) {
            if (work->event.size == sizeof(hint) - 1 && !memcmp(work->event.data, hint, work->event.size))
                sync_at[0] = sync_at[1] = now;
            else if (work->event.size == sizeof(pair_hint) - 1 && !memcmp(work->event.data, pair_hint, work->event.size))
                pair_at = now;
        }
        PairAction_t action = atomic_load(&pair_action);
        if (action == PAIR_REVOKE && has_nvs && !revoke_saved && now >= save_revoke_at) {
            MessageNvs_t record = { .action = MESSAGE_NVS_REVOKE, .tag = tag };
            revoke_saved = Services_MessageNvs(&record);
            save_revoke_at = now + RETRY_MS;
        }
        if (!ready) {
            pair_known = false;
            atomic_store(&pair_status, OfflinePair(&pair));
        } else if (now >= pair_at || (action != PAIR_IDLE && pair_known)) {
            bool was_active = pair_known && pair.consent && pair.peer_consent;
            if (action != PAIR_IDLE && pair_known) {
                int http;
                bool done = UpdatePair(config, &auth, action, &pair, &http);
                if (!done)
                    pair_known = false;
                if (done || action == PAIR_ACCEPT) {
                    if (action == PAIR_REVOKE && has_nvs) {
                        MessageNvs_t record = { .action = MESSAGE_NVS_CLEAR, .tag = tag };
                        Services_MessageNvs(&record);
                    }
                    revoke_saved = false;
                    atomic_store(&pair_action, PAIR_IDLE);
                    action = PAIR_IDLE;
                }
            } else {
                pair_known = ReadPair(config, &auth, &pair);
            }
            bool active = pair_known && pair.consent && pair.peer_consent;
            if (!was_active && active)
                sync_at[0] = sync_at[1] = outgoing_at = receipt_at = now;
            atomic_store(&pair_status, !pair_known ? OfflinePair(&pair) : active ? MESSAGE_PAIR_ACTIVE :
                pair.consent ? MESSAGE_PAIR_WAITING : MESSAGE_PAIR_AVAILABLE);
            pair_at = now + (active && mqtt_online ? PAIR_ACTIVE_SYNC_MS : PAIR_SYNC_MS);
        }
        if (!started && ready && now >= start_at) {
            started = MessageTransport_Start(&mqtt);
            if (!started)
                start_at = now + RETRY_MS;
        }
        bool stored;
        if (writing && Audio_StoreMessageResult(&stored)) {
            writing = false;
            confirm = stored;
            sync_at[delivery_sent] = stored ? now : now + RETRY_MS;
        }
        bool exchange = ready && pair_known && pair.consent && pair.peer_consent &&
            atomic_load(&pair_action) == PAIR_IDLE;
        if (exchange && !writing) {
            /* После записи исходящий курсор продвигается без квитанции получателя. */
            if (confirm && now >= sync_at[delivery_sent]) {
                if (delivery_sent || Confirm(config, &auth, delivery->envelope.message.id)) {
                    cursors[delivery_sent] = delivery->cursor;
                    if (has_nvs) {
                        MessageNvs_t record = { .action = delivery_sent ? MESSAGE_NVS_SENT_CURSOR : MESSAGE_NVS_CURSOR,
                            .tag = tag, .cursor = delivery->cursor };
                        Services_MessageNvs(&record);
                    }
                    confirm = false;
                    sync_at[delivery_sent] = now;
                } else {
                    sync_at[delivery_sent] = now + RETRY_MS;
                }
            } else if (!confirm && (now >= sync_at[0] || now >= sync_at[1])) {
                /* Сверка чередует доступные направления, оставляя время отправке и квитанциям. */
                if (now < sync_at[sync_sent])
                    sync_sent = !sync_sent;
                delivery_sent = sync_sent;
                sync_sent = !sync_sent;
                bool empty;
                if (!FetchEntry(config, &auth, cursors[delivery_sent], delivery_sent, delivery, &empty, work->archive_body))
                    sync_at[delivery_sent] = now + RETRY_MS;
                else if (empty)
                    sync_at[delivery_sent] = now + SYNC_MS;
                else if (FetchAndStore(config, &auth, &delivery->envelope.message))
                    writing = true;
                else
                    sync_at[delivery_sent] = now + RETRY_MS;
            }
        }
        if (exchange && now >= outgoing_at) {
            if (Audio_TakeOutgoing(outgoing)) {
                bool sent = SendOutgoing(config, &auth, outgoing, pair.revision);
                heap_caps_free(outgoing->wav);
                if (sent) {
                    Audio_MarkOutgoingSaved(outgoing->envelope.message.id);
                    sync_at[1] = now;
                }
                outgoing_at = now + (sent ? 1000 : RETRY_MS);
            } else {
                Audio_RequestOutgoing();
                outgoing_at = now + 1000;
            }
        }
        if (exchange && now >= receipt_at) {
            char id[MESSAGE_ID_BYTES];
            if (Audio_TakeMessageReceipt(id)) {
                if (Delivered(config, &auth, id, work->archive_body))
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

bool MessageService_ConfigValid(const char *json)
{
    MessageConfig_t *config = heap_caps_calloc(1, sizeof(*config), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool valid = config && json && ParseConfig(json, config);
    if (config)
        mbedtls_platform_zeroize(config, sizeof(*config));
    free(config);
    return valid;
}

bool MessageService_Configure(const char *json, const char *ca_pem, bool archive_available)
{
    if (!json || atomic_load_explicit(&configured, memory_order_acquire))
        return false;
    MessageTaskContext_t *work = heap_caps_calloc(1, sizeof(*work), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!work)
        return false;
    MessageConfig_t *config = &work->config;
    if (ca_pem) {
        size_t length = strlen(ca_pem) + 1;
        config->ca = heap_caps_malloc(length, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (config->ca)
            memcpy(config->ca, ca_pem, length);
    }
    if ((!ca_pem || config->ca) && ParseConfig(json, config)) {
        DiagnosticLog_Configure(config->https_base, config->device, config->api_token, config->ca);
        if (archive_available && xTaskCreateWithCaps(MessageTask, "message_net", 8192, work, 3, NULL,
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS) {
            atomic_store_explicit(&configured, config, memory_order_release);
            return true;
        }
    }
    free(config->ca);
    free(work);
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

MessagePairState_t MessageService_PairState(void)
{
    if (!atomic_load_explicit(&configured, memory_order_acquire))
        return MESSAGE_PAIR_UNCONFIGURED;
    if (atomic_load(&pair_action) != PAIR_IDLE)
        return MESSAGE_PAIR_CHANGING;
    MessagePairState_t state = atomic_load(&pair_status);
    return state == MESSAGE_PAIR_UNCONFIGURED ? MESSAGE_PAIR_UNAVAILABLE : state;
}

bool MessageService_SetConsent(bool consent)
{
    MessagePairState_t state = MessageService_PairState();
    if (consent ? state != MESSAGE_PAIR_AVAILABLE : state != MESSAGE_PAIR_ACTIVE &&
            state != MESSAGE_PAIR_WAITING && state != MESSAGE_PAIR_OFFLINE_CONSENT && state != MESSAGE_PAIR_OFFLINE_ACTIVE)
        return false;
    int expected = PAIR_IDLE;
    return atomic_compare_exchange_strong(&pair_action, &expected, consent ? PAIR_ACCEPT : PAIR_REVOKE);
}
