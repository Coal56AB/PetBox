#pragma once

#include "lvgl.h"

typedef struct {
    lv_obj_t *object;       // Объект строки
    char text[144];         // Байты текста UTF-8 по позиции
} Label_t;

enum { BACKGROUND = 0x142932, CARD = 0x254652, MINT = 0x9fe5cd, INK = 0x142d35,
    WHITE = 0xf3f2db };

/* Общая палитра и текстовые элементы круглого экрана */
void Ui_Text(Label_t *label, const char *format, ...);
lv_obj_t *Ui_Label(lv_obj_t *parent, int center_y, int width, const char *caption);
