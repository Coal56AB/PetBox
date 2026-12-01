#pragma once

#include <stdbool.h>
#include "esp_netif.h"
#include "network.h"

/* Запускает страницу состояния во временной сети. */
bool SetupPortal_Start(esp_netif_t *access_point, const char *key, char host[NETWORK_SETUP_HOST_BYTES]);
/* Доступ к странице следует за активным сеансом настройки. */
void SetupPortal_Visible(bool visible);
/* Закрывает сервер страницы состояния. */
void SetupPortal_Stop(void);
