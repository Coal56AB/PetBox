#include "alarm.h"

bool Alarm_Valid(AlarmConfig_t config)
{
    return config.hour < 24 && config.minute < 60 && config.days <= ALARM_ALL_DAYS &&
        config.volume <= 100 && config.enabled <= 1;
}

/* Снимок RTC уже нормализован, ключ упорядочен по календарю. */
static uint32_t DateKey(const struct tm *date)
{
    return (uint32_t)((date->tm_year + 1900) * 10000 + (date->tm_mon + 1) * 100 + date->tm_mday);
}

/* Полдень исключает переход местного времени около полуночи. */
uint32_t Alarm_Date(const struct tm *date, bool tomorrow)
{
    if (!date || date->tm_year < 100 || date->tm_year > 199 || date->tm_mon < 0 ||
        date->tm_mon > 11 || date->tm_mday < 1 || date->tm_mday > 31)
        return 0;
    struct tm day = { .tm_year = date->tm_year, .tm_mon = date->tm_mon,
        .tm_mday = date->tm_mday, .tm_hour = 12, .tm_isdst = -1 };
    if (mktime(&day) == (time_t)-1 || day.tm_mday != date->tm_mday)
        return 0;
    if (tomorrow) {
        ++day.tm_mday;
        day.tm_isdst = -1;
        if (mktime(&day) == (time_t)-1 || day.tm_year > 199)
            return 0;
    }
    return DateKey(&day);
}

bool Alarm_DateValid(uint32_t date)
{
    if (date < 20000101 || date > 20991231)
        return false;
    struct tm day = { .tm_year = (int)(date / 10000) - 1900,
        .tm_mon = (int)(date / 100 % 100) - 1, .tm_mday = (int)(date % 100) };
    return Alarm_Date(&day, false) == date;
}

bool Alarm_Expired(AlarmConfig_t config, uint32_t scheduled, const struct tm *date)
{
    if (!scheduled || !date)
        return false;
    uint32_t today = DateKey(date);
    return today > scheduled || (today == scheduled &&
        date->tm_hour * 60 + date->tm_min > config.hour * 60 + config.minute);
}

uint8_t Alarm_Update(AlarmState_t *state, const AlarmConfig_t config[ALARM_COUNT],
    const uint32_t dates[ALARM_COUNT], const struct tm *date, int64_t now)
{
    if (now >= state->ring_until_ms)
        state->ringing = 0;
    int32_t day = date ? date->tm_year * 512 + date->tm_yday : 0;
    uint32_t today = dates && date ? DateKey(date) : 0;
    uint8_t due = 0;

    /* Один будильник срабатывает по расписанию лишь однажды за дату */
    for (unsigned slot = 0; slot < ALARM_COUNT; ++slot) {
        const AlarmConfig_t *alarm = &config[slot];
        uint32_t scheduled = dates ? dates[slot] : 0;
        if (state->snooze_ms[slot] && now >= state->snooze_ms[slot]) {
            due |= 1u << slot;
            state->snooze_ms[slot] = 0;
        }
        if (date && alarm->enabled && state->last_day[slot] != day &&
            alarm->hour == date->tm_hour && alarm->minute == date->tm_min &&
            (!scheduled || scheduled == today) &&
            (!alarm->days || (alarm->days & (1u << date->tm_wday)))) {
            due |= 1u << slot;
            state->last_day[slot] = day;
            state->snooze_ms[slot] = 0;
        }
    }
    if (due) {
        state->ringing |= due;
        state->ring_until_ms = now + ALARM_RING_MS;
    }
    return due;
}

void Alarm_Acknowledge(AlarmState_t *state, int64_t now, bool snooze)
{
    if (snooze) {
        for (unsigned slot = 0; slot < ALARM_COUNT; ++slot)
            if (state->ringing & (1u << slot))
                state->snooze_ms[slot] = now + ALARM_SNOOZE_MS;
    }
    state->ringing = 0;
}
