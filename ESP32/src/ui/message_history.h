#pragma once

#include "app/message_archive.h"
#include "lvgl.h"
#include "network/message_service.h"

enum { MESSAGE_HISTORY_PAGE_COUNT = 4 }; // Число видимых записей истории

/* Вызывает только графический владелец. Действия передают команды приложению. */
void MessageHistory_Build(lv_obj_t *root, void (*new_message)(void),
    bool (*request_page)(uint64_t before), void (*open)(const MessageArchiveEntry_t *),
    bool (*remove)(const char *id), bool (*consent)(bool), bool (*send_event)(MessageEvent_t));
/* Каждый вход открывает первую страницу доступного тома. */
void MessageHistory_Enter(void);
/* Снимок карты меняет экран после завершения проверки microSD. */
void MessageHistory_Storage(bool checked, bool available);
/* Закрывает подтверждение и игнорирует запоздалые снимки. */
void MessageHistory_Leave(void);
/* Повторно читает показанную страницу после изменения архива. */
void MessageHistory_Refresh(void);
/* Передает результат чтения в порядке от новых к старым. */
void MessageHistory_Show(uint64_t before, const MessageArchiveEntry_t *entries, size_t count,
    bool has_older);
/* Состояние пары обновляется независимо от чтения карты. */
void MessageHistory_Pair(MessagePairState_t pair);
/* Отмечает результат записи события в исходящие. */
void MessageHistory_EventResult(bool saved);
/* Сохраняет текущую страницу, если запрос чтения не завершился. */
void MessageHistory_Error(uint64_t before);
