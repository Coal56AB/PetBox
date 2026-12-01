#include "alarm.h"

bool Alarm_Valid(AlarmConfig_t config)
{
    return config.hour < 24 && config.minute < 60 && config.days <= ALARM_ALL_DAYS &&
        config.volume <= 100 && config.enabled <= 1;
}

uint8_t Alarm_Update(AlarmState_t *state, const AlarmConfig_t config[ALARM_COUNT], const struct tm *date, int64_t now)
{
    if (now >= state->ring_until_ms)
        state->ringing = 0;
    int32_t day = date ? date->tm_year * 512 + date->tm_yday : 0;
    uint8_t due = 0;

    /* Один будильник срабатывает по расписанию лишь однажды за дату */
    for (unsigned slot = 0; slot < ALARM_COUNT; ++slot) {
        const AlarmConfig_t *alarm = &config[slot];
        if (state->snooze_ms[slot] && now >= state->snooze_ms[slot]) {
            due |= 1u << slot;
            state->snooze_ms[slot] = 0;
        }
        if (date && alarm->enabled && state->last_day[slot] != day &&
            alarm->hour == date->tm_hour && alarm->minute == date->tm_min &&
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
