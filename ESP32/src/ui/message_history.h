#pragma once

#include "app/message_archive.h"
#include "lvgl.h"

enum { MESSAGE_HISTORY_PAGE_COUNT = 4 }; // Число видимых записей истории

typedef enum {
    MESSAGE_HISTORY_PAIR_NONE,
    MESSAGE_HISTORY_PAIR_CONFIGURED,
    MESSAGE_HISTORY_PAIR_ONLINE
} MessageHistoryPair_t;

/* Вызывает только графический владелец. Действия передают команды приложению. */
void MessageHistory_Build(lv_obj_t *root, void (*new_message)(void),
    bool (*request_page)(uint64_t before), void (*open)(const MessageArchiveEntry_t *),
    bool (*remove)(const char *id));
/* Каждый вход открывает первую страницу. */
void MessageHistory_Enter(void);
/* Закрывает подтверждение и игнорирует запоздалые снимки. */
void MessageHistory_Leave(void);
/* Повторно читает показанную страницу после изменения архива. */
void MessageHistory_Refresh(void);
/* Передает результат чтения в порядке от новых к старым. */
void MessageHistory_Show(uint64_t before, const MessageArchiveEntry_t *entries, size_t count,
    bool has_older, MessageHistoryPair_t pair);
/* Сохраняет текущую страницу, если запрос чтения не завершился. */
void MessageHistory_Error(uint64_t before);
