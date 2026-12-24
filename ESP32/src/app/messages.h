#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "audio/speech_message.h"

#ifdef PETBOX_FACE_GIFT
#define GIFT_GREETING "С новым годом! 🎉🎉🎉"
#endif

enum {
    MESSAGE_ID_BYTES = 37, // Емкость идентификатора с завершающим нулем, байты
    MESSAGE_TEXT_BYTES = 97, // Емкость короткого текста с завершающим нулем, байты
    MESSAGES_CAPACITY = 8, // Емкость временного списка, сообщения
    MESSAGE_ARCHIVE_RESERVE = 2 // Места для выбранной записи архива и предыдущей цели повтора
};

typedef enum {
    MESSAGE_ACCEPTED, MESSAGE_DUPLICATE, MESSAGE_FULL, MESSAGE_INVALID
} MessageReceive_t;

typedef enum { MESSAGE_EVENT_NONE = -1, MESSAGE_EVENT_HEART, MESSAGE_EVENT_HUG, MESSAGE_EVENT_FLOWER, MESSAGE_EVENT_KISS } MessageEvent_t;

/* Короткое событие передается как текстовое пожелание. */
const char *Messages_EventText(MessageEvent_t event);

typedef struct {
    char id[MESSAGE_ID_BYTES];        // Байты ID сообщения
    char sender_id[MESSAGE_ID_BYTES]; // Байты ID отправителя для ответа
    char audio_id[MESSAGE_ID_BYTES];  // Байты ID аудио либо пустая строка
    char text[MESSAGE_TEXT_BYTES];    // Байты короткого текста UTF-8 либо пустая строка
    SpeechMessageKind_t type;        // Обычное сообщение или пожелание
    int64_t created_at;               // Объявленное время UTC, секунды, либо 0
    uint32_t duration_ms;             // Длительность аудио, мс, либо 0
    bool heard;                       // Подтверждено полное прослушивание
    bool outgoing;                    // Сообщение отправлено владельцем
} Message_t;

/* Узнает штатную реакцию среди текстовых пожеланий, включая сохраненные ранее. */
MessageEvent_t Messages_Event(const Message_t *entry);

typedef struct {
    Message_t entries[MESSAGES_CAPACITY + MESSAGE_ARCHIVE_RESERVE]; // Метаданные по порядку приема
    unsigned count;                      // Число принятых сообщений
    unsigned current;                    // Позиция воспроизводимого сообщения плюс 1, либо 0
    unsigned last;                       // Позиция последнего полностью прослушанного плюс 1, либо 0
    uint32_t attempt;                    // Номер последнего запуска проигрывателя, 0 до первого запуска
    bool archive_overflow;                // Текущая запись заняла резерв, пока прослушивание не завершилось
} Messages_t;

/* Проверяет границы и алфавит идентификатора. */
bool Messages_ValidId(const char id[MESSAGE_ID_BYTES], bool empty_allowed);
/* Имя вложения сохраняет различие регистра ID на FAT. */
bool Messages_AudioPath(char *path, size_t capacity, const char *directory, const char *id);
/* Проверяет метаданные независимо от наличия сообщения в очереди. */
bool Messages_Validate(const Message_t *entry);
/* Добавляет новое сообщение. Нулевое состояние готово к приему. */
MessageReceive_t Messages_Receive(Messages_t *messages, const Message_t *entry);
/* Окно допускает вытеснение прослушанной записи, кроме цели повтора. */
bool Messages_CanReceive(const Messages_t *messages);
/* Возвращает первое непрослушанное сообщение вне текущего воспроизведения. */
const Message_t *Messages_Next(const Messages_t *messages);
/* Возвращает сообщение текущего воспроизведения либо NULL. */
const Message_t *Messages_Current(const Messages_t *messages);
/* Возвращает цель повтора и ответа либо NULL. */
const Message_t *Messages_Last(const Messages_t *messages);
/* Возвращает счетчик непрослушанных, включая текущее до завершения. */
unsigned Messages_Unheard(const Messages_t *messages);
/* Открывает указанное сообщение и возвращает номер попытки либо 0. */
uint32_t Messages_Start(Messages_t *messages, const char *id);
/* Открывает запись с карты, даже когда окно входящих заполнено. */
uint32_t Messages_StartArchive(Messages_t *messages, const Message_t *entry);
/* Останавливает подтвержденную попытку с сохранением прежнего статуса. */
bool Messages_Stop(Messages_t *messages, uint32_t attempt);
/* Отмечает прослушивание после подтверждения конца той же попытки. */
bool Messages_Finish(Messages_t *messages, uint32_t attempt);
/* Убирает из окна запись, уже удаленную с карты. */
void Messages_Forget(Messages_t *messages, const char *id);
