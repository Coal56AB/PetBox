#pragma once

#include "lvgl.h"

typedef struct {
    lv_obj_t *object;       // Объект строки
    char text[144];         // Байты текста UTF-8 по позиции
} Label_t;

enum { BACKGROUND = 0x142932, CARD = 0x254652, MINT = 0x9fe5cd, INK = 0x142d35,
    WHITE = 0xf3f2db, CORAL = 0xff997f };
typedef enum { UI_TONE_SCREEN, UI_TONE_CARD, UI_TONE_ACTIVE, UI_TONE_ACCENT, UI_TONE_MUTED, UI_TONE_COUNT } UiTone_t;

/* Общая палитра и текстовые элементы круглого экрана */
void Ui_Text(Label_t *label, const char *format, ...);
lv_obj_t *Ui_Label(lv_obj_t *parent, int center_y, int width, const char *caption);
lv_obj_t *Ui_Button(lv_obj_t *parent, int x, int y, int width, const char *caption);
/* Контрастная подпись сохраняет оттенок фона. */
lv_color_t Ui_PaletteAccent(lv_color_t background);
void Ui_ThemeSet(uint32_t background);
void Ui_ThemeStyle(lv_obj_t *object, UiTone_t tone, lv_style_selector_t selector);
lv_color_t Ui_ThemeColor(uint32_t color);
void Ui_DigitalTime(lv_draw_ctx_t *ctx, int center_x, int top, unsigned first, unsigned second, uint32_t accent);
/* Масштаб сегментов и промежутков задан в процентах. */
void Ui_DigitalTimeScaled(lv_draw_ctx_t *ctx, int center_x, int top, unsigned first, unsigned second,
    uint32_t accent, int scale);

typedef enum { TRANSPORT_PLAY, TRANSPORT_PAUSE, TRANSPORT_STOP, TRANSPORT_RECORD } TransportGlyph_t;
typedef struct {
    lv_obj_t *button;           // Полная область касания
    TransportGlyph_t glyph;     // Знак доступного действия
} TransportButton_t;

void Ui_TransportAttach(TransportButton_t *control, lv_obj_t *label, TransportGlyph_t glyph);
void Ui_TransportUpdate(TransportButton_t *control, TransportGlyph_t glyph);
