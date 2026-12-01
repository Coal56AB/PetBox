#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum { GAME_LIGHTS, GAME_SIGNAL, GAME_MEMORY, GAME_COUNT } GameKind_t;
typedef enum { ROUND_INPUT, ROUND_WAIT, ROUND_SIGNAL, ROUND_FLASH, ROUND_GAP, ROUND_WON, ROUND_LOST } RoundPhase_t;
enum { LIGHT_COUNT = 5, LIGHT_POSITIONS = 8, MEMORY_KEYS = 3, MEMORY_MAX = 5 };

typedef struct {
    GameKind_t kind;               // Выбранная игра
    RoundPhase_t phase;            // Состояние раунда
    unsigned hits;                 // Число верных ответов текущего этапа
    unsigned light;                // Позиция огонька по индексу площадки
    unsigned sequence[MEMORY_MAX]; // Номер клавиши по позиции в образце
    unsigned length, shown;        // Длина образца и индекс текущей вспышки
    uint32_t random_state;         // Состояние генератора позиций
    int64_t start_ms, next_ms;     // Начало отсчета и срок следующей смены, мс
    int64_t result_ms;             // Итоговое время реакции или сбора огоньков, мс
} GameRound_t;

/* Новый раунд, очередной кадр часов и касание игровой клавиши */
void Game_Start(GameRound_t *round, GameKind_t kind, int64_t now_ms);
bool Game_Tick(GameRound_t *round, int64_t now_ms);
void Game_Press(GameRound_t *round, unsigned key, int64_t now_ms);
