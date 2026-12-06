#pragma once

#include "app.h"
#include "lvgl.h"

/* Добавляет список и редактор. Общий распознаватель разрешает только нажатия. */
void AlarmScreen_Build(lv_obj_t *screen, App_t *app, bool (*allow_click)(void));
void AlarmScreen_BuildNotice(lv_obj_t *face, App_t *app);
/* Добавляет плашку напоминания на верхний слой */
void AlarmScreen_BuildReminder(lv_obj_t *layer);
/* Начинает редактирование с действующих расписаний */
void AlarmScreen_Open(void);
/* Возвращает управление часам, когда список уже открыт. */
bool AlarmScreen_Back(void);
/* Начальная точка контакта определяет владельца движения. */
bool AlarmScreen_DragAt(int x, int y, bool horizontal);
/* Касание вне ползунка завершает проверку громкости. */
void AlarmScreen_PointerDown(int x, int y);
/* Показывает уведомление только во время активного сигнала */
void AlarmScreen_Notice(void);
/* Показывает плашку по битам номеров напоминаний, ноль скрывает ее */
void AlarmScreen_Reminder(unsigned mask);
