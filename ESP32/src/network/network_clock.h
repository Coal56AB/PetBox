#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

/* Сетевой владелец запускает SNTP при получении IP и останавливает при потере сети */
void NetworkClock_Update(bool online);
/* Подтвержденное системное время UTC и ненулевой номер синхронизации текущего сеанса */
bool NetworkClock_Now(time_t *utc, uint32_t *serial);
