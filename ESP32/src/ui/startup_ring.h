#pragma once

#include "lvgl.h"

typedef struct {
    unsigned angle; // Начало дуги, градусы
    unsigned span; // Длина дуги, градусы
    lv_opa_t opacity; // Непрозрачность кольца, 0..255
} StartupRing_t;

/* Графическая задача владеет кольцом и его временным растром. */
lv_obj_t *StartupRing_Create(lv_obj_t *parent);
void StartupRing_Update(StartupRing_t pose);
void StartupRing_Destroy(void);
