#pragma once

#include <stdbool.h>

typedef enum {
    SERVICE_PROFILE_VOICE,
    SERVICE_PROFILE_MUSIC,
    SERVICE_PROFILE_MESSAGES,
    SERVICE_PROFILE_COUNT
} ServiceProfileKind_t;

enum { SERVICE_PROFILE_BODY_BYTES = 11000 }; // Максимум профиля в JSON с экранированным PEM, байты

typedef struct {
    char *address; // Адрес HTTPS или JSON приглашения, байты
    char *key;     // Ключ устройства либо NULL
    char *ca;      // Доверенный PEM либо NULL
} ServiceProfile_t;

typedef enum {
    SERVICE_PROFILE_OK,
    SERVICE_PROFILE_INVALID,
    SERVICE_PROFILE_STORAGE
} ServiceProfileResult_t;

/* Один профиль сохраняется в одном ключе NVS. */
ServiceProfileResult_t ServiceProfile_Save(ServiceProfileKind_t kind, const char *json);
bool ServiceProfile_Load(ServiceProfileKind_t kind, ServiceProfile_t *profile);
void ServiceProfile_Free(ServiceProfile_t *profile);

/* Ключ колонки содержит разрешенные знаки ASCII. */
bool ServiceProfile_KeyValid(const char *key);
