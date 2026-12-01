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

/* Проверяет переходы между автономным поведением и реакцией на музыку */
int main(void)
{
    Behaviour();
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
