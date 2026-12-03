#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_netif.h"

/* Вызывает владелец сети. Адрес точки передается в сетевом порядке. */
bool SetupCaptiveDns_Start(esp_netif_t *transport, uint32_t ip_be);
/* Обрабатывает ограниченное число запросов без ожидания. */
void SetupCaptiveDns_Poll(void);
/* Закрывает сокет до остановки точки. */
void SetupCaptiveDns_Stop(void);
/* Сверяет имя HTTP-проверки из Host без порта. */
bool SetupCaptiveDns_IsProbeHost(const char *host);
