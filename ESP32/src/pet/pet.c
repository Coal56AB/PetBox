#include "pet.h"

#include <math.h>

enum { ACTIVITY_NORMAL = 100, DANCE_TRANSITION_MS = 300 };

/* Повторное событие продлевает контакт */
void Pet_React(Pet_t *pet, PetMood_t mood, int64_t now_ms, bool contact)
{
    if (contact) {
        pet->contact_ms = now_ms;
        if (pet->glance_ms < now_ms + 3000)
            pet->glance_ms = now_ms + 3000;
    }
    pet->touch_expression = PET_TOUCH_NONE;
    pet->mood = mood;
    pet->since_ms = now_ms;
}

bool Pet_LongRest(const Pet_t *pet, int64_t now_ms)
{
    return pet->mood == PET_SLEEP && now_ms - pet->since_ms >= 120000;
}

void Pet_Release(Pet_t *pet, int64_t now_ms, bool settle)
{
    pet->tracking = false;
    if (pet->touch_expression != PET_TOUCH_NONE && settle) {
        Pet_React(pet, PET_IDLE, now_ms, true);
        pet->gaze_x = 0;
        pet->gaze_y = 0;
    }
    else if (pet->touch_expression == PET_TOUCH_HELD)
        pet->touch_expression = PET_TOUCH_BRIEF;
}

/* Нулевая инициализация сохраняет обычный темп. */
static unsigned Activity(const Pet_t *pet)
{
    return pet->activity ? pet->activity : ACTIVITY_NORMAL;
}

void Pet_SetActivity(Pet_t *pet, unsigned percent, int64_t now_ms)
{
    unsigned previous = Activity(pet);
    if (!percent || percent > UINT8_MAX || percent == previous)
        return;
    if (pet->glance_ms > now_ms)
        pet->glance_ms = now_ms + (pet->glance_ms - now_ms) * previous / percent;
    pet->activity = (uint8_t)percent;
}

/* Взгляд и интервал меняются только в момент самостоятельной реакции */
static void Glance(Pet_t *pet, int64_t now_ms, bool calm)
{
    uint32_t random = pet->glance_random;
    if (!random)
        random = (uint32_t)now_ms | 1u;
    random ^= random << 13;
    random ^= random >> 17;
    random ^= random << 5;
    pet->glance_random = random;

    pet->gaze_x = (int)(random % 25) - 12;
    pet->gaze_y = (int)((random >> 8) % 13) - 6;
    unsigned interval = 5000 + (random >> 16) % 5000;
    if (calm) {
        pet->gaze_x /= 2;
        pet->gaze_y /= 2;
        interval += 6000;
    }
    else if ((random & 7u) < 2)
        Pet_React(pet, PET_CURIOUS, now_ms, false);
    pet->glance_ms = now_ms + interval * ACTIVITY_NORMAL / Activity(pet);
}

/* Короткие реакции завершаются раньше фоновых состояний */
void Pet_Update(Pet_t *pet, int64_t now_ms, unsigned sleep_minutes, bool night, bool music)
{
    if (pet->touch_expression == PET_TOUCH_HELD)
        return;

    int64_t age = now_ms - pet->since_ms;
    int64_t idle = now_ms - pet->contact_ms;
    int64_t delay = sleep_minutes * 60000LL;
    if (night)
        delay = delay / 2;

    if (music && age < 2700 && (pet->mood == PET_DIZZY || pet->mood == PET_GIGGLE ||
        pet->mood == PET_LOVE || pet->mood == PET_WINK))
        return;
    if (music) {
        if (pet->mood != PET_DANCE)
            Pet_React(pet, PET_DANCE, now_ms, true);
        pet->contact_ms = now_ms;
        return;
    }
    if (pet->mood == PET_SLEEP)
        return;
    int duration_ms = pet->mood == PET_DIZZY || pet->mood == PET_LOVE || pet->mood == PET_GIGGLE ? 2700 : 1700;
    if (pet->mood == PET_LISTEN && age > 1000)
        Pet_React(pet, PET_TALK, now_ms, false);
    else if (pet->mood == PET_DANCE || (pet->mood != PET_IDLE && pet->mood != PET_DROWSY && age > duration_ms))
        Pet_React(pet, PET_IDLE, now_ms, false);

    /* Тихие анимации оставляют время на взаимодействие */
    if (sleep_minutes && idle >= delay)
        Pet_React(pet, PET_SLEEP, now_ms, false);
    else if (sleep_minutes && idle >= delay * 3 / 4 && pet->mood == PET_IDLE)
        Pet_React(pet, PET_DROWSY, now_ms, false);
    else if (pet->mood == PET_IDLE && now_ms >= pet->glance_ms && !pet->tracking &&
        idle >= 3000)
        Glance(pet, now_ms, night || (sleep_minutes && idle >= delay / 2));
}

/* Фаза плавно следует за долями, а полный перенос веса занимает две доли. */
static void Dance(const Pet_t *pet, Face_t *face, int64_t now_ms, float dt)
{
    bool locked = pet->mood == PET_DANCE && pet->music_period_ms && pet->music_beat_ms;
    if (locked) {
        float target = (float)((now_ms - pet->music_beat_ms) % pet->music_period_ms) / pet->music_period_ms;
        if (face->dance_amount == 0) {
            face->dance_phase = target;
            face->dance_rate = 1.0f / pet->music_period_ms;
        } else {
            float phase = face->dance_phase + face->dance_rate * dt;
            float error = target - phase;
            error -= roundf(error);
            float rate = (1.0f + 0.5f * error) / pet->music_period_ms;
            face->dance_rate += (rate - face->dance_rate) * (1.0f - expf(-dt / 140.0f));
            face->dance_phase = phase;
        }
    } else {
        face->dance_phase += face->dance_rate * dt;
    }
    face->dance_phase -= 2.0f * floorf(face->dance_phase * 0.5f);
    if (locked)
        face->dance_amount = fminf(1.0f, face->dance_amount + dt / DANCE_TRANSITION_MS);
    else
        face->dance_amount = fmaxf(0.0f, face->dance_amount - dt / DANCE_TRANSITION_MS);
}

/* Параметры позы сглаживаются одинаково при любой частоте вызовов */
void Pet_Animate(const Pet_t *pet, Face_t *face, int64_t now_ms)
{
    float t = (now_ms % 60000) * 0.001f;
    float beat = (now_ms - pet->since_ms) * 0.001f;
    float eye = 27, width = 24, mouth = 7, smile = 8, blush = 2, tilt = 0, lift = 0;
    switch (pet->mood) {
    case PET_HAPPY: eye = 15; smile = 30; blush = 15; lift = -6 * fabsf(sinf(beat * 6)); break;
    case PET_WINK: tilt = 12; smile = 19; blush = 8; break;
    case PET_LOVE: eye = 28; smile = 25; blush = 19; lift = -4 * sinf(beat * 5); break;
    case PET_GIGGLE: eye = 13; mouth = 18; smile = 22; blush = 18; lift = -9 * fabsf(sinf(beat * 10)); break;
    case PET_DIZZY: eye = 31; width = 30; mouth = 13; smile = 1; tilt = 10 * sinf(beat * 6); break;
    case PET_SURPRISED: eye = 37; width = 33; mouth = 17; smile = 0; lift = -9 * expf(-beat * 4); break;
    case PET_CURIOUS: tilt = 9; width = 21; break;
    case PET_SHY: eye = 14; blush = 23; tilt = -8; mouth = 3; smile = 3; lift = 7; break;
    case PET_DROWSY: eye = 9; mouth = 8 + 4 * sinf(t * 2); break;
    case PET_SLEEP: eye = 2; mouth = 4; smile = 2; break;
    case PET_WAKE: eye = 33; blush = 7; break;
    case PET_LISTEN: eye = 30; tilt = 5; smile = 3; break;
    case PET_TALK: mouth = 12 + 6 * sinf(t * 17); break;
    case PET_LOUD: width = 24; eye = 14; tilt = -12; mouth = 17; lift = 5 * sinf(beat * 24); break;
    case PET_DANCE: smile = 15; break;
    default: break;
    }
    /* Короткий моргательный цикл не требует отдельного таймера */
    int blink = now_ms % 3871;
    if (blink < 150 && pet->mood != PET_SLEEP && pet->mood != PET_WINK)
        eye *= 0.08f + 0.92f * fabsf((float)blink - 75.0f) / 75;
    float dt = fmaxf(0.0f, now_ms - face->last_ms);
    float mix = 1 - expf(-dt / 65.0f);
    /* После скрытия лица танец снова плавно входит в текущую долю. */
    if (!face->last_ms || dt > 250) {
        face->dance_amount = 0;
        face->dance_rate = 0;
        dt = 16.0f;
    }
    Dance(pet, face, now_ms, dt);
    face->last_ms = now_ms;
    face->eye += (eye - face->eye) * mix;
    face->width += (width - face->width) * mix;
    face->mouth += (mouth - face->mouth) * mix;
    face->smile += (smile - face->smile) * mix;
    face->tilt += (tilt - face->tilt) * mix;
    face->blush += (blush - face->blush) * mix;
    face->lift += (lift + 2.5f * sinf(t * 1.8f) - face->lift) * mix;
    /* Замедление у краев и легкое оседание на опорной стороне. */
    float amount = face->dance_amount * face->dance_amount * (3.0f - 2.0f * face->dance_amount);
    float side = cosf(3.14159265f * face->dance_phase);
    face->sway = 10.0f * amount * side;
    face->dance_lift = amount * (1.8f * (2.0f * side * side - 1.0f) - face->lift);
    face->dance_lean = 2.5f * amount * cosf(3.14159265f * (face->dance_phase - 0.12f));
    face->x += (pet->gaze_x - face->x) * mix;
    face->y += (pet->gaze_y - face->y) * mix;
}
