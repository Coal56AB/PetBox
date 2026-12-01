#include "settings.h"

#include <string.h>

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
        [SET_SLEEP] = 30, [SET_EMPTY_MV] = 3700, [SET_FULL_MV] = 4300
    };
    return maximum[setting];
}

/* Версия 1 содержала байт версии и пять однобайтных параметров */
void Settings_Decode(Settings_t *settings, const void *blob, size_t size)
{
    *settings = (Settings_t){ .version = 2, .values = {
        [SET_LIGHT] = 65, [SET_VOLUME] = 45, [SET_SOUNDS] = 1, [SET_SENSE] = 50,
        [SET_SLEEP] = 5, [SET_EMPTY_MV] = 3310, [SET_FULL_MV] = 4070 } };
    Settings_t stored = {0};
    unsigned fields = 0;
    if (size == sizeof(stored) && blob) {
        memcpy(&stored, blob, size);
        if (stored.version == settings->version)
            fields = SET_COUNT;
    }
    else if (size == 1 + SET_EMPTY_MV && blob) {
        const uint8_t *legacy = blob;
        if (legacy[0] == 1) {
            fields = SET_EMPTY_MV;
            for (unsigned field = 0; field < fields; ++field)
                stored.values[field] = legacy[1 + field];
        }
    }

    for (unsigned field = 0; field < fields; ++field) {
        uint16_t value = stored.values[field];
        if (value >= Setting_Min(field) && value <= Setting_Max(field))
            settings->values[field] = value;
    }
}
