#include "network/weather_data.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define RESPONSE(OFFSET, CURRENT_TIME, UNIT, TEMP, CODE, MIN, MAX) \
    "{\"latitude\":55.75,\"longitude\":37.62,\"utc_offset_seconds\":" OFFSET \
    ",\"unused\":\"[{\\\"text\\\"}]\",\"current_units\":{\"time\":\"unixtime\",\"temperature_2m\":\"" UNIT "\"}," \
    "\"daily_units\":{\"time\":\"unixtime\",\"temperature_2m_min\":\"\\u00b0C\",\"temperature_2m_max\":\"\\u00b0C\"}," \
    "\"current\":{\"time\":" CURRENT_TIME ",\"temperature_2m\":" TEMP ",\"weather_code\":" CODE "}," \
    "\"daily\":{\"time\":[1796072400],\"temperature_2m_min\":[" MIN "],\"temperature_2m_max\":[" MAX "]}}"

static void TestUrl(void)
{
    char url[WEATHER_URL_CAPACITY];
    static const char expected[] =
        "https://api.open-meteo.com/v1/forecast?latitude=-0.01&longitude=180.00"
        "&current=temperature_2m,weather_code,apparent_temperature&daily=temperature_2m_min,temperature_2m_max"
        "&temperature_unit=celsius&timezone=auto&timeformat=unixtime&forecast_days=1";
    assert(WeatherData_Url(url, sizeof(url), -1, 18000));
    assert(!strcmp(url, expected));
    assert(WeatherData_Url(url, sizeof(url), 9000, -18000));
    assert(strstr(url, "latitude=90.00&longitude=-180.00"));
    assert(!WeatherData_Url(url, sizeof(url), 9001, 0) && !url[0]);
    assert(!WeatherData_Url(url, sizeof(url), 0, -18001) && !url[0]);
    assert(!WeatherData_Url(url, 20, 0, 0) && !url[0]);
}

static void TestParse(void)
{
    static const char good[] = RESPONSE("10800", "1796137200", "\\u00b0C", "-3.76", "73", "-6.14", "-1.0") " \r\n";
    char raw[sizeof(good) - 1]; // Байт JSON без завершающего нуля
    memcpy(raw, good, sizeof(raw));
    WeatherData_t result;
    assert(WeatherData_Parse(&result, raw, sizeof(raw)));
    assert(result.current_unix == 1796137200 && result.day_unix == 1796072400);
    assert(result.utc_offset_seconds == 10800 && result.code == 73);
    assert(result.current_deci_c == -38 && result.min_deci_c == -61 && result.max_deci_c == -10);

    assert(!result.apparent_valid);
    static const char apparent[] =
        "{\"utc_offset_seconds\":0,\"current_units\":{\"time\":\"unixtime\","
        "\"temperature_2m\":\"\\u00b0C\",\"apparent_temperature\":\"\\u00b0C\"},"
        "\"daily_units\":{\"time\":\"unixtime\",\"temperature_2m_min\":\"\\u00b0C\","
        "\"temperature_2m_max\":\"\\u00b0C\"},\"current\":{\"time\":1796137200,"
        "\"temperature_2m\":-4,\"weather_code\":73,\"apparent_temperature\":-8.2},"
        "\"daily\":{\"time\":[1796072400],\"temperature_2m_min\":[-6],\"temperature_2m_max\":[-1]}}";
    assert(WeatherData_Parse(&result, apparent, strlen(apparent)));
    assert(result.apparent_valid && result.apparent_deci_c == -82);

    static const char *const invalid[] = {
        "{\"error\":true,\"reason\":\"bad coordinates\"}",
        "{\"current\":{\"time\":1796137200}}",
        RESPONSE("10800", "\"1796137200\"", "\\u00b0C", "0", "0", "-1", "3"),
        RESPONSE("10800", "1796137200.5", "\\u00b0C", "0", "0", "-1", "3"),
        RESPONSE("50401", "1796137200", "\\u00b0C", "0", "0", "-1", "3"),
        RESPONSE("10800", "1796137200", "\\u00b0F", "0", "0", "-1", "3"),
        RESPONSE("10800", "1796137200", "\\u00b0C", "null", "0", "-1", "3"),
        RESPONSE("10800", "1796137200", "\\u00b0C", "1e999", "0", "-1", "3"),
        RESPONSE("10800", "1796137200", "\\u00b0C", "0", "0.5", "-1", "3"),
        RESPONSE("10800", "1796137200", "\\u00b0C", "0", "100", "-1", "3"),
        RESPONSE("10800", "1796137200", "\\u00b0C", "0", "0", "4", "3"),
        RESPONSE("10800", "1796137200", "\\u00b0C", "0", "0", "-1,1", "3"),
        RESPONSE("10800", "1796137200", "\\u00b0C", "0", "0", "-1", "3") "{}",
        "[[[[[[[[[[]]]]]]]]]]"
    };
    for (unsigned index = 0; index < sizeof(invalid) / sizeof(*invalid); ++index) {
        assert(!WeatherData_Parse(&result, invalid[index], strlen(invalid[index])));
        assert(result.current_unix == 1796137200 && result.code == 73);
    }

    char too_long[WEATHER_BODY_MAX + 1]; // Байт тела ответа по смещению
    memset(too_long, ' ', sizeof(too_long));
    assert(!WeatherData_Parse(&result, too_long, sizeof(too_long)));
    assert(!WeatherData_Parse(&result, good, sizeof(good)));
    assert(!WeatherData_Parse(&result, good, sizeof(good) - 6));
}

int main(void)
{
    TestUrl();
    TestParse();
    puts("weather data: OK");
    return 0;
}
