#include "weather_places.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "network_https.h"

enum { QUERY_BYTES = 97, RESULT_BYTES = 8192, PLACE_COUNT = 8 };

/* Запрос остается параметром известного HTTPS-адреса. */
static bool EncodeQuery(char encoded[3 * QUERY_BYTES], const char *query, const char *country)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t length = strlen(query);
    if (length < 2 || length >= QUERY_BYTES || (*country &&
        (strlen(country) != 2 || country[0] < 'A' || country[0] > 'Z' || country[1] < 'A' || country[1] > 'Z')))
        return false;
    for (size_t i = 0; i < length; ++i) {
        unsigned byte = (unsigned char)query[i];
        if (byte < 32 || byte == 127)
            return false;
        encoded[3 * i] = '%';
        encoded[3 * i + 1] = hex[byte >> 4];
        encoded[3 * i + 2] = hex[byte & 15];
    }
    encoded[3 * length] = '\0';
    return true;
}

static bool SearchUrl(char *url, size_t capacity, const char *encoded, const char *country, bool geonames)
{
    int bytes = geonames ? snprintf(url, capacity,
        "https://geocoding-api.open-meteo.com/v1/search?count=%u&language=ru&name=%s%s%s",
        PLACE_COUNT, encoded, *country ? "&countryCode=" : "", country) : snprintf(url, capacity,
        "https://photon.komoot.io/api/?limit=%u&layer=district&layer=locality&layer=city&layer=county&layer=state&q=%s%s%s",
        PLACE_COUNT, encoded, *country ? "&countrycode=" : "", country);
    return bytes >= 0 && (size_t)bytes < capacity;
}

/* Браузер получает имя, координаты и сведения о стране и районе. */
static bool AddPlace(cJSON *results, const cJSON *source, bool geonames)
{
    const cJSON *details = geonames ? source : cJSON_GetObjectItemCaseSensitive(source, "properties");
    const cJSON *geometry = cJSON_GetObjectItemCaseSensitive(source, "geometry");
    const cJSON *coordinates = cJSON_GetObjectItemCaseSensitive(geometry, "coordinates");
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(details, "name");
    const cJSON *lon = geonames ? cJSON_GetObjectItemCaseSensitive(details, "longitude") : cJSON_GetArrayItem(coordinates, 0);
    const cJSON *lat = geonames ? cJSON_GetObjectItemCaseSensitive(details, "latitude") : cJSON_GetArrayItem(coordinates, 1);
    if (!cJSON_IsString(name) || !*name->valuestring || !cJSON_IsNumber(lat) || !cJSON_IsNumber(lon) ||
        !isfinite(lat->valuedouble) || !isfinite(lon->valuedouble) ||
        fabs(lat->valuedouble) > 90 || fabs(lon->valuedouble) > 180)
        return true;
    cJSON *entry = cJSON_CreateObject();
    if (!entry || !cJSON_AddItemToArray(results, entry)) {
        cJSON_Delete(entry);
        return false;
    }
    if (!cJSON_AddStringToObject(entry, "name", name->valuestring) ||
        !cJSON_AddNumberToObject(entry, "latitude", lat->valuedouble) ||
        !cJSON_AddNumberToObject(entry, "longitude", lon->valuedouble))
        return false;
    static const char *const fields[][2] = { // Имя поля Photon и имя поля страницы
        {"state", "admin1"}, {"county", "admin2"}, {"city", "admin3"},
        {"district", "admin4"}, {"country", "country"}, {"countrycode", "country_code"}
    };
    for (unsigned i = 0; i < sizeof(fields) / sizeof(*fields); ++i) {
        const cJSON *field = cJSON_GetObjectItemCaseSensitive(details, fields[i][geonames ? 1 : 0]);
        if (cJSON_IsString(field) && !cJSON_AddStringToObject(entry, fields[i][1], field->valuestring))
            return false;
    }
    return true;
}

static char *SearchProvider(const char *encoded, const char *country, bool geonames, char *body,
    NetworkHttpsResult_t *outcome)
{
    char url[3 * QUERY_BYTES + 140];
    *outcome = NETWORK_HTTPS_INVALID_ARGUMENT;
    if (!SearchUrl(url, sizeof(url), encoded, country, geonames))
        return NULL;
    size_t received = 0;
    int status;
    *outcome = NetworkHttps_Get(url, body, RESULT_BYTES + 1, &received, &status);
    if (*outcome != NETWORK_HTTPS_OK)
        return NULL;

    cJSON *source = cJSON_ParseWithLengthOpts(body, received + 1, NULL, true);
    if (!cJSON_IsObject(source)) {
        cJSON_Delete(source);
        return NULL;
    }
    cJSON *response = cJSON_CreateObject();
    cJSON *results = cJSON_AddArrayToObject(response, "results");
    const cJSON *places = cJSON_GetObjectItemCaseSensitive(source, geonames ? "results" : "features");
    const cJSON *error = cJSON_GetObjectItemCaseSensitive(source, "error");
    bool ok = results && !cJSON_IsTrue(error) && (cJSON_IsArray(places) || (geonames && !places));
    const cJSON *item;
    unsigned count = 0;
    cJSON_ArrayForEach(item, places) {
        if (!ok || count++ == PLACE_COUNT)
            break;
        ok = AddPlace(results, item, geonames);
    }
    char *json = ok ? cJSON_PrintUnformatted(response) : NULL;
    cJSON_Delete(response);
    cJSON_Delete(source);
    return json;
}

char *WeatherPlaces_Search(const char *query, const char *country)
{
    char encoded[3 * QUERY_BYTES];
    if (!EncodeQuery(encoded, query, country))
        return NULL;
    char *body = heap_caps_malloc(RESULT_BYTES + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!body)
        return NULL;

    NetworkHttpsResult_t outcome;
    char *result = SearchProvider(encoded, country, false, body, &outcome);
    if (!result && outcome != NETWORK_HTTPS_OFFLINE && outcome != NETWORK_HTTPS_CLOCK_UNAVAILABLE &&
        outcome != NETWORK_HTTPS_CANCELED && outcome != NETWORK_HTTPS_INVALID_ARGUMENT)
        result = SearchProvider(encoded, country, true, body, &outcome);

    heap_caps_free(body);
    return result;
}
