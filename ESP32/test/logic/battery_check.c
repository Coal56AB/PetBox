#include "sensors/battery.h"
#include "app/settings.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* Тестовый блок сохраняет версию фикстуры и формат исходной записи. */
static void DecodeFixture(Settings_t *restored, const Settings_t *settings, size_t size)
{
    uint8_t bytes[SETTINGS_NVS_BYTES]; // Основные настройки по смещению
    Settings_EncodeNvs(settings, bytes);
    bytes[0] = settings->version;
    Settings_Decode(restored, bytes, size);
}

enum { EMPTY_MV = 3310, FULL_MV = 4070 };

/* Первый устойчивый отсчет подключенной батареи */
static Battery_t Start(int mv, int empty_mv, int full_mv)
{
    Battery_t battery = { .percent = -1 };
    Battery_Update(&battery, mv, empty_mv, full_mv);
    Battery_Update(&battery, mv, empty_mv, full_mv);
    return battery;
}

/* Калибровка сохраняет порядок шкалы и доступность каждого процента */
static void Scale(int empty_mv, int full_mv)
{
    int previous = 0;
    for (int mv = empty_mv; mv <= full_mv; ++mv) {
        Battery_t battery = Start(mv, empty_mv, full_mv);
        assert(battery.mode == BAT_CONNECTED);
        assert(battery.percent >= previous && battery.percent <= previous + 1);
        previous = battery.percent;
    }
    assert(previous == 100);
}

/* Шум у границы, выброс, разряд и переключатель проверяются подряд */
static void Filter(void)
{
    Battery_t battery = Start(4090, EMPTY_MV, FULL_MV);
    for (int sample = 0; sample < 90; ++sample) {
        Battery_Update(&battery, sample % 2 ? 4065 : 4075, EMPTY_MV, FULL_MV);
        assert(battery.percent == 100);
    }
    Battery_Update(&battery, 3400, EMPTY_MV, FULL_MV);
    assert(battery.percent == 100);
    for (int sample = 0; sample < 180; ++sample)
        Battery_Update(&battery, 3810, EMPTY_MV, FULL_MV);
    int steady = battery.percent;
    for (int sample = 0; sample < 120; ++sample) {
        Battery_Update(&battery, sample % 2 ? 3804 : 3816, EMPTY_MV, FULL_MV);
        assert(battery.percent == steady);
    }

    Battery_Update(&battery, 3810, EMPTY_MV, 3800);
    assert(battery.percent == 100);
    Battery_Update(&battery, 0, EMPTY_MV, FULL_MV);
    assert(battery.mode == BAT_CONNECTED);
    Battery_Update(&battery, 0, EMPTY_MV, FULL_MV);
    assert(battery.mode == BAT_USB_ONLY && battery.percent == -1);
    Battery_Update(&battery, 3300, EMPTY_MV, FULL_MV);
    Battery_Update(&battery, 3300, EMPTY_MV, FULL_MV);
    assert(battery.mode == BAT_CONNECTED && battery.percent == 0);
    Battery_Update(&battery, -1, EMPTY_MV, FULL_MV);
    assert(battery.mode == BAT_UNKNOWN);
}

/* Миграция сохраняет настройки владельца, обе новые точки переживают загрузку */
static void Storage(void)
{
    Settings_t settings, restored;
    const uint8_t legacy[] = {1, 25, 30, 0, 75, 12};
    Settings_Decode(&settings, legacy, sizeof(legacy));
    assert(settings.values[SET_LIGHT] == 25 && settings.values[SET_VOLUME] == 30);
    assert(settings.values[SET_SOUNDS] == 0 && settings.values[SET_SENSE] == 75 && settings.values[SET_SLEEP] == 12);
    assert(settings.values[SET_EMPTY_MV] == EMPTY_MV && settings.values[SET_FULL_MV] == FULL_MV);
    const uint16_t legacy_v2[] = {2, 70, 25, 1, 60, 9, 3190, 4090};
    Settings_Decode(&settings, legacy_v2, sizeof(legacy_v2));
    assert(settings.version == 17 && settings.values[SET_VOLUME] == 25);
    assert(settings.values[SET_EMPTY_MV] == 3190 && settings.values[SET_FULL_MV] == 4090);
    assert(settings.colors[COLOR_EYES] == 0xf3f2db && settings.colors[COLOR_CHEEKS] == 0xe7a49b);
    assert(settings.colors[COLOR_EXPRESSION] == 0x9fe5cd);
    struct {
        uint16_t header[8];  // Версия и семь настроек по индексу формата 3
        uint32_t colors[3];  // Цвет по индексу детали
    } legacy_v3 = {{3, 70, 25, 1, 60, 9, 3190, 4090}, {0x123456, 0x345678, 0x781234}};
    Settings_Decode(&settings, &legacy_v3, sizeof(legacy_v3));
    assert(settings.version == 17 && !settings.values[SET_MIC_FLIP] && settings.values[SET_SENSE] == 60);
    assert(settings.colors[COLOR_CHEEKS] == 0x781234 && settings.values[SET_FULL_MV] == 4090);
    Settings_t old_layout = settings;
    old_layout.version = 4;
    old_layout.values[SET_MIC_FLIP] = 1;
    Settings_Decode(&restored, &old_layout, offsetof(Settings_t, pace));
    assert(restored.values[SET_MIC_FLIP] == 1 && restored.colors[COLOR_CHEEKS] == 0x781234);
    assert(restored.pace[PACE_FOLLOW] == 0 && restored.pace[PACE_STROKE] == 0 && restored.pace[PACE_TICKLE] == 0);
    settings.pace[PACE_FOLLOW] = 168;
    settings.pace[PACE_STROKE] = 591;
    settings.pace[PACE_TICKLE] = 812;
    settings.values[SET_MIC_FLIP] = 1;
    settings.colors[COLOR_EYES] = 0x071325;
    settings.colors[COLOR_CHEEKS] = 0x8f04ac;
    settings.values[SET_FULL_MV] = 4100;
    settings.values[SET_EMPTY_MV] = 3200;
    DecodeFixture(&restored, &settings, SETTINGS_NVS_BYTES);
    assert(restored.values[SET_FULL_MV] == 4100 && restored.values[SET_EMPTY_MV] == 3200);
    assert(restored.values[SET_MIC_FLIP] == 1);
    assert(restored.pace[PACE_FOLLOW] == 168 && restored.pace[PACE_STROKE] == 591 && restored.pace[PACE_TICKLE] == 812);
    assert(restored.colors[COLOR_EYES] == 0x071325 && restored.colors[COLOR_CHEEKS] == 0x8f04ac);
    assert(restored.values[SET_DETAIL] == 0);
    settings.values[SET_DETAIL] = 1;
    DecodeFixture(&restored, &settings, SETTINGS_NVS_BYTES);
    assert(restored.values[SET_DETAIL] == 1);
    settings.version = 6;
    DecodeFixture(&restored, &settings, offsetof(Settings_t, alarms));
    assert(restored.values[SET_DETAIL] == 1 && restored.pace[PACE_STROKE] == 591);
    /* В версии 5 на месте нового параметра находилось выравнивание */
    settings.version = 5;
    DecodeFixture(&restored, &settings, offsetof(Settings_t, alarms));
    assert(restored.values[SET_DETAIL] == 0 && restored.values[SET_FULL_MV] == 4100);
    assert(restored.colors[COLOR_EYES] == 0x071325 && restored.pace[PACE_STROKE] == 591);

    /* Версия 7 содержит записи будильников и байт хвостового выравнивания */
    uint8_t legacy_v7[56]; // Байты по смещению в сохраненной структуре версии 7
    settings.version = 7;
    settings.alarms[0] = (AlarmConfig_t){ .hour = 6, .minute = 45, .days = 10, .volume = 90, .enabled = 1 };
    memcpy(legacy_v7, &settings, sizeof(legacy_v7));
    legacy_v7[55] = 0xff;
    Settings_Decode(&restored, legacy_v7, sizeof(legacy_v7));
    assert(restored.version == 17 && restored.values[SET_DETAIL] == 1 && restored.pace[PACE_STROKE] == 591);
    assert(memcmp(&restored.alarms[0], &settings.alarms[0], sizeof(AlarmConfig_t)) == 0);
    for (unsigned slot = 0; slot < REMINDER_COUNT; ++slot) {
        assert(!restored.reminders[slot].enabled && !restored.reminders[slot].days);
        assert(restored.reminders[slot].hour == 12 && !restored.reminders[slot].minute &&
            restored.reminders[slot].volume == 35);
    }

    /* Записи двух раздельных расписаний восстанавливаются независимо */
    settings.version = 8;
    settings.dnd = 1; // Байт хвостового выравнивания прежнего формата
    settings.reminders[0] = (AlarmConfig_t){ .hour = 17, .minute = 15, .days = 64, .volume = 30, .enabled = 1 };
    settings.reminders[1] = (AlarmConfig_t){ .hour = 25, .enabled = 1 };
    settings.colors[COLOR_EYES] = 0xffffffff;
    settings.values[SET_FULL_MV] = 50;
    DecodeFixture(&restored, &settings, 72);
    assert(restored.values[SET_FULL_MV] == FULL_MV && restored.values[SET_EMPTY_MV] == 3200);
    assert(restored.colors[COLOR_EYES] == pet_default_colors[COLOR_EYES]);
    assert(memcmp(&restored.alarms[0], &settings.alarms[0], sizeof(AlarmConfig_t)) == 0);
    assert(memcmp(&restored.reminders[0], &settings.reminders[0], sizeof(AlarmConfig_t)) == 0);
    assert(restored.reminders[1].hour == 12 && !restored.reminders[1].enabled);
    assert(!Setting_Value(&restored, SET_DND));

    /* Версия 9 сохраняет переключатель отдельно от старых настроек */
    settings.version = 9;
    settings.clock_zone = CLOCK_ZONE_MAX | CLOCK_ZONE_AUTO; // Хвост выравнивания прежнего формата
    assert(Setting_Min(SET_DND) == 0 && Setting_Max(SET_DND) == 1);
    DecodeFixture(&restored, &settings, 72);
    assert(Setting_Value(&restored, SET_DND) == 1 && Setting_Value(&restored, SET_DETAIL) == 1);
    assert(memcmp(&restored.reminders[0], &settings.reminders[0], sizeof(AlarmConfig_t)) == 0);
    assert(!Setting_ClockZone(&restored) && Setting_ClockAuto(&restored));
    settings.dnd = 2;
    DecodeFixture(&restored, &settings, 72);
    assert(!Setting_Value(&restored, SET_DND) && Setting_Value(&restored, SET_DETAIL) == 1);

    /* Усеченная запись версии 9 остается неизвестным форматом */
    DecodeFixture(&restored, &settings, sizeof(legacy_v7));
    assert(!restored.alarms[0].enabled && !restored.reminders[0].enabled);
}

/* Полный диапазон сохраненного байта покрывает оба флага и краевые смещения */
static void ClockStorage(void)
{
    Settings_t settings, restored;
    Settings_Decode(&settings, NULL, 0);
    assert(settings.version == 17 && SETTINGS_NVS_BYTES == 287);
    assert(!Setting_ClockZone(&settings) && Setting_ClockAuto(&settings));
    assert(Setting_ClockZoneByCity(&settings));
    settings.version = 13;
    settings.clock_zone = CLOCK_ZONE_ZERO + 12;
    settings.night_end = 450;
    settings.utility_flags = UTILITY_CLOCK_MANUAL_ZONE;
    DecodeFixture(&restored, &settings, 104);
    assert(restored.version == 17 && restored.night_end == 450);
    assert(Setting_ClockAuto(&restored) && Setting_ClockZone(&restored) == 12);
    assert(Setting_ClockZoneByCity(&restored));
    settings = restored;
    settings.utility_flags = UTILITY_CLOCK_TEXT;
    DecodeFixture(&restored, &settings, SETTINGS_NVS_BYTES);
    assert(Setting_ClockZoneByCity(&restored) && restored.utility_flags == UTILITY_CLOCK_TEXT);
    settings.utility_flags |= UTILITY_CLOCK_MANUAL_ZONE;
    settings.dnd = 1;
    for (unsigned encoded = 0; encoded <= UINT8_MAX; ++encoded) {
        settings.clock_zone = encoded;
        DecodeFixture(&restored, &settings, SETTINGS_NVS_BYTES);
        unsigned shifted = encoded & (CLOCK_ZONE_AUTO - 1);
        assert(Setting_Value(&restored, SET_DND) == 1);
        assert(!Setting_ClockZoneByCity(&restored));
        if (shifted <= CLOCK_ZONE_MAX) {
            assert(Setting_ClockZone(&restored) == (int)shifted - CLOCK_ZONE_ZERO);
            assert(Setting_ClockAuto(&restored) == ((encoded & CLOCK_ZONE_AUTO) != 0));
        }
        else
            assert(!Setting_ClockZone(&restored) && Setting_ClockAuto(&restored));
    }
}

/* Вид утилит занимает прежнее поле, старые записи сохраняют исходный вид. */
static void UtilityStorage(void)
{
    Settings_t settings, restored;
    Settings_Decode(&settings, NULL, 0);
    assert(!settings.utility_flags);
    const uint16_t flags = UTILITY_MASK & ~UTILITY_TIMER_MODE_MASK;
    for (unsigned mode = 0; mode < 4; ++mode) {
        settings.utility_flags = flags | (mode << UTILITY_TIMER_MODE_SHIFT);
        DecodeFixture(&restored, &settings, SETTINGS_NVS_BYTES);
        unsigned expected_mode = mode == 3 ? 0 : mode;
        assert(restored.utility_flags == (flags | (expected_mode << UTILITY_TIMER_MODE_SHIFT)));
    }

    settings.version = 13;
    DecodeFixture(&restored, &settings, 104);
    assert(!restored.utility_flags);
}

/* Версия 11 хранит характер отдельно, предыдущий формат сохраняет остальные поля */
static void TemperamentStorage(void)
{
    Settings_t settings, restored;
    Settings_Decode(&settings, NULL, 0);
    assert(Setting_Min(SET_TEMPERAMENT) == TEMPERAMENT_CALM && Setting_Max(SET_TEMPERAMENT) == TEMPERAMENT_LIVELY);
    assert(Setting_Value(&settings, SET_TEMPERAMENT) == TEMPERAMENT_NORMAL);
    settings.dnd = 1;
    settings.clock_zone = (CLOCK_ZONE_ZERO + 1) | CLOCK_ZONE_AUTO;
    settings.values[SET_SLEEP] = 9;
    for (unsigned profile = 0; profile <= TEMPERAMENT_COUNT; ++profile) {
        settings.temperament = profile;
        DecodeFixture(&restored, &settings, SETTINGS_NVS_BYTES);
        assert(Setting_Value(&restored, SET_TEMPERAMENT) ==
            (profile < TEMPERAMENT_COUNT ? profile : TEMPERAMENT_NORMAL));
        assert(Setting_Value(&restored, SET_DND) == 1 && Setting_ClockZone(&restored) == 1);
    }
    settings.temperament = TEMPERAMENT_LIVELY;
    DecodeFixture(&restored, &settings, 72);
    assert(Setting_Value(&restored, SET_TEMPERAMENT) == TEMPERAMENT_NORMAL);
    assert(!Setting_Value(&restored, SET_DND) && Setting_ClockAuto(&restored));
    settings.version = 10;
    DecodeFixture(&restored, &settings, 72);
    assert(Setting_Value(&restored, SET_TEMPERAMENT) == TEMPERAMENT_NORMAL);
    assert(Setting_Value(&restored, SET_DND) == 1 && Setting_Value(&restored, SET_SLEEP) == 9);
    assert(Setting_ClockZone(&restored) == 1 && Setting_ClockAuto(&restored));
    DecodeFixture(&restored, &settings, SETTINGS_NVS_BYTES);
    assert(!Setting_Value(&restored, SET_DND) && Setting_ClockAuto(&restored));
}

/* Имя живет отдельно от прежних полей и сохраняется только в версии 12. */
static void PetNameStorage(void)
{
    Settings_t settings, restored;
    Settings_Decode(&settings, NULL, 0);
    assert(strcmp(settings.pet_name, "esp") == 0);
    assert(Settings_PetNameValid("А"));
    assert(Settings_PetNameValid("x"));
    assert(Settings_PetNameValid("Ёж Max 9"));
    assert(Settings_PetNameValid("ЁёЯяннРсКвЮя"));
    assert(Settings_PetNameEditValid("Ёж Луна"));
    assert(Settings_PetNameEditValid("ЁёЯяннРсКвЮя"));
    assert(!Settings_PetNameEditValid("esp"));
    assert(!Settings_PetNameEditValid("007"));
    assert(!Settings_PetNameEditValid("Ёж Max 9"));
    static const char *const invalid[] = { // Неверные имена по номеру примера
        NULL, "", " ", "Лютик ", " Лютик", "Лютик  2", "А\tБ", "А\nБ", "А-Б",
        "0123456789012", "ЁёЯяннРсКвЮяЁ", "Имя\xd0", "\xc0\xaf", "\xd1\x20", "🎵"
    };
    for (unsigned index = 0; index < sizeof(invalid) / sizeof(*invalid); ++index) {
        assert(!Settings_PetNameValid(invalid[index]));
        assert(!Settings_PetNameEditValid(invalid[index]));
    }

    settings.temperament = TEMPERAMENT_LIVELY;
    settings.dnd = 1;
    settings.alarms[0].hour = 12;
    settings.values[SET_SLEEP] = 9;
    strcpy(settings.pet_name, "ЁёЯяннРсКвЮя");
    assert(strlen(settings.pet_name) == PET_NAME_BYTES - 1);
    DecodeFixture(&restored, &settings, SETTINGS_NVS_BYTES);
    assert(strcmp(restored.pet_name, settings.pet_name) == 0);
    assert(restored.temperament == TEMPERAMENT_LIVELY && restored.dnd == 1);

    settings.version = 11;
    DecodeFixture(&restored, &settings, 76);
    assert(strcmp(restored.pet_name, "esp") == 0);
    assert(restored.temperament == TEMPERAMENT_LIVELY && restored.dnd == 1 && restored.alarms[0].hour == 12);
    DecodeFixture(&restored, &settings, SETTINGS_NVS_BYTES);
    assert(restored.temperament == TEMPERAMENT_NORMAL && !restored.dnd && restored.alarms[0].hour == 7);

    settings.version = 12;
    DecodeFixture(&restored, &settings, 76);
    assert(strcmp(restored.pet_name, "esp") == 0 && !restored.dnd);
    memset(settings.pet_name, 'A', sizeof(settings.pet_name));
    assert(!Settings_PetNameValid(settings.pet_name));
    DecodeFixture(&restored, &settings, 100);
    assert(strcmp(restored.pet_name, "esp") == 0);
    assert(restored.temperament == TEMPERAMENT_LIVELY && restored.dnd == 1 && restored.alarms[0].hour == 12);
    assert(restored.values[SET_SLEEP] == 9);
}

/* Версия 12 сохраняет имя и будильники, а хвост старого выравнивания не задает начало ночи. */
static void NightStorage(void)
{
    Settings_t stored, restored;
    Settings_Decode(&stored, NULL, 0);
    assert(stored.night_start == 22 * 60 && stored.night_end == 7 * 60);
    strcpy(stored.pet_name, "Лютик");
    stored.dnd = 1;
    stored.alarms[0].hour = 12;
    stored.night_start = 999;
    stored.night_end = 333;

    stored.version = 12;
    DecodeFixture(&restored, &stored, 100);
    stored.version = 17;
    assert(restored.version == 17 && restored.dnd == 1 && restored.alarms[0].hour == 12);
    assert(strcmp(restored.pet_name, "Лютик") == 0);
    assert(restored.night_start == NIGHT_DEFAULT_START && restored.night_end == NIGHT_DEFAULT_END);

    DecodeFixture(&restored, &stored, SETTINGS_NVS_BYTES);
    assert(restored.night_start == 999 && restored.night_end == 333);
    stored.night_end = NIGHT_DAY_MINUTES;
    DecodeFixture(&restored, &stored, SETTINGS_NVS_BYTES);
    assert(restored.night_start == NIGHT_DEFAULT_START && restored.night_end == NIGHT_DEFAULT_END);
    assert(restored.dnd == 1 && strcmp(restored.pet_name, "Лютик") == 0);
    stored.night_start = NIGHT_DAY_MINUTES;
    stored.night_end = 333;
    DecodeFixture(&restored, &stored, SETTINGS_NVS_BYTES);
    assert(restored.night_start == NIGHT_DEFAULT_START && restored.night_end == NIGHT_DEFAULT_END);
    stored.night_start = stored.night_end = 0;
    DecodeFixture(&restored, &stored, SETTINGS_NVS_BYTES);
    assert(restored.night_start == 0 && restored.night_end == 0);
}

/* Основной блок сохраняет прежние цвета, дополнение восстанавливает фон и брови. */
static void PaletteStorage(void)
{
    Settings_t settings, restored;
    Settings_Decode(&settings, NULL, 0);
    uint32_t colors[PET_COLOR_COUNT]; // RGB888 по роли палитры
    Settings_GetPalette(&settings, colors);
    assert(!memcmp(colors, pet_default_colors, sizeof(colors)));
    assert(colors[COLOR_BACKGROUND] == 0x142932);
    assert(colors[COLOR_BROWS] == colors[COLOR_EXPRESSION]);
    colors[COLOR_EYES] = 0xffeedd;
    colors[COLOR_EXPRESSION] = 0x135724;
    colors[COLOR_BACKGROUND] = 0x123456;
    colors[COLOR_BROWS] = 0x654321;
    Settings_SetPalette(&settings, colors);
    assert(Settings_Color(&settings, COLOR_EYES) == colors[COLOR_EYES]);
    assert(Settings_Color(&settings, COLOR_BACKGROUND) == colors[COLOR_BACKGROUND]);

    uint8_t bytes[SETTINGS_NVS_BYTES]; // Основные настройки NVS по смещению байта
    Settings_EncodeNvs(&settings, bytes);
    assert(bytes[102] == 0 && bytes[103] == 0);
    Settings_Decode(&restored, bytes, sizeof(bytes));
    assert(Settings_Color(&restored, COLOR_EYES) == colors[COLOR_EYES]);
    assert(Settings_Color(&restored, COLOR_BACKGROUND) == pet_default_colors[COLOR_BACKGROUND]);
    assert(Settings_Color(&restored, COLOR_BROWS) == colors[COLOR_EXPRESSION]);

    uint8_t extra[SETTINGS_EXTRA_COLOR_BYTES]; // Дополнительные цвета по смещению байта
    Settings_EncodeExtraColors(&settings, extra);
    Settings_DecodeExtraColors(&restored, extra);
    uint32_t restored_colors[PET_COLOR_COUNT]; // Восстановленный RGB888 по роли палитры
    Settings_GetPalette(&restored, restored_colors);
    assert(!memcmp(colors, restored_colors, sizeof(colors)));
}

/* Все источники переживают запись, старые и поврежденные байты дают локальный источник. */
static void MusicOriginStorage(void)
{
    Settings_t settings, restored;
    uint8_t bytes[SETTINGS_NVS_BYTES]; // Основные настройки NVS по смещению байта
    Settings_Decode(&settings, NULL, 0);
    for (unsigned origin = 0; origin < MUSIC_ORIGIN_COUNT; ++origin) {
        settings.music_origin = (uint8_t)origin;
        Settings_EncodeNvs(&settings, bytes);
        Settings_Decode(&restored, bytes, sizeof(bytes));
        assert(restored.music_origin == origin && bytes[102] == origin && bytes[103] == 0);
    }
    bytes[102] = MUSIC_ORIGIN_COUNT;
    Settings_Decode(&restored, bytes, sizeof(bytes));
    assert(restored.music_origin == MUSIC_ORIGIN_LOCAL);
    bytes[0] = 14;
    bytes[102] = MUSIC_ORIGIN_YANDEX;
    Settings_Decode(&restored, bytes, 104);
    assert(restored.music_origin == MUSIC_ORIGIN_LOCAL);
}

/* Полусутки, полночь и одинаковые границы проверяются на всех минутах суток. */
static void NightBounds(void)
{
    Settings_t settings;
    Settings_Decode(&settings, NULL, 0);
    for (unsigned minute = 0; minute < NIGHT_DAY_MINUTES; ++minute)
        assert(Settings_NightAt(&settings, minute / 60, minute % 60) ==
            (minute >= 22 * 60 || minute < 7 * 60));
    settings.night_start = 6 * 60 + 15;
    settings.night_end = 11 * 60 + 35;
    for (unsigned minute = 0; minute < NIGHT_DAY_MINUTES; ++minute)
        assert(Settings_NightAt(&settings, minute / 60, minute % 60) ==
            (minute >= 6 * 60 + 15 && minute < 11 * 60 + 35));
    assert(!Settings_NightAt(&settings, -1, 0) && !Settings_NightAt(&settings, 24, 0));
    assert(!Settings_NightAt(&settings, 7, -1) && !Settings_NightAt(&settings, 7, 60));
    settings.night_end = settings.night_start;
    for (unsigned minute = 0; minute < NIGHT_DAY_MINUTES; ++minute)
        assert(!Settings_NightAt(&settings, minute / 60, minute % 60));
}

int main(void)
{
    Scale(EMPTY_MV, FULL_MV);
    Scale(3000, 4200);
    Filter();
    Storage();
    ClockStorage();
    UtilityStorage();
    TemperamentStorage();
    PetNameStorage();
    NightStorage();
    PaletteStorage();
    MusicOriginStorage();
    NightBounds();
    puts("battery, settings: OK");
    return 0;
}
