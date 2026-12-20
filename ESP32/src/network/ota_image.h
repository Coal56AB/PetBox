#pragma once

#include <stddef.h>
#include "esp_err.h"
#include "esp_partition.h"

/* Один владелец последовательно вызывает все функции. Размер образа задан в байтах. */
esp_err_t OtaImage_Begin(size_t expected_size);

/* Записывает очередной участок. Ошибка записи прерывает прием. */
esp_err_t OtaImage_Write(const void *data, size_t size);

/* Завершает прием и возвращает проверенный раздел, выбор загрузчика остается прежним. */
esp_err_t OtaImage_Finish(const esp_partition_t **target);

/* Прерывает прием. Повторный вызов допустим. */
void OtaImage_Abort(void);
