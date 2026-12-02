#include "app/alarm.h"
#include "app/settings.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

/* Расписание учитывает совпавшие сигналы, день недели и одно срабатывание за дату */
static void Schedule(void)
{
    AlarmState_t state = {0};
    AlarmConfig_t alarms[ALARM_COUNT] = {
        { .hour = 7, .enabled = 1 },
        { .hour = 7, .days = 1 << 2, .enabled = 1 },
        { .hour = 7, .days = 1 << 0, .enabled = 1 }
    };
    struct tm date = { .tm_year = 126, .tm_yday = 334, .tm_wday = 2, .tm_hour = 6, .tm_min = 59 };
    assert(!Alarm_Update(&state, alarms, &date, 1000));
    date.tm_hour = 7;
    date.tm_min = 0;
    assert(!Alarm_Update(&state, alarms, NULL, 2000));
    assert(Alarm_Update(&state, alarms, &date, 2000) == 3 && state.ringing == 3);
    assert(!Alarm_Update(&state, alarms, &date, 3000));
    assert(!Alarm_Update(&state, alarms, &date, 2000 + ALARM_RING_MS - 1) && state.ringing == 3);
    assert(!Alarm_Update(&state, alarms, &date, 2000 + ALARM_RING_MS) && !state.ringing);
    ++date.tm_yday;
    ++date.tm_wday;
    assert(Alarm_Update(&state, alarms, &date, 86402000) == 1);
}

/* Отсрочка идет по монотонному времени даже при переводе часов */
static void Snooze(void)
{
    AlarmState_t state = { .ringing = 5 };
    AlarmConfig_t alarms[ALARM_COUNT] = {0};
    int64_t now = 1500;
    Alarm_Acknowledge(&state, now, true);
    assert(!state.ringing);
    assert(!Alarm_Update(&state, alarms, NULL, now + ALARM_SNOOZE_MS - 1));
    assert(Alarm_Update(&state, alarms, NULL, now + ALARM_SNOOZE_MS) == 5);
    assert(state.ringing == 5 && !state.snooze_ms[0] && !state.snooze_ms[2]);
    Alarm_Acknowledge(&state, now + ALARM_SNOOZE_MS, false);
    assert(!state.ringing);
    assert(!Alarm_Update(&state, alarms, NULL, now + ALARM_SNOOZE_MS * 2));
}

/* Миграция дает выключенные будильники, действующий формат хранит все поля */
static void Storage(void)
{
    Settings_t stored, restored;
    Settings_Decode(&stored, NULL, 0);
    AlarmConfig_t saved = { .hour = 23, .minute = 59, .days = 1u << 3, .volume = 75, .enabled = 1 };
    stored.alarms[1] = saved;
    stored.alarms[2] = (AlarmConfig_t){ .minute = 60, .enabled = 1 };
    Settings_Decode(&restored, &stored, SETTINGS_NVS_BYTES);
    assert(!memcmp(&restored.alarms[1], &saved, sizeof(saved)));
    assert(restored.alarms[2].hour == 7 && !restored.alarms[2].enabled);

    stored.version = 6;
    Settings_Decode(&restored, &stored, offsetof(Settings_t, alarms));
    assert(restored.alarms[1].hour == 7 && restored.alarms[1].volume == 65 && !restored.alarms[1].enabled);
}

int main(void)
{
    Schedule();
    Snooze();
    Storage();
    puts("alarms: OK");
    return 0;
}
