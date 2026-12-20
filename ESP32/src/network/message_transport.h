#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    MESSAGE_TRANSPORT_BYTES = 512, // Предел полезной нагрузки MQTT, байты
    MESSAGE_TRANSPORT_TOPIC_BYTES = 96 // Емкость имени темы с завершающим нулем, байты
};

typedef struct {
    const char *uri;          // Адрес брокера формата mqtts://host[:port]
    const char *client_id;    // Уникальный постоянный ID устройства
    const char *username;     // Имя учетной записи MQTT
    const char *password;     // Пароль учетной записи MQTT
    const char *inbox_topic;  // Разрешенная точная тема получения
    const char *outbox_topic; // Разрешенная точная тема отправки
    const char *ca_pem;      // PEM CA до остановки клиента либо NULL для пакета ESP-IDF
    bool (*hint)(const char *data, size_t size); // Быстрая обработка служебного сигнала, true при принятии
} MessageTransportConfig_t;

typedef struct {
    size_t size; // Число принятых байтов
    char data[MESSAGE_TRANSPORT_BYTES + 1]; // Принятые байты и завершающий ноль
} MessageTransportEvent_t;

typedef struct {
    bool online;                   // Брокер подтвердил подписку QoS 1
    uint32_t reconnect_generation; // Номер подтвержденной подписки после подключения
    uint32_t overflow_generation;  // Счетчик потерянных из-за переполнения входящих пакетов
} MessageTransportStatus_t;

/* Вызывается одним сетевым владельцем после подтверждения времени для TLS. */
bool MessageTransport_Start(const MessageTransportConfig_t *config);
/* Останавливает соединение. Пока задача запускается, владелец повторяет запрос. */
bool MessageTransport_Stop(void);
/* Кладет событие в ограниченную очередь MQTT. Успех означает прием в очередь. */
bool MessageTransport_Publish(const char *data, size_t size);
/* Читает полное входящее событие без ожидания. */
bool MessageTransport_Next(MessageTransportEvent_t *event);
/* Счетчики отмечают необходимость сверки с серверным архивом. */
void MessageTransport_Status(MessageTransportStatus_t *status);
