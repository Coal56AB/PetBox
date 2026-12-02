#pragma once

#include "weather_data.h"

enum { WEATHER_PLACE_BYTES = 65 }; // Название места в UTF-8 с завершающим нулем, байты
enum { WEATHER_COUNTRY_BYTES = 3 }; // Две буквы кода страны и завершающий ноль, байты

typedef enum {
    WEATHER_READY, WEATHER_OFFLINE, WEATHER_WAIT_CLOCK, WEATHER_FETCHING, WEATHER_ERROR
} WeatherPhase_t;

typedef struct {
    WeatherData_t forecast;    // Последний успешный прогноз
    int64_t received_utc;      // Момент получения, секунды UTC
    int latitude_cdeg;         // Широта, сотые доли градуса
    int longitude_cdeg;        // Долгота, сотые доли градуса
    uint32_t location_serial;  // Последняя обработанная команда изменения места
    WeatherPhase_t phase;      // Состояние фонового запроса
    bool configured;          // Место выбрано владельцем
    bool available;           // Для выбранного места есть прогноз
    bool location_saved;      // Последняя команда места сохранена
    char place[WEATHER_PLACE_BYTES]; // Байт названия места по позиции, пусто для ручных координат
    char country[WEATHER_COUNTRY_BYTES]; // Байт кода страны по позиции, пусто без кода
} WeatherStatus_t;

/* Восстанавливает выбранное место и последний прогноз */
bool Weather_Init(void);
/* Передает новое место без ожидания сети или NVS */
bool Weather_SetLocation(int latitude_cdeg, int longitude_cdeg, uint32_t *serial);
/* Сохраняет выбранное в браузере место вместе с названием. */
bool Weather_SetNamedLocation(int latitude_cdeg, int longitude_cdeg, const char *place, const char *country, uint32_t *serial);
/* Передает запрос ближайшего обновления */
bool Weather_Refresh(void);
/* Копирует снимок прогноза и состояния без вызова сети */
void Weather_Status(WeatherStatus_t *snapshot);
