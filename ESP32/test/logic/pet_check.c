#include <assert.h>
#include <stdio.h>
#include "pet/pet.h"

/* Время сна и пробуждения не зависит от числа вызовов обновления */
static void Behaviour(void)
{
    Pet_t pet = {0};
    Pet_React(&pet, PET_HAPPY, 100, true);
    Pet_Update(&pet, 48000, 1, false, false);
    assert(pet.mood == PET_DROWSY);
    Pet_Update(&pet, 60200, 1, false, false);
    assert(pet.mood == PET_SLEEP);
    Pet_React(&pet, PET_WAKE, 61000, true);
    Pet_Update(&pet, 62000, 1, true, false);
    assert(pet.mood == PET_WAKE);
    Pet_Update(&pet, 62010, 1, false, true);
    assert(pet.mood == PET_DANCE);
}

/* Интервалы и направления меняются днем, ночью взгляд сдержаннее */
static void Glances(void)
{
    Pet_t day = {0};
    Pet_React(&day, PET_IDLE, 100, true);
    Pet_Update(&day, 3099, 30, false, false);
    assert(!day.glance_random);
    day.tracking = true;
    Pet_Update(&day, 3200, 30, false, false);
    assert(!day.glance_random);
    day.tracking = false;

    Pet_t night = day;
    Pet_Update(&day, 3200, 30, false, false);
    Pet_Update(&night, 3200, 30, true, false);
    assert(day.glance_random && day.glance_random == night.glance_random);
    assert(day.glance_ms >= 8200 && day.glance_ms < 13200);
    assert(night.glance_ms == day.glance_ms + 6000);
    assert(night.gaze_x == day.gaze_x / 2 && night.gaze_y == day.gaze_y / 2);
    assert(night.mood == PET_IDLE);

    uint32_t previous_random = day.glance_random;
    int64_t next = day.glance_ms;
    Pet_Update(&day, next - 1, 30, false, false);
    assert(day.glance_random == previous_random);
    Pet_Update(&day, next, 30, false, false);
    assert(day.glance_random != previous_random && day.glance_ms > next);

    Pet_t quiet = {0};
    Pet_React(&quiet, PET_IDLE, 100, true);
    Pet_Update(&quiet, 30100, 1, false, false);
    assert(quiet.mood == PET_IDLE && quiet.glance_ms >= 41100);
    Pet_Update(&quiet, 60100, 1, false, false);
    assert(quiet.mood == PET_SLEEP);
    assert(!Pet_LongRest(&quiet, 180099));
    assert(Pet_LongRest(&quiet, 180100));
    Pet_React(&quiet, PET_WAKE, 180100, true);
    assert(!Pet_LongRest(&quiet, 180101));
}

/* Одинаковое состояние генератора отделяет темп от случайного интервала. */
static void Activity(void)
{
    Pet_t normal = { .glance_random = 123 };
    Pet_t calm = normal, lively = normal;
    Pet_SetActivity(&calm, 70, 0);
    Pet_SetActivity(&lively, 160, 0);
    Pet_Update(&calm, 4000, 5, false, false);
    Pet_Update(&normal, 4000, 5, false, false);
    Pet_Update(&lively, 4000, 5, false, false);
    assert(calm.glance_ms > normal.glance_ms && normal.glance_ms > lively.glance_ms);
    assert(calm.gaze_x == normal.gaze_x && lively.gaze_y == normal.gaze_y);

    int64_t left = calm.glance_ms - 4500;
    Pet_SetActivity(&calm, 160, 4500);
    assert(calm.glance_ms == 4500 + left * 70 / 160);
    Pet_SetActivity(&lively, 0, 4500);
    assert(lively.activity == 160);
    Pet_Update(&calm, 60000, 1, false, false);
    Pet_Update(&lively, 60000, 1, false, false);
    assert(calm.mood == PET_SLEEP && lively.mood == PET_SLEEP);
}

/* Окно отсчитывается от последнего хлопка, обычные реакции не расходуют серию. */
static void Claps(void)
{
    Pet_t pet = {0};
    assert(Pet_Clap(&pet, 0));
    assert(pet.mood == PET_SURPRISED && pet.contact_ms == 0 && pet.since_ms == 0);
    Pet_React(&pet, PET_LOUD, 1200, true);
    assert(!Pet_Clap(&pet, 2800));
    assert(pet.mood == PET_CURIOUS && pet.contact_ms == 2800 && pet.since_ms == 2800);

    int64_t glance = pet.glance_ms;
    assert(!Pet_Clap(&pet, 8799));
    assert(pet.mood == PET_CURIOUS && pet.contact_ms == 2800 && pet.since_ms == 2800 && pet.glance_ms == glance);
    Pet_React(&pet, PET_LISTEN, 9000, true);
    assert(!Pet_Clap(&pet, 14798));
    assert(pet.mood == PET_LISTEN && pet.contact_ms == 9000 && pet.since_ms == 9000);
    assert(Pet_Clap(&pet, 20798));
    assert(pet.mood == PET_SURPRISED && pet.contact_ms == 20798 && pet.since_ms == 20798);
    assert(!Pet_Clap(&pet, 21998) && pet.mood == PET_CURIOUS);
}

/* Проверяет переходы между автономным поведением и реакцией на музыку */
int main(void)
{
    Behaviour();
    Glances();
    Activity();
    Claps();
    Pet_t pet = {0};
    Face_t pose = {0};
    Pet_React(&pet, PET_GIGGLE, 100, true);
    Pet_Animate(&pet, &pose, 600, 0);
    assert(pose.blush > 15 && pose.mouth > 15);
    Pet_Update(&pet, 800, 5, false, true);
    assert(pet.mood == PET_GIGGLE);
    Pet_Update(&pet, 3000, 5, false, true);
    assert(pet.mood == PET_DANCE);
    Pet_React(&pet, PET_LOVE, 3100, true);
    pet.touch_expression = PET_TOUCH_HELD;
    Pet_Update(&pet, 9100, 5, false, true);
    assert(pet.mood == PET_LOVE && pet.since_ms == 3100);
    Pet_Release(&pet, 9120, true);
    Pet_Update(&pet, 9140, 5, false, false);
    assert(pet.mood == PET_IDLE && !pet.touch_expression);

    Pet_React(&pet, PET_LOVE, 9300, true);
    pet.touch_expression = PET_TOUCH_HELD;
    Pet_Release(&pet, 9500, false);
    Pet_Update(&pet, 9800, 5, false, false);
    assert(pet.mood == PET_LOVE && pet.since_ms == 9300);

    assert(pet.touch_expression == PET_TOUCH_BRIEF);
    Pet_Release(&pet, 9850, true);
    assert(pet.mood == PET_IDLE);

    pet.touch_expression = PET_TOUCH_HELD;
    Pet_React(&pet, PET_SURPRISED, 9900, true);
    Pet_Release(&pet, 9950, true);
    assert(pet.mood == PET_SURPRISED);
    puts("pet: OK");
    return 0;
}
