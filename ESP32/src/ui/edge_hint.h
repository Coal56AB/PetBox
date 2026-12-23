#pragma once

#include "lvgl.h"

enum { EDGE_HINT_WIDTH = 112, EDGE_HINT_LENGTH = 360, EDGE_HINT_SHIFT = 12,
    EDGE_HINT_OPACITY = 76 };
typedef enum { EDGE_HINT_LEFT, EDGE_HINT_RIGHT, EDGE_HINT_BOTTOM, EDGE_HINT_TOP } EdgeHintSide_t;

typedef struct {
    lv_opa_t *mask; // Покрытие по строке и столбцу в PSRAM
    EdgeHintSide_t side; // Край, для которого рассчитана маска
    lv_color_t tones[EDGE_HINT_OPACITY + 1]; // Готовые цвета по покрытию
    lv_color_t color, background; // Цвет заливки и ровного фона таблицы
    lv_opa_t opacity; // Общая непрозрачность таблицы
    bool tones_valid; // Таблица соответствует текущим цветам
} EdgeHint_t;

bool EdgeHint_Prepare(EdgeHint_t *hint, EdgeHintSide_t side);
void EdgeHint_Release(EdgeHint_t *hint);
void EdgeHint_Draw(EdgeHint_t *hint, lv_draw_ctx_t *context, const lv_area_t *box,
    int shift, lv_color_t color, lv_color_t background, lv_opa_t opacity, bool solid);
