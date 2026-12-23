#pragma once

#include "board/board.h"
#include "input/button.h"
#include "battery.h"

#include "app/settings.h"

typedef struct {
    struct tm date;         // Последняя достоверная дата RTC
    bool clock_valid;       // Достоверность даты
    Battery_t battery;      // Состояние питания и оценка заряда
    int battery_mv;         // Напряжение BAT_OUT, мВ, при ошибке -1
    int battery_min_mv, battery_max_mv; // Границы измерений BAT_OUT за секунду, мВ
    float chip_c;           // Температура кристалла, градусы C
    int clock_result;       // Результат записи RTC, 0 до первого запроса
    uint32_t settings_write; // Номер последней завершенной записи настроек
    bool storage_error;     // Ошибка сохранения параметров
    uint32_t restore_failed; // Номер последнего неудачного восстановления настроек
} Sensors_t;

typedef enum { MESSAGE_NVS_READ, MESSAGE_NVS_CURSOR, MESSAGE_NVS_REVOKE, MESSAGE_NVS_CLEAR, MESSAGE_NVS_SENT_CURSOR } MessageNvsAction_t;

typedef struct {
    MessageNvsAction_t action; // Операция с состоянием обмена
    uint32_t tag;              // Идентификатор пары без секретов
    uint64_t cursor;           // Последняя подтвержденная позиция на сервере
    uint64_t sent_cursor;      // Последняя сохраненная позиция исходящих
    bool revoked;              // Сохранённый запрос отвязки для этой пары
    bool stored;               // Чтение или запись прошли
} MessageNvs_t;

/* Восстанавливает сохраненные настройки до старта рабочих задач */
bool Services_LoadSettings(Settings_t *settings);
/* Явная отметка полного сброса требует очистки локального архива при старте. */
bool Services_HistoryResetPending(void);
/* Успешная очистка карты передает удаление отметки владельцу NVS. */
void Services_FinishHistoryReset(void);
/* Сообщает о первом знакомстве в подарочной сборке после чтения NVS. */
bool Services_WelcomePending(void);
/* Шаг знакомства хранится отдельно от отметки завершения. */
uint32_t Services_WelcomeRun(void);
unsigned Services_WelcomeProgress(void);
void Services_SaveWelcomeProgress(unsigned step, bool restart);
/* Отмечает завершение или пропуск знакомства, запись выполняет задача периферии. */
void Services_FinishWelcome(bool restart);
/* Готовит опрос кнопки и периферии */
bool Services_Init(Board_t *board);
/* Возвращает очередной распознанный жест BOOT */
ButtonEvent_t Services_Button(void);
#ifdef PETBOX_AUDIO_DIAG
bool Services_ProbeShortButton(void);
#endif
/* Передает завершающее значение всей группы параметров в NVS */
uint32_t Services_Save(const Settings_t *settings);
/* Передает подтвержденную копию для записи и перезапуска после успеха. */
bool Services_RestoreAndRestart(const Settings_t *settings, uint32_t request);
/* Передает календарь задаче шины */
bool Services_SetClock(struct tm date);
/* Сетевая задача передаёт операцию владельцу Flash со стеком во внутренней памяти. */
bool Services_MessageNvs(MessageNvs_t *state);
/* Выдает снимок измерений без обращения к I2C */
void Services_Read(Sensors_t *sensors);
/* Готовит последний отсчет сенсора для задачи графики */
bool Services_Touch(int *x, int *y, uint32_t *contact);
/* Сопоставляет монотонное время звукового блока с фронтом касания или BOOT */
bool Services_PressNear(uint32_t sample_ms);
