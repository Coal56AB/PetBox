#include "app/alarm.h"
#include "app/settings.h"
#include "app/settings_backup.h"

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
    assert(!Alarm_Update(&state, alarms, NULL, &date, 1000));
    date.tm_hour = 7;
    date.tm_min = 0;
    assert(!Alarm_Update(&state, alarms, NULL, NULL, 2000));
    assert(Alarm_Update(&state, alarms, NULL, &date, 2000) == 3 && state.ringing == 3);
    assert(!Alarm_Update(&state, alarms, NULL, &date, 3000));
    assert(!Alarm_Update(&state, alarms, NULL, &date, 2000 + ALARM_RING_MS - 1) && state.ringing == 3);
    assert(!Alarm_Update(&state, alarms, NULL, &date, 2000 + ALARM_RING_MS) && !state.ringing);
    ++date.tm_yday;
    ++date.tm_wday;
    assert(Alarm_Update(&state, alarms, NULL, &date, 86402000) == 1);
}

/* Календарный сигнал ждет указанной даты, включая смену года и високосный день. */
static void DatedSchedule(void)
{
    AlarmState_t state = {0};
    AlarmConfig_t alarms[ALARM_COUNT] = { { .hour = 9, .enabled = 1 } };
    struct tm date = { .tm_year = 126, .tm_mon = 11, .tm_mday = 31, .tm_yday = 364, .tm_hour = 9 };
    uint32_t dates[ALARM_COUNT] = { Alarm_Date(&date, true) };
    assert(dates[0] == 20270101);
    assert(Alarm_DateValid(20000229) && !Alarm_DateValid(20260229) && !Alarm_DateValid(20260431));
    assert(!Alarm_Update(&state, alarms, dates, &date, 1000));
    assert(!Alarm_Expired(alarms[0], dates[0], &date));

    date = (struct tm){ .tm_year = 127, .tm_mon = 0, .tm_mday = 1, .tm_hour = 9 };
    assert(Alarm_Update(&state, alarms, dates, &date, 86401000) == 1);
    assert(!Alarm_Update(&state, alarms, dates, &date, 86402000));
    assert(!Alarm_Expired(alarms[0], dates[0], &date));
    ++date.tm_min;
    assert(Alarm_Expired(alarms[0], dates[0], &date));
    ++date.tm_mday;
    ++date.tm_yday;
    date.tm_min = 0;
    assert(!Alarm_Update(&state, alarms, dates, &date, 172801000));
    assert(Alarm_Expired(alarms[0], dates[0], &date));
    assert(!Alarm_Expired(alarms[0], dates[0], NULL));
}

/* Отсрочка идет по монотонному времени даже при переводе часов */
static void Snooze(void)
{
    AlarmState_t state = { .ringing = 5 };
    AlarmConfig_t alarms[ALARM_COUNT] = {0};
    int64_t now = 1500;
    Alarm_Acknowledge(&state, now, true);
    assert(!state.ringing);
    assert(!Alarm_Update(&state, alarms, NULL, NULL, now + ALARM_SNOOZE_MS - 1));
    assert(Alarm_Update(&state, alarms, NULL, NULL, now + ALARM_SNOOZE_MS) == 5);
    assert(state.ringing == 5 && !state.snooze_ms[0] && !state.snooze_ms[2]);
    Alarm_Acknowledge(&state, now + ALARM_SNOOZE_MS, false);
    assert(!state.ringing);
    assert(!Alarm_Update(&state, alarms, NULL, NULL, now + ALARM_SNOOZE_MS * 2));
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

/* Даты переживают NVS и переносимую копию, старый снимок восстанавливается без дат. */
static void DatedStorage(void)
{
    Settings_t stored, restored;
    Settings_Decode(&stored, NULL, 0);
    stored.alarms[0].enabled = 1;
    stored.reminders[2].enabled = 1;
    stored.alarm_dates[0] = 20261205;
    stored.reminder_dates[2] = 20280229;

    uint8_t nvs[SETTINGS_NVS_BYTES];
    Settings_EncodeNvs(&stored, nvs);
    Settings_Decode(&restored, nvs, sizeof(nvs));
    assert(restored.alarms[0].enabled && restored.alarm_dates[0] == 20261205);
    assert(restored.reminders[2].enabled && restored.reminder_dates[2] == 20280229);

    uint8_t backup[SETTINGS_BACKUP_BYTES];
    assert(SettingsBackup_Encode(&stored, backup));
    assert(SettingsBackup_Decode(&restored, backup, sizeof(backup)));
    assert(restored.alarms[0].enabled && restored.alarm_dates[0] == 20261205);
    assert(restored.reminders[2].enabled && restored.reminder_dates[2] == 20280229);

    stored.alarm_dates[0] = 20260229;
    Settings_EncodeNvs(&stored, nvs);
    Settings_Decode(&restored, nvs, sizeof(nvs));
    assert(!restored.alarms[0].enabled && !restored.alarm_dates[0]);
    assert(!SettingsBackup_Encode(&stored, backup));

    stored.version = 14;
    stored.clock_zone = CLOCK_ZONE_ZERO;
    stored.utility_flags = UTILITY_CLOCK_TEXT;
    Settings_Decode(&restored, &stored, offsetof(Settings_t, alarm_dates));
    assert(restored.alarms[0].enabled && !restored.alarm_dates[0]);
    assert(restored.reminders[2].enabled && !restored.reminder_dates[2]);
    assert(!Setting_ClockAuto(&restored) && restored.utility_flags == UTILITY_CLOCK_TEXT);
}

int main(void)
{
    Schedule();
    DatedSchedule();
    Snooze();
    Storage();
    DatedStorage();
    puts("alarms: OK");
    return 0;
}
