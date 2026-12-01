#include <assert.h>
#include <stdio.h>
#include "pet.h"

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
    puts("pet: OK");
    return 0;
}
