#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

enum { ALARM_COUNT = 20, REMINDER_COUNT = 3, ALARM_DAYS = 7, ALARM_ALL_DAYS = (1 << ALARM_DAYS) - 1 };
enum { ALARM_SNOOZE_MS = 10 * 60000, ALARM_RING_MS = 60000 };

typedef struct {
    uint8_t hour;       // Часы, 0-23
    uint8_t minute;     // Минуты, 0-59
    uint8_t days;       // Биты tm_wday, 0 для разового сигнала
    uint8_t volume;     // Громкость сигнала, проценты
    uint8_t enabled;    // 1 при активном расписании
} AlarmConfig_t;

typedef struct {
    int32_t last_day[ALARM_COUNT];     // Дата последнего сигнала по номеру будильника
    int64_t snooze_ms[ALARM_COUNT];   // Монотонный срок отсрочки по номеру будильника, мс
    int64_t ring_until_ms;            // Монотонный срок остановки сигнала, мс
    uint32_t ringing;                 // По одному биту на звучащий будильник
} AlarmState_t;

/* Проверяет границы полей перед исполнением сохраненного расписания */
bool Alarm_Valid(AlarmConfig_t config);
/* Возвращает дату по часам устройства в виде ГГГГММДД либо 0 вне диапазона RTC. */
uint32_t Alarm_Date(const struct tm *date, bool tomorrow);
/* Проверяет календарную дату разового расписания. */
bool Alarm_DateValid(uint32_t date);
/* Проверяет, прошла ли назначенная минута календарного сигнала. */
bool Alarm_Expired(AlarmConfig_t config, uint32_t scheduled, const struct tm *date);
/* Возвращает биты новых сигналов по номеру будильника */
uint32_t Alarm_Update(AlarmState_t *state, const AlarmConfig_t *config,
    const uint32_t *dates, unsigned count, const struct tm *date, int64_t now);
/* Закрывает сигнал с возможностью повторить его через десять минут */
void Alarm_Acknowledge(AlarmState_t *state, int64_t now, bool snooze);
