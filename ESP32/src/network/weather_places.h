#pragma once

/* Возвращает JSON для страницы настройки. Строка освобождается через cJSON_free. */
char *WeatherPlaces_Search(const char *query, const char *country);
