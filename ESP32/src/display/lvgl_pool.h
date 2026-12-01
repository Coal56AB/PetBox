#pragma once

#include <stddef.h>

/* Выдает заранее выделенный пул TLSF для lv_mem_init */
void *Display_LvglPool(size_t size);
