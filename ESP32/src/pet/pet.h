#pragma once

#include <stdint.h>
#include <stdbool.h>

typedef enum { PET_IDLE, PET_HAPPY, PET_SURPRISED, PET_CURIOUS, PET_SHY, PET_DROWSY,
    PET_SLEEP, PET_WAKE, PET_LISTEN, PET_TALK, PET_LOUD, PET_DANCE, PET_WINK, PET_LOVE, PET_GIGGLE, PET_DIZZY } PetMood_t;

typedef enum { PET_TOUCH_NONE, PET_TOUCH_HELD, PET_TOUCH_BRIEF } PetTouch_t;

typedef struct {
    PetMood_t mood;          // Текущее выражение
    int64_t since_ms;        // Начало выражения, мс
    int64_t contact_ms;      // Последнее взаимодействие, мс
    int64_t glance_ms;       // Следующая самостоятельная реакция, мс
    int64_t music_beat_ms;   // Временная опора танца, мс, ноль без удара
    unsigned music_period_ms; // Период зафиксированного ритма, мс
    uint32_t glance_random;  // Состояние генератора самостоятельных реакций
    uint8_t activity;        // Темп самостоятельных реакций, %, 0 для обычного темпа
    int gaze_x, gaze_y;      // Смещение взгляда, пиксели
    PetTouch_t touch_expression; // Источник и длительность мимики от пальца
    bool tracking;           // Взгляд следует за пальцем
} Pet_t;

typedef struct {
    float x, y;              // Смещение центра взгляда, пиксели
    float eye, width;        // Полуоси глаза, пиксели
    float mouth, smile;      // Размер и изгиб рта, пиксели
    float blush, tilt;       // Выраженность румянца и наклон бровей
    float lift;              // Вертикальное смещение лица, пиксели
    float sway;              // Горизонтальное смещение в танце, пиксели
    float dance_lift;        // Добавка к вертикальному смещению в танце, пиксели
    float dance_lean;        // Разница высоты деталей относительно центра при наклоне, пиксели
    float dance_phase;       // Фаза покачивания от левой до правой опоры и обратно, доли
    float dance_rate;        // Скорость фазы, доли в миллисекунду
    float dance_amount;      // Доля амплитуды танца от 0 до 1
    int64_t last_ms;         // Время последнего расчета, мс
} Face_t;

/* Меняет выражение с сохранением времени его начала */
void Pet_React(Pet_t *pet, PetMood_t mood, int64_t now_ms, bool contact);
/* Долгий сон меняет приветствие при следующем прямом контакте */
bool Pet_LongRest(const Pet_t *pet, int64_t now_ms);
/* Завершает только мимику текущего пальца */
void Pet_Release(Pet_t *pet, int64_t now_ms, bool settle);
/* Меняет темп самостоятельных реакций, сохраняя долю оставшегося интервала. */
void Pet_SetActivity(Pet_t *pet, unsigned percent, int64_t now_ms);
/* Выбирает поведение между событиями */
void Pet_Update(Pet_t *pet, int64_t now_ms, unsigned sleep_minutes, bool night, bool music);
/* Переводит настроение в плавную позу по физическому времени */
void Pet_Animate(const Pet_t *pet, Face_t *face, int64_t now_ms);
