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
    int64_t last_clap_ms;    // Момент последнего принятого хлопка, мс
    uint32_t glance_random;  // Состояние генератора самостоятельных реакций
    uint8_t activity;        // Темп самостоятельных реакций, %, 0 для обычного темпа
    uint8_t clap_count;      // Хлопки в текущей серии, от 0 до 2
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
    int64_t last_ms;         // Время последнего расчета, мс
} Face_t;

/* Меняет выражение с сохранением времени его начала */
void Pet_React(Pet_t *pet, PetMood_t mood, int64_t now_ms, bool contact);
/* Принимает подтвержденный хлопок бодрствующего питомца. Первый хлопок серии разрешает звук. */
bool Pet_Clap(Pet_t *pet, int64_t now_ms);
/* Долгий сон меняет приветствие при следующем прямом контакте */
bool Pet_LongRest(const Pet_t *pet, int64_t now_ms);
/* Завершает только мимику текущего пальца */
void Pet_Release(Pet_t *pet, int64_t now_ms, bool settle);
/* Меняет темп самостоятельных реакций, сохраняя долю оставшегося интервала. */
void Pet_SetActivity(Pet_t *pet, unsigned percent, int64_t now_ms);
/* Выбирает поведение между событиями */
void Pet_Update(Pet_t *pet, int64_t now_ms, unsigned sleep_minutes, bool night, bool music);
/* Переводит настроение в плавную позу по физическому времени */
void Pet_Animate(const Pet_t *pet, Face_t *face, int64_t now_ms, unsigned level);
