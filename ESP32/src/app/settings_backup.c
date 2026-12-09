#include "settings_backup.h"

#include <string.h>

enum {
    LEGACY_VERSION = 1,
    UTILITY_VERSION = 2,
    PALETTE_VERSION = 3,
    DATES_VERSION = 4,
    INTERVALS_VERSION = 5,
    BACKUP_VERSION = 6,
    VERSION_OFFSET = 4,
    LENGTH_OFFSET = 6,
    CRC_OFFSET = 8,
    PAYLOAD_OFFSET = 12,
    PAYLOAD_BYTES = SETTINGS_BACKUP_BYTES - PAYLOAD_OFFSET
};

/* Бит пола находится за пределами карты слотов и игнорируется прежними декодерами. */
#define BACKUP_PET_MALE (UINT32_C(1) << 31)
_Static_assert(ALARM_COUNT < 31, "Backup gender overlaps alarm slots");

static const uint8_t magic[] = { 'P', 'B', 'K', '1' };

_Static_assert(SET_DND == 9 && COLOR_BACKGROUND == 3 && COLOR_BROWS == 4 && PET_COLOR_COUNT == 5 && PACE_COUNT == 3 &&
    SETTINGS_LEGACY_ALARM_COUNT == 3 && REMINDER_COUNT == 3 && PET_NAME_BYTES == 25 && SETTINGS_BACKUP_V2_BYTES == SETTINGS_BACKUP_LEGACY_BYTES + 2 &&
    SETTINGS_BACKUP_V3_BYTES == 118 && SETTINGS_BACKUP_V4_BYTES == 142 &&
    SETTINGS_BACKUP_V5_BYTES == 144 && SETTINGS_BACKUP_BYTES == 301, "Backup fields");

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

/* Дата задаёт разовый включенный сигнал без дней недели. */
static bool ValidSchedule(AlarmConfig_t config, uint32_t date)
{
    return Alarm_Valid(config) && (!date || (config.enabled && !config.days && Alarm_DateValid(date)));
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
    for (unsigned index = 0; index < ALARM_COUNT; ++index)
        if (!ValidSchedule(settings->alarms[index], settings->alarm_dates[index]))
            return false;
    for (unsigned index = 0; index < REMINDER_COUNT; ++index)
        if (!ValidSchedule(settings->reminders[index], settings->reminder_dates[index]))
            return false;
    return settings->utility_flags == Settings_UtilityFlags(settings->utility_flags) &&
        settings->clock_interval[0] == Settings_ClockInterval(settings, false) &&
        settings->clock_interval[1] == Settings_ClockInterval(settings, true) &&
        (settings->clock_zone & (CLOCK_ZONE_AUTO - 1)) <= CLOCK_ZONE_MAX &&
        settings->night_start < NIGHT_DAY_MINUTES && settings->night_end < NIGHT_DAY_MINUTES &&
        Settings_PetNameValid(settings->pet_name);
}

/* Для обеих групп расписаний формат каждого слота состоит из пяти байтов. */
static uint8_t *PutAlarms(uint8_t *next, const AlarmConfig_t *items, unsigned count)
{
    for (unsigned index = 0; index < count; ++index) {
        *next++ = items[index].hour;
        *next++ = items[index].minute;
        *next++ = items[index].days;
        *next++ = items[index].volume;
        *next++ = items[index].enabled;
    }
    return next;
}

static const uint8_t *GetAlarms(const uint8_t *next, AlarmConfig_t *items, unsigned count)
{
    for (unsigned index = 0; index < count; ++index) {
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
    next = PutAlarms(next, settings->alarms, SETTINGS_LEGACY_ALARM_COUNT);
    next = PutAlarms(next, settings->reminders, REMINDER_COUNT);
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
    for (unsigned index = 0; index < SETTINGS_LEGACY_ALARM_COUNT; ++index, next += 4)
        PutLe(next, settings->alarm_dates[index], 4);
    for (unsigned index = 0; index < REMINDER_COUNT; ++index, next += 4)
        PutLe(next, settings->reminder_dates[index], 4);
    *next++ = Settings_ClockInterval(settings, false);
    *next++ = Settings_ClockInterval(settings, true);
    for (unsigned slot = SETTINGS_LEGACY_ALARM_COUNT; slot < ALARM_COUNT; ++slot) {
        next = PutAlarms(next, &settings->alarms[slot], 1);
        PutLe(next, settings->alarm_dates[slot], 4);
        next += 4;
    }
    uint32_t slots = settings->alarm_slots & ((UINT32_C(1) << ALARM_COUNT) - 1);
    PutLe(next, slots | (settings->pet_male ? BACKUP_PET_MALE : 0), 4);
    PutLe(bytes + CRC_OFFSET, BackupCrc(bytes, SETTINGS_BACKUP_BYTES), 4);
    return true;
}

bool SettingsBackup_Decode(Settings_t *settings, const uint8_t *bytes, size_t size)
{
    if (!settings || !bytes ||
        (size != SETTINGS_BACKUP_BYTES && size != SETTINGS_BACKUP_V5_BYTES && size != SETTINGS_BACKUP_V4_BYTES && size != SETTINGS_BACKUP_V3_BYTES &&
        size != SETTINGS_BACKUP_V2_BYTES && size != SETTINGS_BACKUP_LEGACY_BYTES) ||
        memcmp(bytes, magic, sizeof(magic)))
        return false;
    unsigned version = size == SETTINGS_BACKUP_BYTES ? BACKUP_VERSION :
        size == SETTINGS_BACKUP_V5_BYTES ? INTERVALS_VERSION :
        size == SETTINGS_BACKUP_V4_BYTES ? DATES_VERSION :
        size == SETTINGS_BACKUP_V3_BYTES ? PALETTE_VERSION :
        size == SETTINGS_BACKUP_V2_BYTES ? UTILITY_VERSION : LEGACY_VERSION;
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
    next = GetAlarms(next, candidate.alarms, SETTINGS_LEGACY_ALARM_COUNT);
    next = GetAlarms(next, candidate.reminders, REMINDER_COUNT);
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
    if (version >= DATES_VERSION) {
        next = bytes + SETTINGS_BACKUP_V3_BYTES;
        for (unsigned index = 0; index < SETTINGS_LEGACY_ALARM_COUNT; ++index, next += 4)
            candidate.alarm_dates[index] = GetLe(next, 4);
        for (unsigned index = 0; index < REMINDER_COUNT; ++index, next += 4)
            candidate.reminder_dates[index] = GetLe(next, 4);
    }
    if (version >= INTERVALS_VERSION) {
        candidate.clock_interval[0] = *next++;
        candidate.clock_interval[1] = *next++;
    } else {
        /* Общая длительность предыдущих версий действует для обоих видов. */
        candidate.clock_interval[0] = 0;
        candidate.clock_interval[0] = Settings_ClockInterval(&candidate, false);
        candidate.clock_interval[1] = candidate.clock_interval[0];
    }
    if (version == BACKUP_VERSION) {
        for (unsigned slot = SETTINGS_LEGACY_ALARM_COUNT; slot < ALARM_COUNT; ++slot) {
            next = GetAlarms(next, &candidate.alarms[slot], 1);
            candidate.alarm_dates[slot] = GetLe(next, 4);
            next += 4;
        }
        uint32_t slots = GetLe(next, 4);
        candidate.alarm_slots = slots & ((UINT32_C(1) << ALARM_COUNT) - 1);
        candidate.pet_male = (slots & BACKUP_PET_MALE) != 0;
    } else
        candidate.alarm_slots = (UINT32_C(1) << SETTINGS_LEGACY_ALARM_COUNT) - 1;
    if (!Valid(&candidate))
        return false;
    /* Все байты имени после завершающего нуля определены форматом. */
    for (size_t index = strlen(candidate.pet_name) + 1; index < PET_NAME_BYTES; ++index)
        if (candidate.pet_name[index])
            return false;
    *settings = candidate;
    return true;
}
