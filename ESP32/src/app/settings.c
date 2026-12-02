#include "settings.h"

#include <string.h>

const uint32_t pet_default_colors[PET_COLOR_COUNT] = {
    [COLOR_EYES] = 0xf3f2db, [COLOR_EXPRESSION] = 0x9fe5cd, [COLOR_CHEEKS] = 0xe7a49b
};

unsigned Setting_Value(const Settings_t *settings, Setting_t setting)
{
    if (setting == SET_DND)
        return settings->dnd;
    if (setting == SET_TEMPERAMENT)
        return settings->temperament;
    return settings->values[setting];
}

int Setting_ClockZone(const Settings_t *settings)
{
    return (settings->clock_zone & (CLOCK_ZONE_AUTO - 1)) - CLOCK_ZONE_ZERO;
}

bool Setting_ClockAuto(const Settings_t *settings)
{
    return (settings->clock_zone & CLOCK_ZONE_AUTO) != 0;
}

bool Setting_ClockZoneByCity(const Settings_t *settings)
{
    return !(settings->utility_flags & UTILITY_CLOCK_MANUAL_ZONE);
}

/* Непересекающиеся диапазоны сохраняют положительную ширину шкалы */
unsigned Setting_Min(Setting_t setting)
{
    static const unsigned minimum[SET_COUNT] = {
        [SET_LIGHT] = 5, [SET_SLEEP] = 1, [SET_EMPTY_MV] = 2800, [SET_FULL_MV] = 3800
    };
    return minimum[setting];
}

unsigned Setting_Max(Setting_t setting)
{
    static const unsigned maximum[SET_COUNT] = {
        [SET_LIGHT] = 100, [SET_VOLUME] = 100, [SET_SOUNDS] = 1, [SET_SENSE] = 100,
        [SET_SLEEP] = 30, [SET_EMPTY_MV] = 3700, [SET_FULL_MV] = 4300, [SET_MIC_FLIP] = 1, [SET_DETAIL] = 1,
        [SET_DND] = 1, [SET_TEMPERAMENT] = TEMPERAMENT_COUNT - 1
    };
    return maximum[setting];
}

/* Имя содержит русские и латинские буквы, цифры и одиночные пробелы между словами. */
bool Settings_PetNameValid(const char *name)
{
    if (!name)
        return false;

    const unsigned char *bytes = (const unsigned char *)name;
    unsigned chars = 0;
    bool previous_space = true;
    for (size_t index = 0; index < PET_NAME_BYTES; ++index) {
        unsigned byte = bytes[index];
        if (!byte)
            return !previous_space;
        if (++chars > PET_NAME_CHARS)
            return false;
        if (byte == ' ') {
            if (previous_space)
                return false;
            previous_space = true;
            continue;
        }
        previous_space = false;
        if ((byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') || (byte >= '0' && byte <= '9'))
            continue;

        /* Следующий байт завершает только допустимую русскую букву. */
        if ((byte != 0xd0 && byte != 0xd1) || index + 1 == PET_NAME_BYTES)
            return false;
        unsigned next = bytes[++index];
        if ((next & 0xc0) != 0x80)
            return false;
        unsigned letter = ((byte & 0x1f) << 6) | (next & 0x3f);
        if ((letter < 0x410 || letter > 0x44f) && letter != 0x401 && letter != 0x451)
            return false;
    }
    return false;
}

/* Начало входит в интервал, конец выключает ночь. Равные границы обозначают отключение. */
bool Settings_NightAt(const Settings_t *settings, int hour, int minute)
{
    unsigned start = settings->night_start, end = settings->night_end;
    if ((unsigned)hour >= 24 || (unsigned)minute >= 60 || start >= NIGHT_DAY_MINUTES ||
        end >= NIGHT_DAY_MINUTES || start == end)
        return false;
    unsigned now = (unsigned)hour * 60 + (unsigned)minute;
    return start < end ? now >= start && now < end : now >= start || now < end;
}

uint16_t Settings_UtilityFlags(uint16_t flags)
{
    const uint16_t timer_mode = flags & UTILITY_TIMER_MODE_MASK;
    if (timer_mode == UTILITY_TIMER_MODE_MASK)
        flags &= ~UTILITY_TIMER_MODE_MASK;
    return flags & UTILITY_MASK;
}

/* Версия 1 содержала байт версии и пять однобайтных параметров */
void Settings_Decode(Settings_t *settings, const void *blob, size_t size)
{
    *settings = (Settings_t){ .version = 14, .clock_zone = CLOCK_ZONE_ZERO | CLOCK_ZONE_AUTO, .pet_name = "Петбокс",
        .night_start = NIGHT_DEFAULT_START, .night_end = NIGHT_DEFAULT_END,
        .temperament = TEMPERAMENT_NORMAL, .values = {
        [SET_LIGHT] = 65, [SET_VOLUME] = 45, [SET_SOUNDS] = 1, [SET_SENSE] = 50,
        [SET_SLEEP] = 5, [SET_EMPTY_MV] = 3310, [SET_FULL_MV] = 4070 } };
    memcpy(settings->colors, pet_default_colors, sizeof(settings->colors));
    for (unsigned slot = 0; slot < ALARM_COUNT; ++slot) {
        settings->alarms[slot] = (AlarmConfig_t){ .hour = 7, .volume = 65 };
        settings->reminders[slot] = (AlarmConfig_t){ .hour = 12, .volume = 35 };
    }
    /* В версиях 4 и 5 два байта перед палитрой служили выравниванию, в версии 6 там хранится вид утилит */
    enum { LEGACY_V7_SIZE = 56, LEGACY_V8_TO_V10_SIZE = 72, LEGACY_V11_SIZE = 76, LEGACY_V12_SIZE = 100 };
    _Static_assert(offsetof(Settings_t, colors) == 20 && offsetof(Settings_t, pace) == 32 &&
        offsetof(Settings_t, utility_flags) == 38 &&
        offsetof(Settings_t, alarms) == 40 && offsetof(Settings_t, reminders) == 55 && offsetof(Settings_t, dnd) == 70 &&
        offsetof(Settings_t, clock_zone) == 71 && offsetof(Settings_t, temperament) == LEGACY_V8_TO_V10_SIZE &&
        offsetof(Settings_t, pet_name) == 73 && offsetof(Settings_t, night_start) == 98 &&
        offsetof(Settings_t, night_end) == 100 && sizeof(AlarmConfig_t) == 5 && sizeof(Settings_t) == 104, "NVS layout");
    Settings_t stored = {0};
    unsigned fields = 0;
    if (blob && (size == sizeof(stored) || size == LEGACY_V12_SIZE || size == LEGACY_V11_SIZE ||
        size == LEGACY_V8_TO_V10_SIZE || size == LEGACY_V7_SIZE)) {
        memcpy(&stored, blob, size);
        bool current = size == sizeof(stored) && stored.version == settings->version;
        bool has_night = current || (size == sizeof(stored) && stored.version == 13);
        bool has_pet_name = has_night || (size == LEGACY_V12_SIZE && stored.version == 12);
        bool has_temperament = has_pet_name || (size == LEGACY_V11_SIZE && stored.version == 11);
        bool legacy = size == LEGACY_V8_TO_V10_SIZE;
        bool has_clock_zone = has_temperament || (legacy && stored.version == 10);
        bool has_dnd = has_clock_zone || (legacy && stored.version == 9);
        bool has_reminders = has_dnd || (legacy && stored.version == 8);
        if (has_reminders || (size == LEGACY_V7_SIZE && stored.version == 7)) {
            fields = SET_DND;
            memcpy(settings->pace, stored.pace, sizeof(settings->pace));
            if (current)
                settings->utility_flags = Settings_UtilityFlags(stored.utility_flags);
            /* Хвост выравнивания версии 8 не задает режим тишины */
            if (has_dnd && stored.dnd <= Setting_Max(SET_DND))
                settings->dnd = stored.dnd;
            /* Версии 10-13 сохраняют смещение, при обновлении автовремя включено. */
            if (has_clock_zone && (stored.clock_zone & (CLOCK_ZONE_AUTO - 1)) <= CLOCK_ZONE_MAX)
                settings->clock_zone = stored.clock_zone |
                    (stored.version < settings->version ? CLOCK_ZONE_AUTO : 0);
            if (has_temperament && stored.temperament <= Setting_Max(SET_TEMPERAMENT))
                settings->temperament = stored.temperament;
            if (has_pet_name && Settings_PetNameValid(stored.pet_name)) {
                memset(settings->pet_name, 0, sizeof(settings->pet_name));
                memcpy(settings->pet_name, stored.pet_name, strlen(stored.pet_name));
            }
            /* Хвост выравнивания версии 12 не задает расписание ночи. */
            if (has_night && stored.night_start < NIGHT_DAY_MINUTES && stored.night_end < NIGHT_DAY_MINUTES) {
                settings->night_start = stored.night_start;
                settings->night_end = stored.night_end;
            }
            for (unsigned slot = 0; slot < ALARM_COUNT; ++slot) {
                if (Alarm_Valid(stored.alarms[slot]))
                    settings->alarms[slot] = stored.alarms[slot];
                /* Хвост выравнивания версии 7 не содержит полей напоминания */
                if (has_reminders && Alarm_Valid(stored.reminders[slot]))
                    settings->reminders[slot] = stored.reminders[slot];
            }
        }
    }
    else if (blob && size == offsetof(Settings_t, alarms)) {
        memcpy(&stored, blob, size);
        if (stored.version == 5 || stored.version == 6) {
            fields = stored.version == 5 ? SET_DETAIL : SET_DND;
            memcpy(settings->pace, stored.pace, sizeof(settings->pace));
        }
    }
    else if (size == offsetof(Settings_t, pace) && blob) {
        memcpy(&stored, blob, size);
        if (stored.version == 4)
            fields = SET_DETAIL;
    }
    else if (blob) {
        /* В версиях 2 и 3 перед палитрой находились семь 16-битных параметров */
        const size_t old_header = sizeof(uint16_t) * (1 + SET_MIC_FLIP);
        if (size == old_header || size == old_header + sizeof(settings->colors)) {
            memcpy(&stored, blob, old_header);
            if ((size == old_header && stored.version == 2) ||
                (size > old_header && stored.version == 3))
                fields = SET_MIC_FLIP;
            if (stored.version == 3 && size > old_header)
                memcpy(stored.colors, (const uint8_t *)blob + old_header, sizeof(stored.colors));
        }
    }
    if (size == 1 + SET_EMPTY_MV && blob) {
        const uint8_t *legacy = blob;
        if (legacy[0] == 1) {
            fields = SET_EMPTY_MV;
            for (unsigned field = 0; field < fields; ++field)
                stored.values[field] = legacy[1 + field];
        }
    }

    if (fields && stored.version >= 3) {
        for (unsigned role = 0; role < PET_COLOR_COUNT; ++role) {
            if (stored.colors[role] <= 0xffffff)
                settings->colors[role] = stored.colors[role];
        }
    }
    for (unsigned field = 0; field < fields; ++field) {
        uint16_t value = stored.values[field];
        if (value >= Setting_Min(field) && value <= Setting_Max(field))
            settings->values[field] = value;
    }
}
