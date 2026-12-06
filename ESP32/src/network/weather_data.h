#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { WEATHER_URL_CAPACITY = 256, WEATHER_BODY_MAX = 2048 };
enum { WEATHER_LAT_LIMIT = 9000, WEATHER_LON_LIMIT = 18000 };

typedef struct {
    int64_t current_unix;       // Метка текущих условий, секунды UTC от 1970 года
    int64_t day_unix;           // Начало дня прогноза, секунды UTC от 1970 года
    int32_t utc_offset_seconds; // Смещение местного времени в точке прогноза, с
    int16_t current_deci_c;     // Текущая температура, десятые доли градуса Цельсия
    int16_t min_deci_c;         // Минимум за день, десятые доли градуса Цельсия
    int16_t max_deci_c;         // Максимум за день, десятые доли градуса Цельсия
    uint8_t code;              // Код текущих условий WMO
    bool apparent_valid;       // Получена ощущаемая температура
    int16_t apparent_deci_c;   // Ощущаемая температура, десятые доли градуса Цельсия
} WeatherData_t;

/* Проверяет координаты WGS84 в сотых долях градуса */
bool WeatherData_ValidLocation(int latitude_cdeg, int longitude_cdeg);
/* Формирует запрос Open-Meteo для выбранных координат */
bool WeatherData_Url(char *url, size_t capacity, int latitude_cdeg, int longitude_cdeg);
/* Обновляет результат после разбора полного ответа, длина без завершающего нуля */
bool WeatherData_Parse(WeatherData_t *data, const char *json, size_t length);
