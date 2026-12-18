#pragma once

#include "lvgl.h"

enum { CAROUSEL_CACHE_PAGE_COUNT = 3, CAROUSEL_CACHE_LIVE_COUNT = 4 };
enum { CAROUSEL_CACHE_LABEL_COUNT = 4 }; // Маски одиночных строк, число мест
typedef struct {
    lv_obj_t *root; // Корень снимка страницы
    lv_obj_t *live[CAROUSEL_CACHE_LIVE_COUNT]; // Живые элементы, исключённые из снимка
} CarouselCachePage_t;

/* Выделяет три прозрачных растра. Корни и живые элементы принадлежат графической задаче. */
bool CarouselCache_Begin(const CarouselCachePage_t pages[CAROUSEL_CACHE_PAGE_COUNT]);

/* Заменяет один растр, сохраняя готовые соседние страницы. */
bool CarouselCache_RefreshBegin(unsigned image, const CarouselCachePage_t *page);

/* Обрабатывает плитку или выделяет интервалы. Ошибка освобождает весь кэш. */
bool CarouselCache_Step(void);

/* Все три растра готовы к выводу. */
bool CarouselCache_Ready(void);

/* Проверяет, что полный набор создан и доступен для выборочного обновления. */
bool CarouselCache_Initialized(void);

/* Проверяет готовность отдельной страницы. */
bool CarouselCache_PageReady(unsigned image);

/* Освобождает подготовленные и промежуточные данные. */
void CarouselCache_Clear(void);

/* Между кадрами готовит маску при смене текста. Возвращает признак выполненной работы. */
bool CarouselCache_PrepareLabel(unsigned slot, lv_obj_t *object);
/* Рисует готовую маску с текущим цветом и смещением штатного виджета. */
bool CarouselCache_DrawLabel(unsigned slot, lv_obj_t *object, lv_draw_ctx_t *context);

/* Накладывает всю строку переднего плана поверх уже готового фона. */
void CarouselCache_BlendRow(unsigned image, unsigned y, lv_color_t *dest);
/* Накладывает остаток строки с первого видимого столбца в начало области назначения. */
void CarouselCache_BlendRowFrom(unsigned image, unsigned y, unsigned first, lv_color_t *dest);
