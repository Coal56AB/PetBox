#pragma once

#include <stdbool.h>
#include "esp_netif.h"
#include "network.h"

/* Запускает страницу настроек во временной сети. */
bool SetupPortal_Start(esp_netif_t *access_point, char host[NETWORK_SETUP_HOST_BYTES]);
/* Доступ к странице следует за активным сеансом настройки. */
void SetupPortal_Visible(bool visible);
/* Закрывает сервер настроек. */
void SetupPortal_Stop(void);
