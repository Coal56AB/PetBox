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

/* Версия 1 содержала байт версии и пять однобайтных параметров */
void Settings_Decode(Settings_t *settings, const void *blob, size_t size)
{
    *settings = (Settings_t){ .version = 11, .clock_zone = CLOCK_ZONE_ZERO,
        .temperament = TEMPERAMENT_NORMAL, .values = {
        [SET_LIGHT] = 65, [SET_VOLUME] = 45, [SET_SOUNDS] = 1, [SET_SENSE] = 50,
        [SET_SLEEP] = 5, [SET_EMPTY_MV] = 3310, [SET_FULL_MV] = 4070 } };
    memcpy(settings->colors, pet_default_colors, sizeof(settings->colors));
    for (unsigned slot = 0; slot < ALARM_COUNT; ++slot) {
        settings->alarms[slot] = (AlarmConfig_t){ .hour = 7, .volume = 65 };
        settings->reminders[slot] = (AlarmConfig_t){ .hour = 12, .volume = 35 };
    }
    /* В версиях 4 и 5 два байта перед палитрой служили выравниванию, в версии 6 там хранится вид утилит */
    enum { LEGACY_V7_SIZE = 56, LEGACY_V8_TO_V10_SIZE = 72 };
    _Static_assert(offsetof(Settings_t, colors) == 20 && offsetof(Settings_t, pace) == 32 &&
        offsetof(Settings_t, alarms) == 40 && offsetof(Settings_t, reminders) == 55 && offsetof(Settings_t, dnd) == 70 &&
        offsetof(Settings_t, clock_zone) == 71 && offsetof(Settings_t, temperament) == LEGACY_V8_TO_V10_SIZE &&
        sizeof(AlarmConfig_t) == 5 && sizeof(Settings_t) == 76, "NVS layout");
    Settings_t stored = {0};
    unsigned fields = 0;
    if (blob && (size == sizeof(stored) || size == LEGACY_V8_TO_V10_SIZE || size == LEGACY_V7_SIZE)) {
        memcpy(&stored, blob, size);
        bool has_temperament = size == sizeof(stored) && stored.version == settings->version;
        bool legacy = size == LEGACY_V8_TO_V10_SIZE;
        bool has_clock_zone = has_temperament || (legacy && stored.version == 10);
        bool has_dnd = has_clock_zone || (legacy && stored.version == 9);
        bool has_reminders = has_dnd || (legacy && stored.version == 8);
        if (has_reminders || (size == LEGACY_V7_SIZE && stored.version == 7)) {
            fields = SET_DND;
            memcpy(settings->pace, stored.pace, sizeof(settings->pace));
            /* Хвост выравнивания версии 8 не задает режим тишины */
            if (has_dnd && stored.dnd <= Setting_Max(SET_DND))
                settings->dnd = stored.dnd;
            /* Хвост выравнивания версии 9 не содержит смещения часов */
            if (has_clock_zone && (stored.clock_zone & (CLOCK_ZONE_AUTO - 1)) <= CLOCK_ZONE_MAX)
                settings->clock_zone = stored.clock_zone;
            if (has_temperament && stored.temperament <= Setting_Max(SET_TEMPERAMENT))
                settings->temperament = stored.temperament;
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
