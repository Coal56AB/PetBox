#pragma once

#include <stdbool.h>

/* Владелец карты передает учётные данные независимого сервиса настроек. */
bool RemoteSettings_Configure(const char *json, const char *ca_pem);
