#pragma once

#include "esp_err.h"
#include "lvgl.h"

typedef void (*TouchSample_t)(bool down, int x, int y);

/* Подключает круглый дисплей и сенсор к LVGL */
esp_err_t Display_Init(TouchSample_t sample);
/* Первый переданный блок подтверждает работу дисплея. */
bool Display_HasTransfer(void);
/* Меняет подсветку в процентах. Нулевой уровень останавливает выдачу изображения. */
void Display_Brightness(unsigned percent);

/* Сдвигает непрозрачный экран влево. retain сохраняет его растр для возврата, длительность в мс. */
bool Display_SlideBegin(lv_obj_t *incoming, unsigned duration_ms);
/* Выдаёт очередную позицию. После false владелец загружает конечный экран. */
bool Display_SlideStep(bool cancel);

/* Освобождает растр, когда маршрут или верхний слой изменился. */
void Display_ForgetSlide(void);
/* Открывает неподвижный экран слева под сохранённым уходящим растром. */
bool Display_ReverseSlideBegin(lv_obj_t *incoming, lv_obj_t *dots, unsigned duration_ms);

/* Готовит растр страницы во время жеста и освобождает его при отмене. */
bool Display_PreparePush(lv_obj_t *screen);
void Display_DiscardPush(void);
/* Две непрозрачные страницы движутся вместе, индикатор остаётся на месте. */
bool Display_PushBegin(lv_obj_t *outgoing, lv_obj_t *incoming, lv_obj_t *dots,
    unsigned duration_ms, bool left);
/* Рисует закреплённые точки только в видимой части левой страницы шириной width, пиксели. */
void Display_DrawPushDots(lv_draw_ctx_t *context, lv_obj_t *dots, int width);

/* Задача графики заполняет полосу и рисует поверх неё живые элементы. */
typedef void (*DisplayDirectFill_t)(int y, unsigned rows, lv_color_t *pixels);
typedef void (*DisplayDirectOverlay_t)(lv_draw_ctx_t *context, const lv_area_t *stripe);
/* Прямая выдача сохраняет опрос ввода и приостанавливает инвалидирование. */
bool Display_DirectBegin(void);
bool Display_DirectFrame(DisplayDirectFill_t fill, DisplayDirectOverlay_t overlay);
/* Запрос снимка требует нового кадра даже при прежнем смещении. */
bool Display_DirectPending(void);
/* Завершает передачу и возвращает штатную отрисовку LVGL. */
void Display_DirectEnd(void);

#ifdef PETBOX_AUDIO_DIAG
/* Стенд выбирает продолжение записи GRAM при отрисовке прямого кадра. */
void Display_ProbeContinueFrame(bool enabled);
/* Ставит один контакт в очередь драйвера LVGL. Ноль означает отказ. */
unsigned Display_ProbeGesture(int x, int y, int end_x, int end_y, unsigned duration_ms);
/* Номер последнего контакта, полностью переданного обработчикам ввода. */
unsigned Display_ProbeGestureDone(void);
/* Задача графики видит состояние синтетического контакта на стыке экранов. */
bool Display_ProbeTouchDown(void);
/* Графическая задача ведёт растр фактически переданных полос, пока включён запрос USB. */
bool Display_ProbeShadow(bool enable);
/* Запрашивает кадр 360 × 360 RGB565 у задачи графики. */
bool Display_ProbeFrame(lv_color_t *pixels);
/* Запрос кадра обрабатывается перед очередным обновлением LVGL. */
void Display_ProbePoll(void);
/* Действующий коэффициент заполнения ШИМ подсветки в процентах. */
unsigned Display_ProbeBrightness(void);
#endif
