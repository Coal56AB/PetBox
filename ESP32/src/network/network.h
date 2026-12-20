#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NETWORK_SETUP_HOSTNAME "petbox"
#define NETWORK_SETUP_NAME NETWORK_SETUP_HOSTNAME ".local"
enum { NETWORK_SETUP_HOST_BYTES = 22 }; // Адрес страницы до завершающего нуля
enum { NETWORK_SETUP_QR_BYTES = 80 }; // Строка Wi-Fi или URL с завершающим нулём
enum { NETWORK_HOME_SLOTS = 3, NETWORK_HOME_SSID_BYTES = 33 }; // Число сетей и имя с завершающим нулем

typedef enum {
    NETWORK_ENABLE, NETWORK_DISABLE, NETWORK_BEGIN_SETUP, NETWORK_CANCEL_SETUP, NETWORK_FORGET,
    NETWORK_BEGIN_USB_SETUP, NETWORK_BEGIN_WELCOME_SETUP, NETWORK_SETUP_BROWSER_READY
} NetworkCommand_t;

typedef enum {
    NETWORK_OFF, NETWORK_NEEDS_SETUP, NETWORK_SETUP, NETWORK_CONNECTING,
    NETWORK_ONLINE, NETWORK_RETRY, NETWORK_ERROR
} NetworkPhase_t;

typedef struct {
    NetworkPhase_t phase; // Состояние радиосвязи
    bool initialized;    // Прочитана сохранённая конфигурация сети
    bool configured;     // Настройка подтвердилась получением адреса
    bool enabled;        // Подтвержденная сеть разрешена после перезапуска
    bool setup_active;     // Страница настройки доступна
    bool setup_connecting; // Владелец сети проверяет данные из браузера
    uint32_t setup_serial; // Номер последней принятой попытки подключения
    bool setup_failed;     // Последняя попытка настройки завершилась ошибкой
    bool setup_conflict;   // USB закрыт после совпадения с домашней сетью
    char home_ssid[33];     // Имя сохраненной домашней сети по позиции байта
    char home_networks[NETWORK_HOME_SLOTS][NETWORK_HOME_SSID_BYTES]; // Имена по номеру сети, байты UTF-8
    char home_ip[16];       // Адрес IPv4 станции по позиции символа
} NetworkStatus_t;

typedef struct {
    bool usb;        // Режим настройки по USB
    bool named;      // Временный интерфейс публикует локальное имя
    bool phone_connected; // К временной сети присоединился клиент
    char ssid[20];   // Имя временной точки, байты UTF-8 по позиции
    char key[13];    // Ключ временной точки, символы ASCII по позиции
    char host[NETWORK_SETUP_HOST_BYTES]; // Адрес страницы, пустая строка без серверного режима
} NetworkSetupInfo_t;

/* Выделяет очереди и запускает владельца сети после инициализации NVS */
bool Network_Init(void);
/* Передает команду без ожидания драйвера Wi-Fi */
bool Network_Request(NetworkCommand_t command);
/* Запрашивает перезапуск после закрытия портала и освобождения USB. */
void Network_Restart(void);
/* Передает состояние приема радио владельцу Wi-Fi без ожидания драйвера. */
void Network_RadioActive(bool active);
/* Обмен вопросом и WAV включает тот же быстрый профиль Wi-Fi. */
void Network_SpeechActive(bool active);
/* Передает данные одной сети из активного сеанса без ожидания драйвера. */
bool Network_SetupNetwork(unsigned slot, const char *ssid, const char *password, uint32_t *serial);
/* Копирует снимок состояния без учетных данных */
void Network_Status(NetworkStatus_t *status);
/* Копирует секреты активного сеанса для местного экрана настройки */
bool Network_SetupInfo(NetworkSetupInfo_t *info);
/* Возвращает длину QR-строки: сначала Wi-Fi, затем адрес портала. */
int Network_SetupQr(const NetworkSetupInfo_t *info, const char *path, char *payload, size_t capacity);
