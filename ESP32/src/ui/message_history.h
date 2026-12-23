#pragma once

#include "app/message_archive.h"
#include "lvgl.h"
#include "network/message_service.h"

enum { MESSAGE_HISTORY_PAGE_COUNT = 4 }; // Число видимых записей истории
typedef enum { MESSAGE_HISTORY_LIST, MESSAGE_HISTORY_DETAIL, MESSAGE_HISTORY_TRANSITION } MessageHistoryView_t;

/* Вызывает только графический владелец. Действия передают команды приложению. */
void MessageHistory_Build(lv_obj_t *root, void (*new_message)(void),
    bool (*request_page)(MessageArchiveCursor_t before), void (*open)(const MessageArchiveEntry_t *),
    bool (*remove)(const char *id), bool (*consent)(bool), bool (*send_event)(MessageEvent_t));
/* Каждый вход открывает первую страницу доступного тома. */
void MessageHistory_Enter(int clock_offset_seconds);
/* Отмена записи возвращает к выбору способа отправки. */
void MessageHistory_ReturnToCompose(void);
/* Снимок карты меняет экран после завершения проверки microSD. */
void MessageHistory_Storage(bool checked, bool available);
/* Закрывает подтверждение и игнорирует запоздалые снимки. */
void MessageHistory_Leave(void);
/* Закрывает вложенный диалог, если он открыт. */
bool MessageHistory_Back(void);
/* Состояние раскрытия письма определяет момент учебной подсказки. */
MessageHistoryView_t MessageHistory_View(void);
/* Действия над открытой голосовой записью остаются у координатора. */
void MessageHistory_VoiceActions(void (*stop)(void), void (*reply)(void));
/* ID удерживается до закрытия открытой записи. */
const char *MessageHistory_VoiceId(void);
#ifdef PETBOX_AUDIO_DIAG
unsigned MessageHistory_PlayClicks(void);
#endif
/* Кадр показывает только состояние выбранной записи. */
void MessageHistory_Playback(bool playing, unsigned elapsed_ms, bool reply_available, const char *error);
/* Повторно читает показанную страницу после изменения архива. */
void MessageHistory_Refresh(void);
/* Обновляет вид открытых сообщений после загрузки цветного ресурса. */
void MessageHistory_UpdateEmoji(void);
/* Прокрутка захватывает вертикальный жест в пределах списка. */
bool MessageHistory_DragAt(int x, int y);
/* Видимая позиция конкретного сообщения для демонстрации касания. */
bool MessageHistory_WelcomeTarget(const char *id, lv_point_t *center);
/* Снимает метку после подтверждения чтения аудиозадачей. */
void MessageHistory_MarkRead(const char *id);
/* Передает результат чтения в порядке от новых к старым. */
void MessageHistory_Show(MessageArchiveCursor_t before, const MessageArchiveEntry_t *entries, size_t count,
    bool has_older);
/* Состояние пары обновляется независимо от чтения карты. */
void MessageHistory_Pair(MessagePairState_t pair);
/* Отмечает результат записи события в исходящие. */
void MessageHistory_EventResult(bool saved);
/* Сохраняет текущую страницу, если запрос чтения не завершился. */
void MessageHistory_Error(MessageArchiveCursor_t before);
