#pragma once

#include <stddef.h>
#include "esp_err.h"

/* Один владелец последовательно вызывает все функции. Размер образа задан в байтах. */
esp_err_t OtaImage_Begin(size_t expected_size);

/* Записывает очередной участок. Ошибка записи прерывает прием. */
esp_err_t OtaImage_Write(const void *data, size_t size);

/* Завершает прием и выбирает проверенный образ для следующей загрузки. */
esp_err_t OtaImage_Finish(void);

/* Прерывает прием. Повторный вызов допустим. */
void OtaImage_Abort(void);
