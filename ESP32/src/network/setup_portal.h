#pragma once

#include <stdbool.h>
#include "esp_netif.h"
#include "network.h"

/* Добавляет страницу состояния на HTTP-сервер временной точки. */
bool SetupPortal_Start(esp_netif_t *access_point, const char *proof, char host[NETWORK_SETUP_HOST_BYTES]);
/* Доступ к странице следует за активным сеансом настройки. */
void SetupPortal_Visible(bool visible);
/* Закрывает внешний сервер после остановки менеджера настройки Wi-Fi. */
void SetupPortal_Stop(void);
