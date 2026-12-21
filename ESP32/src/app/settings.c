#include "settings.h"

#include <string.h>

const uint32_t pet_default_colors[PET_COLOR_COUNT] = {
#ifdef PETBOX_FACE_GIFT
    [COLOR_EYES] = 0xf2bee8, [COLOR_EXPRESSION] = 0xf2bee8, [COLOR_CHEEKS] = 0xb67291,
    [COLOR_BACKGROUND] = 0x050208, [COLOR_BROWS] = 0xc48eaf
#else
    [COLOR_EYES] = 0xf3f2db, [COLOR_EXPRESSION] = 0x9fe5cd, [COLOR_CHEEKS] = 0xe7a49b,
    [COLOR_BACKGROUND] = 0x142932, [COLOR_BROWS] = 0x9fe5cd
#endif
};
_Static_assert(SETTINGS_EXTRA_COLOR_BYTES == 3 * (PET_COLOR_COUNT - COLOR_BACKGROUND), "Extra colors layout");

/* Начальные 130 байтов NVS сохраняют расположение прежних полей. */
typedef struct {
    uint16_t version;            // Версия формата
    uint16_t values[SET_DND];     // Значения по номеру настройки
    uint32_t colors[COLOR_BACKGROUND]; // RGB888 по детали лица
    uint16_t pace[PACE_COUNT];     // Последний замер по типу движения, пиксели/с
    uint16_t utility_flags;       // Флаги видов утилит
    AlarmConfig_t alarms[SETTINGS_LEGACY_ALARM_COUNT]; // Первые три слота будильников
    AlarmConfig_t reminders[REMINDER_COUNT]; // Сохранённые напоминания по номеру
    uint8_t dnd;                  // Признак режима тишины
    uint8_t clock_zone;           // Четверти часа со сдвигом и битом автовремени
    uint8_t temperament;          // Характер питомца
    char pet_name[PET_NAME_BYTES]; // Имя UTF-8 по байту
    uint16_t night_start;          // Начало ночи, минуты от полуночи
    uint16_t night_end;            // Конец ночи, минуты от полуночи
    uint8_t music_origin;         // Выбранный источник музыки
    uint8_t pet_male;             // Пол в прежнем байте выравнивания, 0 женский, 1 мужской
    uint32_t alarm_dates[SETTINGS_LEGACY_ALARM_COUNT]; // Дата первых будильников, ГГГГММДД
    uint32_t reminder_dates[REMINDER_COUNT]; // Дата напоминаний, ГГГГММДД
    uint8_t clock_interval[2];    // Время показа часов и погоды, с
} SettingsNvs_t;

/* Фон и брови дополняют прежние три цвета в прикладной палитре. */
uint32_t Settings_Color(const Settings_t *settings, PetColor_t role)
{
    if (role == COLOR_BACKGROUND)
        return settings->background;
    if (role == COLOR_BROWS)
        return settings->brows;
    return settings->colors[role];
}

void Settings_GetPalette(const Settings_t *settings, uint32_t colors[PET_COLOR_COUNT])
{
    memcpy(colors, settings->colors, sizeof(settings->colors));
    colors[COLOR_BACKGROUND] = settings->background;
    colors[COLOR_BROWS] = settings->brows;
}

void Settings_SetPalette(Settings_t *settings, const uint32_t colors[PET_COLOR_COUNT])
{
    memcpy(settings->colors, colors, sizeof(settings->colors));
    settings->background = colors[COLOR_BACKGROUND];
    settings->brows = colors[COLOR_BROWS];
}

/* Нулевой уровень соответствует выключенному звуку, старые значения округляются. */
unsigned Setting_VolumeLevel(unsigned percent)
{
    unsigned level = (percent + VOLUME_LEVEL_STEP / 2) / VOLUME_LEVEL_STEP;
    return percent && !level ? 1 : level;
}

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
        [SET_LIGHT] = 5, [SET_EMPTY_MV] = 2800, [SET_FULL_MV] = 3800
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

/* Сохраненные имена прежних версий остаются допустимыми при чтении. */
static bool PetNameValid(const char *name, bool legacy)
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
        if (legacy && ((byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') || (byte >= '0' && byte <= '9')))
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

/* Проверка старого снимка не изменяет ранее сохраненное имя. */
bool Settings_PetNameValid(const char *name)
{
    return PetNameValid(name, true);
}

/* Новое имя содержит русские буквы и одиночные пробелы между словами. */
bool Settings_PetNameEditValid(const char *name)
{
    return PetNameValid(name, false);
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

/* В старых снимках общий интервал хранится индексом в поле флагов. */
unsigned Settings_ClockInterval(const Settings_t *settings, bool weather)
{
    unsigned seconds = settings->clock_interval[weather];
    if (seconds >= CLOCK_INTERVAL_MIN && seconds <= CLOCK_INTERVAL_MAX)
        return seconds;
    static const uint8_t legacy_seconds[] = {5, 10, 15, 20, 30, 45, 60, 120}; // Секунды по старому индексу
    return legacy_seconds[(settings->utility_flags & UTILITY_CLOCK_PERIOD_MASK) >> UTILITY_CLOCK_PERIOD_SHIFT];
}

bool Settings_SetClockInterval(Settings_t *settings, bool weather, unsigned seconds)
{
    if (seconds < CLOCK_INTERVAL_MIN || seconds > CLOCK_INTERVAL_MAX ||
        seconds == Settings_ClockInterval(settings, weather))
        return false;
    settings->clock_interval[weather] = seconds;
    return true;
}

/* Поврежденная дата отключает разовый сигнал до явной перенастройки. */
static void ReadScheduleDate(AlarmConfig_t *config, uint32_t *date, uint32_t stored)
{
    if (!stored || !config->enabled)
        return;
    if (config->days || !Alarm_DateValid(stored))
        config->enabled = 0;
    else
        *date = stored;
}

/* Версия 1 содержала байт версии и пять однобайтных параметров */
void Settings_Decode(Settings_t *settings, const void *blob, size_t size)
{
    *settings = (Settings_t){ .version = 17, .clock_zone = CLOCK_ZONE_ZERO | CLOCK_ZONE_AUTO, .pet_name = "esp",
        .night_start = NIGHT_DEFAULT_START, .night_end = NIGHT_DEFAULT_END,
        .temperament = TEMPERAMENT_NORMAL, .values = {
        [SET_LIGHT] = 65, [SET_VOLUME] = 45, [SET_SOUNDS] = 1, [SET_SENSE] = 50,
        [SET_SLEEP] = 5, [SET_EMPTY_MV] = 3310, [SET_FULL_MV] = 4070 } };
    Settings_SetPalette(settings, pet_default_colors);
    for (unsigned slot = 0; slot < ALARM_COUNT; ++slot)
        settings->alarms[slot] = (AlarmConfig_t){ .hour = 7, .volume = 65 };
    for (unsigned slot = 0; slot < REMINDER_COUNT; ++slot)
        settings->reminders[slot] = (AlarmConfig_t){ .hour = 12, .volume = 35 };
    /* В версиях 4 и 5 два байта перед палитрой служили выравниванию, в версии 6 там хранится вид утилит */
    enum { LEGACY_V7_SIZE = 56, LEGACY_V8_TO_V10_SIZE = 72, LEGACY_V11_SIZE = 76, LEGACY_V12_SIZE = 100,
        LEGACY_V14_SIZE = 104, LEGACY_V15_SIZE = 128 };
    _Static_assert(offsetof(SettingsNvs_t, colors) == 20 && offsetof(SettingsNvs_t, pace) == 32 &&
        offsetof(SettingsNvs_t, utility_flags) == 38 &&
        offsetof(SettingsNvs_t, alarms) == 40 && offsetof(SettingsNvs_t, reminders) == 55 && offsetof(SettingsNvs_t, dnd) == 70 &&
        offsetof(SettingsNvs_t, clock_zone) == 71 && offsetof(SettingsNvs_t, temperament) == LEGACY_V8_TO_V10_SIZE &&
        offsetof(SettingsNvs_t, pet_name) == 73 && offsetof(SettingsNvs_t, night_start) == 98 &&
        offsetof(SettingsNvs_t, night_end) == 100 && offsetof(SettingsNvs_t, music_origin) == 102 &&
        offsetof(SettingsNvs_t, pet_male) == 103 &&
        sizeof(AlarmConfig_t) == 5 &&
        offsetof(SettingsNvs_t, alarm_dates) == LEGACY_V14_SIZE &&
        offsetof(SettingsNvs_t, reminder_dates) == LEGACY_V14_SIZE + SETTINGS_LEGACY_ALARM_COUNT * sizeof(uint32_t) &&
        offsetof(SettingsNvs_t, clock_interval) == LEGACY_V15_SIZE &&
        offsetof(SettingsNvs_t, clock_interval) + sizeof(settings->clock_interval) == SETTINGS_NVS_V16_BYTES, "NVS layout");
    SettingsNvs_t stored = {0};
    unsigned fields = 0;
    bool current = false;
    if (blob && (size == SETTINGS_NVS_BYTES || size == SETTINGS_NVS_V16_BYTES || size == LEGACY_V15_SIZE || size == LEGACY_V14_SIZE ||
        size == LEGACY_V12_SIZE || size == LEGACY_V11_SIZE ||
        size == LEGACY_V8_TO_V10_SIZE || size == LEGACY_V7_SIZE)) {
        memcpy(&stored, blob, size > SETTINGS_NVS_V16_BYTES ? SETTINGS_NVS_V16_BYTES : size);
        current = size == SETTINGS_NVS_BYTES && stored.version == settings->version;
        settings->pet_male = current && stored.pet_male == 1;
        bool has_intervals = current || (size == SETTINGS_NVS_V16_BYTES && stored.version == 16);
        bool has_dates = has_intervals || (size == LEGACY_V15_SIZE && stored.version == 15);
        bool has_utility = has_dates || (size == LEGACY_V14_SIZE && stored.version == 14);
        bool has_night = has_utility || (size == LEGACY_V14_SIZE && stored.version == 13);
        bool has_pet_name = has_night || (size == LEGACY_V12_SIZE && stored.version == 12);
        bool has_temperament = has_pet_name || (size == LEGACY_V11_SIZE && stored.version == 11);
        bool legacy = size == LEGACY_V8_TO_V10_SIZE;
        bool has_clock_zone = has_temperament || (legacy && stored.version == 10);
        bool has_dnd = has_clock_zone || (legacy && stored.version == 9);
        bool has_reminders = has_dnd || (legacy && stored.version == 8);
        if (has_reminders || (size == LEGACY_V7_SIZE && stored.version == 7)) {
            fields = SET_DND;
            memcpy(settings->pace, stored.pace, sizeof(settings->pace));
            if (has_utility)
                settings->utility_flags = Settings_UtilityFlags(stored.utility_flags);
            /* Хвост выравнивания версии 8 не задает режим тишины */
            if (has_dnd && stored.dnd <= Setting_Max(SET_DND))
                settings->dnd = stored.dnd;
            /* Версии 10-13 сохраняют смещение, при обновлении автовремя включено. */
            if (has_clock_zone && (stored.clock_zone & (CLOCK_ZONE_AUTO - 1)) <= CLOCK_ZONE_MAX)
                settings->clock_zone = stored.clock_zone |
                    (stored.version < 14 ? CLOCK_ZONE_AUTO : 0);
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
            /* Ранее этот байт версии 15 всегда был нулевым. */
            if (has_dates && stored.music_origin < MUSIC_ORIGIN_COUNT)
                settings->music_origin = stored.music_origin;
            if (has_intervals)
                memcpy(settings->clock_interval, stored.clock_interval, sizeof(settings->clock_interval));
            for (unsigned slot = 0; slot < SETTINGS_LEGACY_ALARM_COUNT; ++slot) {
                if (Alarm_Valid(stored.alarms[slot]))
                    settings->alarms[slot] = stored.alarms[slot];
                if (has_dates)
                    ReadScheduleDate(&settings->alarms[slot], &settings->alarm_dates[slot], stored.alarm_dates[slot]);
            }
            /* Хвост выравнивания версии 7 не содержит полей напоминания. */
            if (has_reminders) {
                for (unsigned slot = 0; slot < REMINDER_COUNT; ++slot) {
                    if (Alarm_Valid(stored.reminders[slot]))
                        settings->reminders[slot] = stored.reminders[slot];
                    if (has_dates)
                        ReadScheduleDate(&settings->reminders[slot], &settings->reminder_dates[slot],
                            stored.reminder_dates[slot]);
                }
            }
        }
    }
    else if (blob && size == offsetof(SettingsNvs_t, alarms)) {
        memcpy(&stored, blob, size);
        if (stored.version == 5 || stored.version == 6) {
            fields = stored.version == 5 ? SET_DETAIL : SET_DND;
            memcpy(settings->pace, stored.pace, sizeof(settings->pace));
        }
    }
    else if (size == offsetof(SettingsNvs_t, pace) && blob) {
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
        for (unsigned role = 0; role < COLOR_BACKGROUND; ++role) {
            if (stored.colors[role] <= 0xffffff)
                settings->colors[role] = stored.colors[role];
        }
    }
    for (unsigned field = 0; field < fields; ++field) {
        uint16_t value = stored.values[field];
        if (value >= Setting_Min(field) && value <= Setting_Max(field))
            settings->values[field] = value;
    }
    if (current) {
        const uint8_t *next = (const uint8_t *)blob + SETTINGS_NVS_V16_BYTES;
        for (unsigned slot = SETTINGS_LEGACY_ALARM_COUNT; slot < ALARM_COUNT; ++slot) {
            AlarmConfig_t config;
            uint32_t date;
            memcpy(&config, next, sizeof(config));
            next += sizeof(config);
            memcpy(&date, next, sizeof(date));
            next += sizeof(date);
            if (Alarm_Valid(config)) {
                settings->alarms[slot] = config;
                ReadScheduleDate(&settings->alarms[slot], &settings->alarm_dates[slot], date);
            }
        }
        memcpy(&settings->alarm_slots, next, sizeof(settings->alarm_slots));
        settings->alarm_slots &= (UINT32_C(1) << ALARM_COUNT) - 1;
    } else if (fields)
        settings->alarm_slots = (UINT32_C(1) << SETTINGS_LEGACY_ALARM_COUNT) - 1;
    settings->brows = settings->colors[COLOR_EXPRESSION];
    settings->clock_interval[0] = Settings_ClockInterval(settings, false);
    settings->clock_interval[1] = Settings_ClockInterval(settings, true);
}

/* Версия 17 продолжает прежний блок дополнительными будильниками и картой слотов. */
void Settings_EncodeNvs(const Settings_t *settings, uint8_t bytes[SETTINGS_NVS_BYTES])
{
    SettingsNvs_t stored = {0};
    memcpy(&stored, settings, offsetof(SettingsNvs_t, alarms));
    stored.version = 17;
    memcpy(stored.alarms, settings->alarms, sizeof(stored.alarms));
    memcpy(stored.reminders, settings->reminders, sizeof(stored.reminders));
    stored.dnd = settings->dnd;
    stored.clock_zone = settings->clock_zone;
    stored.temperament = settings->temperament;
    memcpy(stored.pet_name, settings->pet_name, sizeof(stored.pet_name));
    stored.night_start = settings->night_start;
    stored.night_end = settings->night_end;
    stored.music_origin = settings->music_origin;
    memcpy(stored.alarm_dates, settings->alarm_dates, sizeof(stored.alarm_dates));
    memcpy(stored.reminder_dates, settings->reminder_dates, sizeof(stored.reminder_dates));
    stored.clock_interval[0] = Settings_ClockInterval(settings, false);
    stored.clock_interval[1] = Settings_ClockInterval(settings, true);
    memcpy(bytes, &stored, SETTINGS_NVS_V16_BYTES);
    bytes[offsetof(SettingsNvs_t, pet_male)] = settings->pet_male;

    uint8_t *next = bytes + SETTINGS_NVS_V16_BYTES;
    for (unsigned slot = SETTINGS_LEGACY_ALARM_COUNT; slot < ALARM_COUNT; ++slot) {
        memcpy(next, &settings->alarms[slot], sizeof(settings->alarms[slot]));
        next += sizeof(settings->alarms[slot]);
        memcpy(next, &settings->alarm_dates[slot], sizeof(settings->alarm_dates[slot]));
        next += sizeof(settings->alarm_dates[slot]);
    }
    uint32_t slots = settings->alarm_slots & ((UINT32_C(1) << ALARM_COUNT) - 1);
    memcpy(next, &slots, sizeof(slots));
}

/* Каждый цвет занимает три байта от младшего к старшему, фон предшествует бровям. */
void Settings_EncodeExtraColors(const Settings_t *settings, uint8_t bytes[SETTINGS_EXTRA_COLOR_BYTES])
{
    for (unsigned role = COLOR_BACKGROUND; role < PET_COLOR_COUNT; ++role) {
        uint32_t color = Settings_Color(settings, role);
        *bytes++ = (uint8_t)color;
        *bytes++ = (uint8_t)(color >> 8);
        *bytes++ = (uint8_t)(color >> 16);
    }
}

void Settings_DecodeExtraColors(Settings_t *settings, const uint8_t bytes[SETTINGS_EXTRA_COLOR_BYTES])
{
    settings->background = (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16;
    settings->brows = (uint32_t)bytes[3] | (uint32_t)bytes[4] << 8 | (uint32_t)bytes[5] << 16;
}
