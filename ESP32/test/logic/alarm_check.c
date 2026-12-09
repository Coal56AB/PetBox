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
    assert(!Alarm_Update(&state, alarms, NULL, ALARM_COUNT, &date, 1000));
    date.tm_hour = 7;
    date.tm_min = 0;
    assert(!Alarm_Update(&state, alarms, NULL, ALARM_COUNT, NULL, 2000));
    assert(Alarm_Update(&state, alarms, NULL, ALARM_COUNT, &date, 2000) == 3 && state.ringing == 3);
    assert(!Alarm_Update(&state, alarms, NULL, ALARM_COUNT, &date, 3000));
    assert(!Alarm_Update(&state, alarms, NULL, ALARM_COUNT, &date, 2000 + ALARM_RING_MS - 1) && state.ringing == 3);
    assert(!Alarm_Update(&state, alarms, NULL, ALARM_COUNT, &date, 2000 + ALARM_RING_MS) && !state.ringing);
    ++date.tm_yday;
    ++date.tm_wday;
    assert(Alarm_Update(&state, alarms, NULL, ALARM_COUNT, &date, 86402000) == 1);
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
    assert(!Alarm_Update(&state, alarms, dates, ALARM_COUNT, &date, 1000));
    assert(!Alarm_Expired(alarms[0], dates[0], &date));

    date = (struct tm){ .tm_year = 127, .tm_mon = 0, .tm_mday = 1, .tm_hour = 9 };
    assert(Alarm_Update(&state, alarms, dates, ALARM_COUNT, &date, 86401000) == 1);
    assert(!Alarm_Update(&state, alarms, dates, ALARM_COUNT, &date, 86402000));
    assert(!Alarm_Expired(alarms[0], dates[0], &date));
    ++date.tm_min;
    assert(Alarm_Expired(alarms[0], dates[0], &date));
    ++date.tm_mday;
    ++date.tm_yday;
    date.tm_min = 0;
    assert(!Alarm_Update(&state, alarms, dates, ALARM_COUNT, &date, 172801000));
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
    assert(!Alarm_Update(&state, alarms, NULL, ALARM_COUNT, NULL, now + ALARM_SNOOZE_MS - 1));
    assert(Alarm_Update(&state, alarms, NULL, ALARM_COUNT, NULL, now + ALARM_SNOOZE_MS) == 5);
    assert(state.ringing == 5 && !state.snooze_ms[0] && !state.snooze_ms[2]);
    Alarm_Acknowledge(&state, now + ALARM_SNOOZE_MS, false);
    assert(!state.ringing);
    assert(!Alarm_Update(&state, alarms, NULL, ALARM_COUNT, NULL, now + ALARM_SNOOZE_MS * 2));
}

/* Миграция дает выключенные будильники, действующий формат хранит все поля */
static void Storage(void)
{
    Settings_t stored, restored;
    Settings_Decode(&stored, NULL, 0);
    AlarmConfig_t saved = { .hour = 23, .minute = 59, .days = 1u << 3, .volume = 75, .enabled = 1 };
    stored.alarms[1] = saved;
    stored.alarms[2] = (AlarmConfig_t){ .minute = 60, .enabled = 1 };
    uint8_t nvs[SETTINGS_NVS_BYTES]; // Основные настройки по смещению
    Settings_EncodeNvs(&stored, nvs);
    Settings_Decode(&restored, nvs, sizeof(nvs));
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
    assert(!stored.pet_male);
    stored.pet_male = true;

    uint8_t nvs[SETTINGS_NVS_BYTES];
    Settings_EncodeNvs(&stored, nvs);
    Settings_Decode(&restored, nvs, sizeof(nvs));
    assert(restored.alarms[0].enabled && restored.alarm_dates[0] == 20261205);
    assert(restored.reminders[2].enabled && restored.reminder_dates[2] == 20280229);
    assert(restored.pet_male);
    nvs[103] = 0;
    Settings_Decode(&restored, nvs, sizeof(nvs));
    assert(!restored.pet_male && restored.alarm_dates[0] == 20261205);

    uint8_t backup[SETTINGS_BACKUP_BYTES];
    assert(SettingsBackup_Encode(&stored, backup));
    assert(SettingsBackup_Decode(&restored, backup, sizeof(backup)));
    assert(restored.alarms[0].enabled && restored.alarm_dates[0] == 20261205);
    assert(restored.reminders[2].enabled && restored.reminder_dates[2] == 20280229);
    assert(restored.pet_male);

    stored.alarm_dates[0] = 20260229;
    Settings_EncodeNvs(&stored, nvs);
    Settings_Decode(&restored, nvs, sizeof(nvs));
    assert(!restored.alarms[0].enabled && !restored.alarm_dates[0]);
    assert(!SettingsBackup_Encode(&stored, backup));

    stored.version = 14;
    stored.clock_zone = CLOCK_ZONE_ZERO;
    stored.utility_flags = UTILITY_CLOCK_TEXT;
    Settings_EncodeNvs(&stored, nvs);
    nvs[0] = 14;
    Settings_Decode(&restored, nvs, 104);
    assert(restored.alarms[0].enabled && !restored.alarm_dates[0]);
    assert(restored.reminders[2].enabled && !restored.reminder_dates[2]);
    assert(!Setting_ClockAuto(&restored) && restored.utility_flags == UTILITY_CLOCK_TEXT);
    assert(!restored.pet_male);
}

/* Контрольная сумма старых копий после удаления новых полей. */
static void SetBackupVersion(uint8_t *backup, size_t size, uint8_t version)
{
    backup[4] = version;
    backup[6] = (uint8_t)(size - 12);
    backup[7] = (size - 12) >> 8;
    uint32_t crc = UINT32_MAX;
    for (size_t index = 0; index < size; ++index) {
        if (index >= 8 && index < 12)
            continue;
        crc ^= backup[index];
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1u) ? UINT32_C(0xedb88320) : 0u);
    }
    for (unsigned byte = 0; byte < 4; ++byte)
        backup[8 + byte] = (uint8_t)(~crc >> (8 * byte));
}

/* Длительности независимы, прежнее общее значение переходит в оба поля. */
static void ClockIntervalStorage(void)
{
    Settings_t stored, restored;
    Settings_Decode(&stored, NULL, 0);
    assert(!Settings_SetClockInterval(&stored, false, 4));
    assert(!Settings_SetClockInterval(&stored, true, 121));
    assert(!Settings_SetClockInterval(&stored, false, CLOCK_INTERVAL_MIN));
    assert(Settings_SetClockInterval(&stored, false, 23));
    assert(Settings_SetClockInterval(&stored, true, CLOCK_INTERVAL_MAX));
    stored.utility_flags = UTILITY_CLOCK_SLIDESHOW | (5u << UTILITY_CLOCK_PERIOD_SHIFT);
    stored.music_origin = MUSIC_ORIGIN_YANDEX;
    stored.alarms[0].enabled = 1;
    stored.alarm_dates[0] = 20261205;

    uint8_t nvs[SETTINGS_NVS_BYTES]; // Основные настройки по смещению
    Settings_EncodeNvs(&stored, nvs);
    Settings_Decode(&restored, nvs, sizeof(nvs));
    assert(Settings_ClockInterval(&restored, false) == 23);
    assert(Settings_ClockInterval(&restored, true) == 120);
    nvs[0] = 15;
    Settings_Decode(&restored, nvs, 128);
    assert(Settings_ClockInterval(&restored, false) == 45);
    assert(Settings_ClockInterval(&restored, true) == 45);
    assert(restored.utility_flags == stored.utility_flags && restored.music_origin == stored.music_origin);
    assert(restored.alarm_dates[0] == stored.alarm_dates[0]);

    uint8_t backup[SETTINGS_BACKUP_BYTES]; // Переносимый снимок по смещению
    assert(SettingsBackup_Encode(&stored, backup));
    assert(SettingsBackup_Decode(&restored, backup, sizeof(backup)));
    assert(Settings_ClockInterval(&restored, false) == 23);
    assert(Settings_ClockInterval(&restored, true) == 120);
    backup[SETTINGS_BACKUP_V4_BYTES] = 121;
    SetBackupVersion(backup, sizeof(backup), 6);
    assert(!SettingsBackup_Decode(&restored, backup, sizeof(backup)));
    SetBackupVersion(backup, SETTINGS_BACKUP_V4_BYTES, 4);
    assert(SettingsBackup_Decode(&restored, backup, SETTINGS_BACKUP_V4_BYTES));
    assert(Settings_ClockInterval(&restored, false) == 45);
    assert(Settings_ClockInterval(&restored, true) == 45);
    assert(restored.alarm_dates[0] == stored.alarm_dates[0]);
    SetBackupVersion(backup, SETTINGS_BACKUP_V3_BYTES, 3);
    assert(SettingsBackup_Decode(&restored, backup, SETTINGS_BACKUP_V3_BYTES));
    assert(Settings_ClockInterval(&restored, false) == 45);
    assert(Settings_ClockInterval(&restored, true) == 45);
    SetBackupVersion(backup, SETTINGS_BACKUP_V2_BYTES, 2);
    assert(SettingsBackup_Decode(&restored, backup, SETTINGS_BACKUP_V2_BYTES));
    assert(Settings_ClockInterval(&restored, false) == 45);
    assert(Settings_ClockInterval(&restored, true) == 45);
    SetBackupVersion(backup, SETTINGS_BACKUP_LEGACY_BYTES, 1);
    assert(SettingsBackup_Decode(&restored, backup, SETTINGS_BACKUP_LEGACY_BYTES));
    assert(Settings_ClockInterval(&restored, false) == CLOCK_INTERVAL_MIN);
    assert(Settings_ClockInterval(&restored, true) == CLOCK_INTERVAL_MIN);
}

/* Двадцатое расписание и отметка занятости проходят оба формата. */
static void ExpandedStorage(void)
{
    Settings_t stored, restored;
    Settings_Decode(&stored, NULL, 0);
    assert(stored.alarm_slots == 0);
    assert(Setting_Min(SET_SLEEP) == 0 && Setting_Max(SET_SLEEP) == 30);
    stored.values[SET_SLEEP] = 0;
    const unsigned last = ALARM_COUNT - 1;
    const uint32_t last_bit = UINT32_C(1) << last;
    stored.alarm_slots = 7u | last_bit;
    for (unsigned slot = 0; slot < SETTINGS_LEGACY_ALARM_COUNT; ++slot)
        stored.alarms[slot].hour = 10 + slot;
    stored.alarms[last] = (AlarmConfig_t){ .hour = 19, .minute = 15, .volume = 40, .enabled = 1 };
    stored.alarm_dates[last] = 20261206;
    stored.reminders[2] = (AlarmConfig_t){ .hour = 20, .minute = 25, .volume = 60, .enabled = 1 };
    stored.reminder_dates[2] = 20261207;

    uint8_t nvs[SETTINGS_NVS_BYTES]; // Основные настройки по смещению
    Settings_EncodeNvs(&stored, nvs);
    assert(nvs[0] == 17);
    Settings_Decode(&restored, nvs, sizeof(nvs));
    assert(!Setting_Value(&restored, SET_SLEEP));
    assert(restored.alarm_slots == stored.alarm_slots && restored.alarm_dates[last] == 20261206);
    assert(!memcmp(&restored.alarms[last], &stored.alarms[last], sizeof(AlarmConfig_t)));
    assert(restored.reminder_dates[2] == 20261207 && restored.reminders[2].hour == 20);
    nvs[sizeof(nvs) - 1] = UINT8_MAX;
    Settings_Decode(&restored, nvs, sizeof(nvs));
    assert(restored.alarm_slots == stored.alarm_slots);
    nvs[0] = 16;
    Settings_Decode(&restored, nvs, SETTINGS_NVS_V16_BYTES);
    assert(restored.alarm_slots == 7u && restored.alarm_dates[last] == 0);
    for (unsigned slot = 0; slot < SETTINGS_LEGACY_ALARM_COUNT; ++slot)
        assert(restored.alarms[slot].hour == stored.alarms[slot].hour);
    assert(restored.reminder_dates[2] == 20261207 && restored.reminders[2].hour == 20);

    uint8_t backup[SETTINGS_BACKUP_BYTES]; // Переносимый снимок по смещению
    assert(SettingsBackup_Encode(&stored, backup));
    assert(SettingsBackup_Decode(&restored, backup, sizeof(backup)));
    assert(!Setting_Value(&restored, SET_SLEEP));
    assert(restored.alarm_slots == stored.alarm_slots && restored.alarm_dates[last] == 20261206);
    assert(!memcmp(&restored.alarms[last], &stored.alarms[last], sizeof(AlarmConfig_t)));
    SetBackupVersion(backup, SETTINGS_BACKUP_V5_BYTES, 5);
    assert(SettingsBackup_Decode(&restored, backup, SETTINGS_BACKUP_V5_BYTES));
    assert(restored.alarm_slots == 7u && restored.alarm_dates[last] == 0);
    assert(restored.reminder_dates[2] == 20261207 && restored.reminders[2].hour == 20);
}

static void LastSlotSchedule(void)
{
    const unsigned last = ALARM_COUNT - 1;
    const uint32_t last_bit = UINT32_C(1) << last;
    AlarmState_t state = {0};
    AlarmConfig_t alarms[ALARM_COUNT] = {0};
    alarms[last] = (AlarmConfig_t){ .hour = 9, .volume = 40, .enabled = 1 };
    struct tm date = { .tm_year = 126, .tm_mon = 11, .tm_mday = 6, .tm_yday = 339, .tm_hour = 9 };
    assert(Alarm_Update(&state, alarms, NULL, ALARM_COUNT, &date, 1000) == last_bit);
    Alarm_Acknowledge(&state, 1700, true);
    assert(!state.ringing && state.snooze_ms[last] == 1700 + ALARM_SNOOZE_MS);
    assert(Alarm_Update(&state, alarms, NULL, ALARM_COUNT, &date, 1700 + ALARM_SNOOZE_MS) == last_bit);
}

int main(void)
{
    Schedule();
    DatedSchedule();
    Snooze();
    Storage();
    DatedStorage();
    ClockIntervalStorage();
    ExpandedStorage();
    LastSlotSchedule();
    puts("alarms: OK");
    return 0;
}
