#pragma once
#include "lvgl.h"

/* Согласованные цифры по значению и двоеточие последним. */
extern const lv_img_dsc_t *const petbox_carousel_digits[11];

/* Маска единичного масштаба принадлежит графической задаче. */
const lv_img_dsc_t *CarouselDigits_Source(unsigned index, unsigned zoom);
