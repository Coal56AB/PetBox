#pragma once

#include "lvgl.h"

/* Выделяет одну пару прозрачных растров. Корни и живые элементы принадлежат графической задаче. */
bool CarouselCache_Begin(lv_obj_t *first, lv_obj_t *second, lv_obj_t *second_live_a, lv_obj_t *second_live_b);

/* Обрабатывает плитку или выделяет интервалы. Ошибка освобождает всю пару. */
bool CarouselCache_Step(void);

/* Оба растра готовы к выводу. */
bool CarouselCache_Ready(void);

/* Освобождает подготовленные и промежуточные данные. */
void CarouselCache_Clear(void);

/* Накладывает одну строку переднего плана поверх уже готового фона. */
void CarouselCache_BlendRow(unsigned image, unsigned y, lv_color_t *dest);
