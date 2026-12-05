#include "service_profile.h"

#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/x509_crt.h"
#include "message_service.h"
#include "nvs.h"
#include "radio_stream.h"

static const char *const keys[SERVICE_PROFILE_COUNT] = { "voice", "music", "messages" }; // Ключ NVS по ServiceProfileKind_t

/* Пустые необязательные поля означают отсутствие ключа или отдельного PEM. */
static const char *Text(const cJSON *root, const char *name)
{
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(root, name);
    return cJSON_IsString(value) && value->valuestring[0] ? value->valuestring : NULL;
}

bool ServiceProfile_KeyValid(const char *key)
{
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~";
    size_t length = strlen(key);
    return length >= 32 && length <= 128 && strspn(key, alphabet) == length;
}

/* Ключ никогда не входит в адрес, а PEM проверяется перед записью. */
static bool Valid(ServiceProfileKind_t kind, const char *address, const char *key, const char *ca)
{
    if (!address)
        return false;
    if (kind == SERVICE_PROFILE_MESSAGES) {
        if (strlen(address) > 2048 || !MessageService_ConfigValid(address))
            return false;
    }
    else if (strlen(address) >= 256 || strncmp(address, "https://", 8) ||
        !RadioStream_ValidUrl(address) || (kind == SERVICE_PROFILE_MUSIC && (!key || strchr(address, '?'))) ||
        (key && !ServiceProfile_KeyValid(key)))
        return false;
    if (!ca)
        return true;
    size_t length = strlen(ca);
    if (length > 8192)
        return false;
    mbedtls_x509_crt certificate;
    mbedtls_x509_crt_init(&certificate);
    int result = mbedtls_x509_crt_parse(&certificate, (const unsigned char *)ca, length + 1);
    mbedtls_x509_crt_free(&certificate);
    return result == 0;
}

/* Пароли и приглашения освобождаются с очисткой памяти. */
static void Clear(char *text)
{
    if (text) {
        mbedtls_platform_zeroize(text, strlen(text));
        free(text);
    }
}

static void DeleteJson(cJSON *root)
{
    for (cJSON *field = root ? root->child : NULL; field; field = field->next)
        if (cJSON_IsString(field))
            mbedtls_platform_zeroize(field->valuestring, strlen(field->valuestring));
    cJSON_Delete(root);
}

ServiceProfileResult_t ServiceProfile_Save(ServiceProfileKind_t kind, const char *json)
{
    if ((unsigned)kind >= SERVICE_PROFILE_COUNT || strlen(json) >= SERVICE_PROFILE_BODY_BYTES)
        return SERVICE_PROFILE_INVALID;
    cJSON *root = cJSON_ParseWithOpts(json, NULL, true);
    bool valid = cJSON_IsObject(root) && Valid(kind, Text(root, "address"), Text(root, "key"), Text(root, "ca"));
    DeleteJson(root);
    if (!valid)
        return SERVICE_PROFILE_INVALID;
    nvs_handle_t handle;
    if (nvs_open("petboxservices", NVS_READWRITE, &handle) != ESP_OK)
        return SERVICE_PROFILE_STORAGE;
    esp_err_t result = nvs_set_blob(handle, keys[kind], json, strlen(json) + 1);
    if (result == ESP_OK)
        result = nvs_commit(handle);
    nvs_close(handle);
    return result == ESP_OK ? SERVICE_PROFILE_OK : SERVICE_PROFILE_STORAGE;
}

static char *Copy(const char *text)
{
    if (!text)
        return NULL;
    size_t length = strlen(text) + 1;
    char *copy = heap_caps_malloc(length, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (copy)
        memcpy(copy, text, length);
    return copy;
}

bool ServiceProfile_Load(ServiceProfileKind_t kind, ServiceProfile_t *profile)
{
    *profile = (ServiceProfile_t){0};
    nvs_handle_t handle;
    if ((unsigned)kind >= SERVICE_PROFILE_COUNT || nvs_open("petboxservices", NVS_READONLY, &handle) != ESP_OK)
        return false;
    size_t size = 0;
    bool ok = nvs_get_blob(handle, keys[kind], NULL, &size) == ESP_OK && size && size <= SERVICE_PROFILE_BODY_BYTES;
    size_t capacity = size;
    char *json = ok ? heap_caps_malloc(capacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
    ok = json && nvs_get_blob(handle, keys[kind], json, &size) == ESP_OK && size && json[size - 1] == '\0';
    nvs_close(handle);
    cJSON *root = ok ? cJSON_ParseWithOpts(json, NULL, true) : NULL;
    if (json) {
        mbedtls_platform_zeroize(json, capacity);
        free(json);
    }
    const char *key = Text(root, "key"), *ca = Text(root, "ca");
    profile->address = Copy(Text(root, "address"));
    profile->key = Copy(key);
    profile->ca = Copy(ca);
    ok = profile->address && (!key || profile->key) && (!ca || profile->ca);
    DeleteJson(root);
    if (!ok)
        ServiceProfile_Free(profile);
    return ok;
}

void ServiceProfile_Free(ServiceProfile_t *profile)
{
    Clear(profile->address);
    Clear(profile->key);
    Clear(profile->ca);
    *profile = (ServiceProfile_t){0};
}
