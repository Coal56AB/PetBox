#pragma once

#include "lvgl.h"

typedef struct {
    lv_obj_t *object;       // Объект строки
    char text[144];         // Байты текста UTF-8 по позиции
} Label_t;

enum { BACKGROUND = 0x142932, INK = 0x142d35 };
typedef enum { UI_TONE_SCREEN, UI_TONE_CARD, UI_TONE_ACTIVE, UI_TONE_ACCENT, UI_TONE_MUTED,
    UI_TONE_STATUS, UI_TONE_TEXT, UI_TONE_LINE, UI_TONE_STATUS_TEXT, UI_TONE_COUNT } UiTone_t;

/* Общая палитра и текстовые элементы круглого экрана */
void Ui_Text(Label_t *label, const char *format, ...);
lv_obj_t *Ui_Label(lv_obj_t *parent, int center_y, int width, const char *caption);
lv_obj_t *Ui_Button(lv_obj_t *parent, int x, int y, int width, const char *caption);
/* Контрастная подпись сохраняет оттенок фона. */
lv_color_t Ui_PaletteAccent(lv_color_t background);
lv_color_t Ui_ThemeBackground(uint32_t rgb);
void Ui_ThemeSet(uint32_t background);
void Ui_ThemeStyle(lv_obj_t *object, UiTone_t tone, lv_style_selector_t selector);
lv_color_t Ui_ThemeTone(UiTone_t tone);
lv_color_t Ui_ReadableColor(uint32_t color, uint32_t background, float minimum);
void Ui_DigitalTime(lv_draw_ctx_t *ctx, int center_x, int top, unsigned first, unsigned second);
/* Масштаб сегментов и промежутков задан в процентах. */
void Ui_DigitalTimeScaled(lv_draw_ctx_t *ctx, int center_x, int top, unsigned first, unsigned second,
    int scale);

typedef enum { TRANSPORT_PLAY, TRANSPORT_PAUSE, TRANSPORT_STOP, TRANSPORT_RECORD,
    TRANSPORT_PREVIOUS, TRANSPORT_NEXT, TRANSPORT_SHUFFLE, TRANSPORT_REPEAT, TRANSPORT_REPEAT_ONE } TransportGlyph_t;
typedef struct {
    lv_obj_t *button;           // Полная область касания
    TransportGlyph_t glyph;     // Знак доступного действия
} TransportButton_t;

void Ui_TransportAttach(TransportButton_t *control, lv_obj_t *label, TransportGlyph_t glyph);
void Ui_TransportUpdate(TransportButton_t *control, TransportGlyph_t glyph);

/* Колесо из числовых значений с крупной подписью текущего пункта. */
lv_obj_t *Ui_TimeWheel(lv_obj_t *viewport, unsigned count, Label_t *value);


typedef enum { UI_ICON_PET, UI_ICON_SOUND, UI_ICON_WIFI, UI_ICON_DEVICE,
    UI_ICON_VOICE, UI_ICON_HEART, UI_ICON_HUG, UI_ICON_FLOWER } UiMenuIcon_t;
lv_obj_t *Ui_MenuIcon(lv_obj_t *parent, UiMenuIcon_t icon, lv_color_t color);
