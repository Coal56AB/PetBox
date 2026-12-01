#pragma once

#include "app.h"
#include "lvgl.h"

/* Добавляет редактор и уведомление на лице */
void AlarmScreen_Build(lv_obj_t *screen, App_t *app, void (*close)(void));
void AlarmScreen_BuildNotice(lv_obj_t *face, App_t *app);
/* Добавляет плашку напоминания на верхний слой */
void AlarmScreen_BuildReminder(lv_obj_t *layer);
/* Начинает редактирование с действующих расписаний */
void AlarmScreen_Open(void);
/* Показывает уведомление только во время активного сигнала */
void AlarmScreen_Notice(void);
/* Показывает плашку по битам номеров напоминаний, ноль скрывает ее */
void AlarmScreen_Reminder(unsigned mask);
