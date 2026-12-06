#include "weather_data.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

bool WeatherData_ValidLocation(int latitude_cdeg, int longitude_cdeg)
{
    return latitude_cdeg >= -WEATHER_LAT_LIMIT && latitude_cdeg <= WEATHER_LAT_LIMIT &&
        longitude_cdeg >= -WEATHER_LON_LIMIT && longitude_cdeg <= WEATHER_LON_LIMIT;
}

bool WeatherData_Url(char *url, size_t capacity, int latitude_cdeg, int longitude_cdeg)
{
    if (!url || !capacity)
        return false;
    url[0] = '\0';
    if (!WeatherData_ValidLocation(latitude_cdeg, longitude_cdeg))
        return false;

    /* Целочисленная запись сохраняет точку независимо от локали */
    int lat = abs(latitude_cdeg), lon = abs(longitude_cdeg);
    int count = snprintf(url, capacity,
        "https://api.open-meteo.com/v1/forecast?latitude=%s%d.%02d&longitude=%s%d.%02d"
        "&current=temperature_2m,weather_code,apparent_temperature&daily=temperature_2m_min,temperature_2m_max"
        "&temperature_unit=celsius&timezone=auto&timeformat=unixtime&forecast_days=1",
        latitude_cdeg < 0 ? "-" : "", lat / 100, lat % 100,
        longitude_cdeg < 0 ? "-" : "", lon / 100, lon % 100);
    if (count < 0 || (size_t)count >= capacity) {
        url[0] = '\0';
        return false;
    }
    return true;
}

static bool Space(char byte)
{
    return byte == ' ' || byte == '\t' || byte == '\r' || byte == '\n';
}

/* Ограничение вложенности защищает стек рекурсивного разбора cJSON */
static bool Shallow(const char *json, size_t length)
{
    enum { MAX_DEPTH = 8 };
    unsigned depth = 0;
    bool quoted = false, escaped = false;
    for (size_t index = 0; index < length; ++index) {
        char byte = json[index];
        if ((unsigned char)byte < ' ' && (quoted || !Space(byte)))
            return false;
        if (quoted) {
            if (escaped)
                escaped = false;
            else if (byte == '\\')
                escaped = true;
            else if (byte == '"')
                quoted = false;
            continue;
        }
        if (byte == '"')
            quoted = true;
        else if (byte == '{' || byte == '[') {
            if (++depth > MAX_DEPTH)
                return false;
        }
        else if (byte == '}' || byte == ']') {
            if (!depth)
                return false;
            --depth;
        }
    }
    return !depth && !quoted;
}

static bool Unit(const cJSON *object, const char *name, const char *expected)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, name);
    return cJSON_IsString(item) && !strcmp(item->valuestring, expected);
}

/* Поля запроса относятся к одному дню, массивы ожидаются из одного значения */
static const cJSON *DayValue(const cJSON *object, const char *name)
{
    const cJSON *array = cJSON_GetObjectItemCaseSensitive(object, name);
    if (!cJSON_IsArray(array) || cJSON_GetArraySize(array) != 1)
        return NULL;
    return cJSON_GetArrayItem(array, 0);
}

static bool Number(const cJSON *item, double low, double high, double *value)
{
    if (!cJSON_IsNumber(item) || !(item->valuedouble >= low && item->valuedouble <= high))
        return false;
    *value = item->valuedouble;
    return true;
}

static bool Whole(const cJSON *item, int64_t low, int64_t high, int64_t *value)
{
    double number;
    if (!Number(item, low, high, &number) || number != (int64_t)number)
        return false;
    *value = (int64_t)number;
    return true;
}

/* Снимок получает единицы и значения из ответа на фиксированный запрос */
static bool Decode(const cJSON *root, WeatherData_t *data)
{
    const cJSON *current = cJSON_GetObjectItemCaseSensitive(root, "current");
    const cJSON *daily = cJSON_GetObjectItemCaseSensitive(root, "daily");
    const cJSON *current_units = cJSON_GetObjectItemCaseSensitive(root, "current_units");
    const cJSON *daily_units = cJSON_GetObjectItemCaseSensitive(root, "daily_units");
    static const char celsius[] = "\xc2\xb0" "C";
    if (!cJSON_IsObject(root) || cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "error")) ||
        !cJSON_IsObject(current) || !cJSON_IsObject(daily) ||
        !Unit(current_units, "time", "unixtime") || !Unit(daily_units, "time", "unixtime") ||
        !Unit(current_units, "temperature_2m", celsius) || !Unit(daily_units, "temperature_2m_min", celsius) ||
        !Unit(daily_units, "temperature_2m_max", celsius))
        return false;

    enum { TEMP_LOW = -150, TEMP_HIGH = 150 };
    /* Верхняя граница меток оставляет секунды точно представимыми в cJSON */
    const int64_t last_second = INT64_C(253402300799);
    double current_c, min_c, max_c;
    int64_t offset, code;
    if (!Whole(cJSON_GetObjectItemCaseSensitive(current, "time"), 1, last_second, &data->current_unix) ||
        !Whole(DayValue(daily, "time"), 1, last_second, &data->day_unix) ||
        !Whole(cJSON_GetObjectItemCaseSensitive(root, "utc_offset_seconds"), -43200, 50400, &offset) ||
        !Whole(cJSON_GetObjectItemCaseSensitive(current, "weather_code"), 0, 99, &code) ||
        !Number(cJSON_GetObjectItemCaseSensitive(current, "temperature_2m"), TEMP_LOW, TEMP_HIGH, &current_c) ||
        !Number(DayValue(daily, "temperature_2m_min"), TEMP_LOW, TEMP_HIGH, &min_c) ||
        !Number(DayValue(daily, "temperature_2m_max"), TEMP_LOW, TEMP_HIGH, &max_c) || min_c > max_c)
        return false;

    data->utc_offset_seconds = (int32_t)offset;
    data->current_deci_c = (int16_t)lround(current_c * 10);
    data->min_deci_c = (int16_t)lround(min_c * 10);
    data->max_deci_c = (int16_t)lround(max_c * 10);
    data->code = (uint8_t)code;
    double apparent;
    data->apparent_valid = Unit(current_units, "apparent_temperature", celsius) &&
        Number(cJSON_GetObjectItemCaseSensitive(current, "apparent_temperature"), TEMP_LOW, TEMP_HIGH, &apparent);
    if (data->apparent_valid)
        data->apparent_deci_c = (int16_t)lround(apparent * 10);
    return true;
}

bool WeatherData_Parse(WeatherData_t *data, const char *json, size_t length)
{
    if (!data || !json || !length || length > WEATHER_BODY_MAX || !Shallow(json, length))
        return false;
    const char *end;
    cJSON *root = cJSON_ParseWithLengthOpts(json, length, &end, false);
    if (!root)
        return false;
    while (end < json + length && Space(*end))
        ++end;
    WeatherData_t parsed = {0};
    bool ok = end == json + length && Decode(root, &parsed);
    cJSON_Delete(root);
    if (ok)
        *data = parsed;
    return ok;
}
