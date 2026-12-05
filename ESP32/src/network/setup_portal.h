#pragma once

#include <stdbool.h>
#include "esp_netif.h"
#include "network.h"

/* Запускает страницу настроек во временной сети. */
bool SetupPortal_Start(esp_netif_t *transport, NetworkSetupInfo_t *info, bool welcome);
/* Доступ к странице следует за активным сеансом настройки. */
void SetupPortal_Visible(bool visible);
/* Закрывает сервер настроек. */
void SetupPortal_Stop(void);

/* Завершение мастера браузером и отложенные профили сервисов. */
bool SetupPortal_Completed(void);
bool SetupPortal_RestartNeeded(void);
