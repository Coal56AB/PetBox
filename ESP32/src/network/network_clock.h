#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

/* Сетевой владелец управляет SNTP, результат - срок повтора в мс или 0. */
int64_t NetworkClock_Update(bool online, int64_t now_ms);
/* Подтвержденное системное время UTC и ненулевой номер синхронизации текущего сеанса */
bool NetworkClock_Now(time_t *utc, uint32_t *serial);
