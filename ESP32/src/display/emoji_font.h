#pragma once

#include <stddef.h>
#include "lvgl.h"

/* Шрифт текста PetBox с поддержкой последовательностей Emoji 18.0. */
const lv_font_t *EmojiFont_Font(void);
const lv_font_t *EmojiFont_ReadFont(void);
const lv_font_t *EmojiFont_TitleFont(void);
const lv_font_t *EmojiFont_LargeFont(void);
bool EmojiFont_ColorReady(void);

/* Преобразование UTF-8 в глифы экрана. Исходный текст остаётся неизменным. */
void EmojiFont_Format(const char *text, char *out, size_t capacity);
