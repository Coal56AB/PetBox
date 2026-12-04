#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { RADIO_URL_BYTES = 512 }; // Адрес MP3-потока с параметрами CDN и завершающим нулём, байты

/* Проверяет адрес прямого HTTP или HTTPS потока без учетных данных. */
bool RadioStream_ValidUrl(const char *url);
/* Принимает команду аудиозадачи и сохраняет собственную копию адреса. */
bool RadioStream_Start(const char *url, const char *ca_pem);
/* Немедленно прекращает выдачу байтов прежнего потока. */
void RadioStream_Stop(void);
/* Выдает доступные байты без ожидания. Ноль без признаков конца и ошибки означает ожидание. */
size_t RadioStream_Read(uint8_t *dst, size_t cap, bool *ended, bool *error);
