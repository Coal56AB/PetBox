#pragma once

#include <stdbool.h>

/* Первый запуск ожидает самопроверку в пределах отведенного времени. */
void OtaBoot_Begin(void);
/* Дисплей, звук и чтение настроек подтверждают новый раздел. */
void OtaBoot_Check(bool healthy);
