#include "settings_backup.h"

#include <string.h>

enum {
    LEGACY_VERSION = 1,
    UTILITY_VERSION = 2,
    PALETTE_VERSION = 3,
    BACKUP_VERSION = 4,
    VERSION_OFFSET = 4,
    LENGTH_OFFSET = 6,
    CRC_OFFSET = 8,
    PAYLOAD_OFFSET = 12,
    PAYLOAD_BYTES = SETTINGS_BACKUP_BYTES - PAYLOAD_OFFSET
};

static const uint8_t magic[] = { 'P', 'B', 'K', '1' };

_Static_assert(SET_DND == 9 && COLOR_BACKGROUND == 3 && COLOR_BROWS == 4 && PET_COLOR_COUNT == 5 && PACE_COUNT == 3 &&
    ALARM_COUNT == 3 && PET_NAME_BYTES == 25 && SETTINGS_BACKUP_V2_BYTES == SETTINGS_BACKUP_LEGACY_BYTES + 2 &&
    SETTINGS_BACKUP_V3_BYTES == 118 && SETTINGS_BACKUP_BYTES == 142, "Backup fields");

static void PutLe(uint8_t *bytes, uint32_t value, unsigned size)
{
    for (unsigned index = 0; index < size; ++index)
        bytes[index] = (uint8_t)(value >> (index * 8));
}

static uint32_t GetLe(const uint8_t *bytes, unsigned size)
{
    uint32_t value = 0;
    for (unsigned index = 0; index < size; ++index)
        value |= (uint32_t)bytes[index] << (index * 8);
    return value;
}

/* CRC-32 IEEE: отраженный полином, начальное и финальное дополнение. */
static uint32_t BackupCrc(const uint8_t *bytes, size_t size)
{
    uint32_t crc = UINT32_MAX;
    for (size_t index = 0; index < size; ++index) {
        if (index >= CRC_OFFSET && index < PAYLOAD_OFFSET)
            continue;
        crc ^= bytes[index];
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1u) ? UINT32_C(0xedb88320) : 0u);
    }
    return ~crc;
}

/* Импорт проверяет весь снимок до его передачи приложению. */
static bool Valid(const Settings_t *settings)
{
    for (unsigned field = 0; field < SET_COUNT; ++field) {
        unsigned value = Setting_Value(settings, field);
        if (value < Setting_Min(field) || value > Setting_Max(field))
            return false;
    }
    for (unsigned index = 0; index < PET_COLOR_COUNT; ++index)
        if (Settings_Color(settings, index) > 0xffffffu)
            return false;
    for (unsigned index = 0; index < ALARM_COUNT; ++index) {
        AlarmConfig_t alarm = settings->alarms[index];
        AlarmConfig_t reminder = settings->reminders[index];
        uint32_t alarm_date = settings->alarm_dates[index];
        uint32_t reminder_date = settings->reminder_dates[index];
        if (!Alarm_Valid(alarm) || !Alarm_Valid(reminder) ||
            (alarm_date && (!alarm.enabled || alarm.days || !Alarm_DateValid(alarm_date))) ||
            (reminder_date && (!reminder.enabled || reminder.days || !Alarm_DateValid(reminder_date))))
            return false;
    }
    return settings->utility_flags == Settings_UtilityFlags(settings->utility_flags) &&
        (settings->clock_zone & (CLOCK_ZONE_AUTO - 1)) <= CLOCK_ZONE_MAX &&
        settings->night_start < NIGHT_DAY_MINUTES && settings->night_end < NIGHT_DAY_MINUTES &&
        Settings_PetNameValid(settings->pet_name);
}

/* Для обеих групп расписаний формат каждого слота состоит из пяти байтов. */
static uint8_t *PutAlarms(uint8_t *next, const AlarmConfig_t items[ALARM_COUNT])
{
    for (unsigned index = 0; index < ALARM_COUNT; ++index) {
        *next++ = items[index].hour;
        *next++ = items[index].minute;
        *next++ = items[index].days;
        *next++ = items[index].volume;
        *next++ = items[index].enabled;
    }
    return next;
}

static const uint8_t *GetAlarms(const uint8_t *next, AlarmConfig_t items[ALARM_COUNT])
{
    for (unsigned index = 0; index < ALARM_COUNT; ++index) {
        items[index].hour = *next++;
        items[index].minute = *next++;
        items[index].days = *next++;
        items[index].volume = *next++;
        items[index].enabled = *next++;
    }
    return next;
}

bool SettingsBackup_Encode(const Settings_t *settings, uint8_t bytes[SETTINGS_BACKUP_BYTES])
{
    if (!settings || !bytes || !Valid(settings))
        return false;

    memcpy(bytes, magic, sizeof(magic));
    PutLe(bytes + VERSION_OFFSET, BACKUP_VERSION, 2);
    PutLe(bytes + LENGTH_OFFSET, PAYLOAD_BYTES, 2);
    uint8_t *next = bytes + PAYLOAD_OFFSET;
    for (unsigned field = 0; field < SET_DND; ++field, next += 2)
        PutLe(next, settings->values[field], 2);
    for (unsigned index = 0; index < COLOR_BACKGROUND; ++index, next += 4)
        PutLe(next, settings->colors[index], 4);
    for (unsigned index = 0; index < PACE_COUNT; ++index, next += 2)
        PutLe(next, settings->pace[index], 2);
    next = PutAlarms(next, settings->alarms);
    next = PutAlarms(next, settings->reminders);
    *next++ = settings->dnd;
    *next++ = settings->clock_zone;
    *next++ = settings->temperament;
    /* Хвост после имени содержит только нули, независимо от заполнения структуры. */
    memset(next, 0, PET_NAME_BYTES);
    memcpy(next, settings->pet_name, strlen(settings->pet_name));
    next += PET_NAME_BYTES;
    PutLe(next, settings->night_start, 2);
    PutLe(next + 2, settings->night_end, 2);
    PutLe(next + 4, settings->utility_flags, 2);
    Settings_EncodeExtraColors(settings, bytes + SETTINGS_BACKUP_V2_BYTES);
    next = bytes + SETTINGS_BACKUP_V3_BYTES;
    for (unsigned index = 0; index < ALARM_COUNT; ++index, next += 4)
        PutLe(next, settings->alarm_dates[index], 4);
    for (unsigned index = 0; index < ALARM_COUNT; ++index, next += 4)
        PutLe(next, settings->reminder_dates[index], 4);
    PutLe(bytes + CRC_OFFSET, BackupCrc(bytes, SETTINGS_BACKUP_BYTES), 4);
    return true;
}

bool SettingsBackup_Decode(Settings_t *settings, const uint8_t *bytes, size_t size)
{
    if (!settings || !bytes ||
        (size != SETTINGS_BACKUP_BYTES && size != SETTINGS_BACKUP_V3_BYTES &&
        size != SETTINGS_BACKUP_V2_BYTES && size != SETTINGS_BACKUP_LEGACY_BYTES) ||
        memcmp(bytes, magic, sizeof(magic)))
        return false;
    unsigned version = size == SETTINGS_BACKUP_BYTES ? BACKUP_VERSION :
        (size == SETTINGS_BACKUP_V3_BYTES ? PALETTE_VERSION :
        (size == SETTINGS_BACKUP_V2_BYTES ? UTILITY_VERSION : LEGACY_VERSION));
    if (GetLe(bytes + VERSION_OFFSET, 2) != version ||
        GetLe(bytes + LENGTH_OFFSET, 2) != size - PAYLOAD_OFFSET ||
        GetLe(bytes + CRC_OFFSET, 4) != BackupCrc(bytes, size))
        return false;

    /* Активная версия NVS берется из приложения независимо от версии файла. */
    Settings_t candidate;
    Settings_Decode(&candidate, NULL, 0);
    const uint8_t *next = bytes + PAYLOAD_OFFSET;
    for (unsigned field = 0; field < SET_DND; ++field, next += 2)
        candidate.values[field] = (uint16_t)GetLe(next, 2);
    for (unsigned index = 0; index < COLOR_BACKGROUND; ++index, next += 4)
        candidate.colors[index] = GetLe(next, 4);
    for (unsigned index = 0; index < PACE_COUNT; ++index, next += 2)
        candidate.pace[index] = (uint16_t)GetLe(next, 2);
    next = GetAlarms(next, candidate.alarms);
    next = GetAlarms(next, candidate.reminders);
    candidate.dnd = *next++;
    candidate.clock_zone = *next++;
    candidate.temperament = *next++;
    memcpy(candidate.pet_name, next, PET_NAME_BYTES);
    next += PET_NAME_BYTES;
    candidate.night_start = (uint16_t)GetLe(next, 2);
    candidate.night_end = (uint16_t)GetLe(next + 2, 2);
    if (version >= UTILITY_VERSION)
        candidate.utility_flags = (uint16_t)GetLe(next + 4, 2);
    if (version >= PALETTE_VERSION)
        Settings_DecodeExtraColors(&candidate, bytes + SETTINGS_BACKUP_V2_BYTES);
    else
        candidate.brows = candidate.colors[COLOR_EXPRESSION];
    if (version == BACKUP_VERSION) {
        next = bytes + SETTINGS_BACKUP_V3_BYTES;
        for (unsigned index = 0; index < ALARM_COUNT; ++index, next += 4)
            candidate.alarm_dates[index] = GetLe(next, 4);
        for (unsigned index = 0; index < ALARM_COUNT; ++index, next += 4)
            candidate.reminder_dates[index] = GetLe(next, 4);
    }
    if (!Valid(&candidate))
        return false;
    /* Все байты имени после завершающего нуля определены форматом. */
    for (size_t index = strlen(candidate.pet_name) + 1; index < PET_NAME_BYTES; ++index)
        if (candidate.pet_name[index])
            return false;
    *settings = candidate;
    return true;
}
