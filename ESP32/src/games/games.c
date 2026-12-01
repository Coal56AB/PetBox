#include "games.h"

/* Старшие биты генератора задают задержку, раскладку огоньков и последовательность */
static unsigned Choice(GameRound_t *round, unsigned count)
{
    round->random_state = round->random_state * 1664525u + 1013904223u;
    return (round->random_state >> 8) % count;
}

void Game_Start(GameRound_t *round, GameKind_t kind, int64_t now_ms)
{
    *round = (GameRound_t){ .kind = kind, .phase = ROUND_INPUT, .start_ms = now_ms, .random_state = (uint32_t)now_ms };
    if (kind == GAME_LIGHTS)
        round->light = Choice(round, LIGHT_POSITIONS);
    else if (kind == GAME_SIGNAL) {
        round->phase = ROUND_WAIT;
        round->next_ms = now_ms + 900 + Choice(round, 2000);
    }
    else {
        for (unsigned i = 0; i < MEMORY_MAX; ++i)
            round->sequence[i] = Choice(round, MEMORY_KEYS);
        round->length = 3;
        round->phase = ROUND_GAP;
        round->next_ms = now_ms + 450;
    }
}

/* Отсчет реакции начинается в кадре появления сигнала, вспышки памяти разделены паузой */
bool Game_Tick(GameRound_t *round, int64_t now_ms)
{
    if (now_ms < round->next_ms)
        return false;
    switch (round->phase) {
    case ROUND_WAIT:
        round->phase = ROUND_SIGNAL;
        round->start_ms = now_ms;
        break;
    case ROUND_GAP:
        round->phase = ROUND_FLASH;
        round->next_ms = now_ms + 480;
        break;
    case ROUND_FLASH:
        ++round->shown;
        round->phase = round->shown == round->length ? ROUND_INPUT : ROUND_GAP;
        round->next_ms = now_ms + 220;
        break;
    default:
        return false;
    }
    return true;
}

void Game_Press(GameRound_t *round, unsigned key, int64_t now_ms)
{
    if (round->phase == ROUND_WAIT)
        round->phase = ROUND_LOST;
    else if (round->phase == ROUND_SIGNAL) {
        round->result_ms = now_ms - round->start_ms;
        round->phase = ROUND_WON;
    }
    else if (round->phase == ROUND_INPUT) {
        if (round->kind == GAME_LIGHTS) {
            if (++round->hits == LIGHT_COUNT) {
                round->phase = ROUND_WON;
                round->result_ms = now_ms - round->start_ms;
            }
            else
                round->light = (round->light + 1 + Choice(round, LIGHT_POSITIONS - 1)) % LIGHT_POSITIONS;
        }
        else if (key != round->sequence[round->hits])
            round->phase = ROUND_LOST;
        else if (++round->hits == round->length) {
            if (round->length == MEMORY_MAX)
                round->phase = ROUND_WON;
            else {
                ++round->length;
                round->hits = 0;
                round->shown = 0;
                round->phase = ROUND_GAP;
                round->next_ms = now_ms + 600;
            }
        }
    }
}
