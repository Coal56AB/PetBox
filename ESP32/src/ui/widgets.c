#include "widgets.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* Одно и то же значение сохраняет текущую область экрана чистой */
void Ui_Text(Label_t *label, const char *format, ...)
{
    if (!label->object)
        return;
    char buffer[sizeof(label->text)];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    if (!strcmp(buffer, label->text))
        return;
    memcpy(label->text, buffer, strlen(buffer) + 1);
    lv_label_set_text_static(label->object, label->text);
}

/* Настраивает строку по центру видимой хорды */
lv_obj_t *Ui_Label(lv_obj_t *parent, int center_y, int width, const char *caption)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_width(label, width);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(WHITE), 0);
    lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
    lv_label_set_text_static(label, caption);
    lv_obj_align(label, LV_ALIGN_TOP_MID, 0, center_y - 13);
    return label;
}
