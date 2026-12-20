#include "message_transport.h"

#include <stdatomic.h>
#include <string.h>
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "mqtt_client.h"

enum {
    URI_BYTES = 256,          // Емкость адреса с завершающим нулем, байты
    INBOX_COUNT = 4,         // Глубина очереди завершенных событий
    MQTT_PACKET_BYTES = MESSAGE_TRANSPORT_BYTES + MESSAGE_TRANSPORT_TOPIC_BYTES + 128, // Весь пакет, байты
    OUTBOX_BYTES = MQTT_PACKET_BYTES * 4, // Предел очереди SDK, байты
    SESSION_SECONDS = 86400 // Срок сохранения сессии после отключения, секунды
};

static esp_mqtt_client_handle_t client; // Клиент сетевого владельца
static bool task_launched; // SDK принял запуск рабочей задачи
static atomic_bool task_entered; // Задача SDK дошла до первой попытки соединения
static QueueHandle_t inbox; // Завершенные пакеты для сетевого владельца
static char inbox_topic[MESSAGE_TRANSPORT_TOPIC_BYTES];  // Байты входящей темы
static char outbox_topic[MESSAGE_TRANSPORT_TOPIC_BYTES]; // Байты исходящей темы
static atomic_uint connection; // Номер подписки и флаг соединения в младшем бите
static atomic_uint overflow_generation; // Потерянные из-за полной очереди события
static bool (*receive_hint)(const char *data, size_t size); // Обработчик короткого сигнала владельца

/* Части одного пакета принадлежат только задаче ESP-MQTT. */
static MessageTransportEvent_t packet;
static size_t packet_received; // Собранные байты текущего пакета
static int subscribe_id; // ID текущего запроса подписки либо 0

static bool NonEmpty(const char *text)
{
    return text && *text;
}

/* Тема задается точно, без подстановочных символов и управляющих байтов. */
static bool ValidTopic(const char *topic)
{
    if (!NonEmpty(topic))
        return false;
    for (unsigned index = 0; index < MESSAGE_TRANSPORT_TOPIC_BYTES; ++index) {
        unsigned char ch = topic[index];
        if (!ch)
            return true;
        if (ch <= ' ' || ch == 127 || ch == '#' || ch == '+')
            return false;
    }
    return false;
}

/* Адрес не содержит встроенных учетных данных или альтернативного пути. */
static bool ValidUri(const char *uri)
{
    static const char scheme[] = "mqtts://";
    if (!uri || strnlen(uri, URI_BYTES) == URI_BYTES ||
            strncmp(uri, scheme, sizeof(scheme) - 1))
        return false;
    const char *authority = uri + sizeof(scheme) - 1;
    return *authority && !strpbrk(authority, "/@?# \t\r\n");
}

/* Сбрасывает незавершенный пакет и публикует потерю соединения. */
static void Offline(void)
{
    atomic_fetch_and(&connection, ~1u);
    packet.size = 0;
    packet_received = 0;
    subscribe_id = 0;
}

/* Сборка допускает несколько частей без хранения больших MQTT-сообщений. */
static void Receive(const esp_mqtt_event_t *event)
{
    if (!event->current_data_offset && event->topic) {
        packet_received = 0;
        packet.size = 0;
        size_t topic_size = strlen(inbox_topic);
        if (!event->retain && event->qos == 1 &&
                event->topic_len == (int)topic_size && !memcmp(event->topic, inbox_topic, topic_size) &&
                event->total_data_len > 0 && event->total_data_len <= MESSAGE_TRANSPORT_BYTES)
            packet.size = (size_t)event->total_data_len;
    }
    if (!packet.size)
        return;
    if (event->current_data_offset != (int)packet_received ||
            event->total_data_len != (int)packet.size ||
            event->data_len < 0 || (event->data_len && !event->data) ||
            (size_t)event->data_len > packet.size - packet_received) {
        packet.size = 0;
        return;
    }
    if (!event->data_len)
        return;

    memcpy(packet.data + packet_received, event->data, (size_t)event->data_len);
    packet_received += (size_t)event->data_len;
    if (packet_received == packet.size) {
        packet.data[packet.size] = '\0';
        if ((!receive_hint || !receive_hint(packet.data, packet.size)) && xQueueSend(inbox, &packet, 0) != pdTRUE)
            atomic_fetch_add(&overflow_generation, 1u);
        packet.size = 0;
    }
}

/* После каждой установки связи брокер подтверждает разрешенную подписку. */
static void Subscribe(esp_mqtt_client_handle_t mqtt)
{
    const esp_mqtt5_subscribe_property_config_t options = {
        .retain_as_published_flag = true,
        .retain_handle = 2
    };
    if (esp_mqtt5_client_set_subscribe_property(mqtt, &options) == ESP_OK)
        subscribe_id = esp_mqtt_client_subscribe(mqtt, inbox_topic, 1);
}

static void HandleEvent(void *unused, esp_event_base_t base, int32_t id, void *data)
{
    (void)unused;
    (void)base;
    const esp_mqtt_event_t *event = data;
    switch (id) {
    case MQTT_EVENT_BEFORE_CONNECT:
        atomic_store(&task_entered, true);
        break;
    case MQTT_EVENT_CONNECTED:
        Offline();
        Subscribe(event->client);
        break;
    case MQTT_EVENT_SUBSCRIBED:
        if (subscribe_id > 0 && event->msg_id == subscribe_id && event->data_len == 1 &&
                event->data && (unsigned char)event->data[0] == 1) {
            unsigned previous = atomic_load(&connection);
            atomic_store(&connection, (previous + 2u) | 1u);
            subscribe_id = 0;
        }
        break;
    case MQTT_EVENT_DISCONNECTED:
        Offline();
        break;
    case MQTT_EVENT_DATA:
        Receive(event);
        break;
    default:
        break;
    }
}

bool MessageTransport_Start(const MessageTransportConfig_t *config)
{
    if (client || !config || !ValidUri(config->uri) ||
            !NonEmpty(config->client_id) || !NonEmpty(config->username) || !NonEmpty(config->password) ||
            !ValidTopic(config->inbox_topic) || !ValidTopic(config->outbox_topic) ||
            !strcmp(config->inbox_topic, config->outbox_topic) ||
            (config->ca_pem && !*config->ca_pem))
        return false;

    strcpy(inbox_topic, config->inbox_topic);
    strcpy(outbox_topic, config->outbox_topic);
    receive_hint = config->hint;
    inbox = xQueueCreateWithCaps(INBOX_COUNT, sizeof(MessageTransportEvent_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!inbox)
        return false;

    esp_mqtt_client_config_t mqtt_config = {
        .broker = {
            .address.uri = config->uri,
            .verification = {
                .certificate = config->ca_pem,
                .crt_bundle_attach = config->ca_pem ? NULL : esp_crt_bundle_attach
            }
        },
        .credentials = {
            .client_id = config->client_id,
            .username = config->username,
            .authentication.password = config->password
        },
        .session = {
            .protocol_ver = MQTT_PROTOCOL_V_5,
            .disable_clean_session = true
        },
        .buffer.size = MQTT_PACKET_BYTES,
        .outbox.limit = OUTBOX_BYTES
    };
    const esp_mqtt5_connection_property_config_t properties = {
        .session_expiry_interval = SESSION_SECONDS,
        .maximum_packet_size = MQTT_PACKET_BYTES,
        .receive_maximum = INBOX_COUNT
    };
    client = esp_mqtt_client_init(&mqtt_config);
    if (client &&
            esp_mqtt5_client_set_connect_property(client, &properties) == ESP_OK &&
            esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID, HandleEvent, NULL) == ESP_OK &&
            esp_mqtt_client_start(client) == ESP_OK) {
        task_launched = true;
        return true;
    }

    MessageTransport_Stop();
    return false;
}

bool MessageTransport_Stop(void)
{
    /* В ESP-IDF 5.5 работа задачи помечается после ее фактического запуска. */
    if (task_launched && !atomic_load(&task_entered))
        return false;
    if (client) {
        esp_mqtt_client_destroy(client);
        client = NULL;
    }
    if (inbox) {
        vQueueDeleteWithCaps(inbox);
        inbox = NULL;
    }
    receive_hint = NULL;
    Offline();
    task_launched = false;
    atomic_store(&task_entered, false);
    return true;
}

bool MessageTransport_Publish(const char *data, size_t size)
{
    return client && data && size > 0 && size <= MESSAGE_TRANSPORT_BYTES &&
        esp_mqtt_client_enqueue(client, outbox_topic, data, (int)size, 1, 0, true) >= 0;
}

bool MessageTransport_Next(MessageTransportEvent_t *event)
{
    return inbox && event && xQueueReceive(inbox, event, 0) == pdTRUE;
}

void MessageTransport_Status(MessageTransportStatus_t *status)
{
    unsigned snapshot = atomic_load(&connection);
    *status = (MessageTransportStatus_t){
        .online = (snapshot & 1u) != 0,
        .reconnect_generation = snapshot >> 1,
        .overflow_generation = atomic_load(&overflow_generation)
    };
}
