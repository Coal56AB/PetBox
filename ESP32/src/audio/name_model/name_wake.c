#include "name_wake.h"

#include "vendor/pww_engine.h"
#include "vendor/pww_frontend.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

enum {
    NAME_CLASSES = 34,        // Пустой класс, пробел и 32 русские буквы без ё
    MEL_BANDS = 40,           // Полосы одного входного шага
    NAME_TARGET = 84,         // Максимум букв и пробелов с учётом чтения цифр
    NAME_STATES = 2 * NAME_TARGET + 1,
    NAME_PCM_BLOCK = 512,    // Отсчёты PCM в одном блоке владельца WakeNet
    NAME_QUIET_BLOCKS = 20,   // Блоки PCM по 32 мс до окончания обращения в тишине
    NAME_QUIET_WORD_GAP = 10, // Пауза между частями короткого имени, блоки по 32 мс
    NAME_QUIET_LONG_WORD_GAP = 15, // Допуск провала между слогами длинного имени, блоки по 32 мс
    NAME_QUIET_SHORT_LETTERS = 4, // Длина короткого имени с проверкой различимых букв
    NAME_QUIET_SHORT_MIN_BLOCKS = 6, // Минимум активных блоков по 32 мс для короткого имени
    NAME_QUIET_WEAK_BLOCKS = 16, // Граница короткого слабого совпадения, блоки по 32 мс
    NAME_MUSIC_QUIET_BLOCKS = 6, // Тихие блоки PCM по 32 мс после имени на цифровой опоре
    NAME_ANALOG_QUIET_BLOCKS = 9, // Блоки по 32 мс после признака речи на аналоговой опоре
    NAME_ANALOG_LONG_BLOCKS = 21, // Блоки по 32 мс для строгого сравнения короткого имени
    NAME_MIN_LIMIT = 115,     // Предел длительности короткого имени, блоки PCM
    NAME_BLOCKS_PER_SYMBOL = 6, // Запас времени на букву или пробел длинного имени, блоки PCM
    NAME_START_MIN = 24,      // Минимальный средний модуль PCM16 в тишине
    NAME_MUSIC_START_MIN = 55 // Минимальный средний модуль PCM16 после подавления музыки
};

typedef struct {
    uint8_t label[NAME_STATES]; // Класс по индексу состояния CTC
    float score[NAME_STATES];   // Лучшая оценка пути по индексу состояния CTC
    float last_gap, blank_gap;  // Разрыв логитов последней буквы на двух завершающих путях
    unsigned count;           // Число состояний
} NameTarget_t;

typedef struct {
    NameTarget_t target;      // Полное заданное имя
    float pending[MEL_BANDS];  // Первый мел-кадр пары по индексу полосы
    int16_t history[NAME_WAKE_HISTORY_BLOCKS][NAME_PCM_BLOCK]; // Предыстория по номеру блока и отсчёта PCM16
    float start_pending[MEL_BANDS]; // Незавершённый мел-кадр начальной тишины
    unsigned position;       // Следующий блок записи в историю
    unsigned recent;         // Доступные блоки предыстории по 32 мс
    unsigned active;         // Блоки PCM с начала текущей реплики
    unsigned quiet;          // Тихие блоки после последней активности
    uint32_t heard_letters;   // Русские буквы, получившие лучший логит хотя бы в одном кадре
    float background;        // Средний модуль PCM16 фонового шума
    bool music;              // Признак действующего акустического тракта
    bool analog;             // Границы имени определяются по внешней речи AEC
    bool half;               // Первый мел-кадр пары уже получен
    bool start_half;         // В начальной тишине осталось полпары кадров
    bool prepared;           // Начальная тишина рассчитана для текущей модели
    bool separated;          // Между голосовыми блоками обнаружена длинная пауза
    bool discard;            // Длинная реплика должна закончиться перед новой попыткой
    bool quiet_ending;       // Путь последней буквы короткого однословного имени в тишине
} NameDetector_t;

static pww_engine_t *engine;
static NameDetector_t *detector;
static unsigned retry_blocks; // Порции завершённого кандидата вместе с предысторией
static void MelFrame(const float *frame, void *unused);

/* Русские имена используют исходные буквы. Латиница получает русское чтение. */
static const char *const latin[] = { // Русское чтение буквы A + индекс
    "а", "б", "к", "д", "е", "ф", "г", "х", "и", "дж", "к", "л", "м",
    "н", "о", "п", "к", "р", "с", "т", "у", "в", "в", "кс", "й", "з"
};
static const char *const digits[] = { // Русское чтение цифры по её значению
    "ноль", "один", "два", "три", "четыре", "пять", "шесть", "семь", "восемь", "девять"
};

bool NameWake_Default(const char *name)
{
    return !name[0] || !strcasecmp(name, "esp");
}

/* Двухбайтный UTF-8 сопоставляется непрерывному диапазону модели. */
static unsigned RussianClass(const unsigned char **input)
{
    unsigned first = *(*input)++;
    if (first == ' ')
        return 1;
    if (first != 0xd0 && first != 0xd1)
        return 0;
    unsigned second = **input;
    if (second < 0x80 || second > 0xbf)
        return 0;
    ++*input;
    unsigned letter = (first & 31u) << 6 | (second & 63u);
    if (letter == 0x401 || letter == 0x451)
        letter = 0x435;
    if (letter >= 0x410 && letter <= 0x42f)
        letter += 32;
    return letter >= 0x430 && letter <= 0x44f ? 2 + letter - 0x430 : 0;
}

static bool AppendLabel(NameTarget_t *target, unsigned label)
{
    if (!label || target->count + 2 > NAME_STATES)
        return false;
    target->label[target->count++] = label;
    target->label[target->count++] = 0;
    return true;
}

static bool Encode(NameTarget_t *target, const char *part)
{
    const unsigned char *cursor = (const unsigned char *)part;
    unsigned previous = ' ';
    while (*cursor) {
        const unsigned char *next = cursor;
        const char *pronunciation = NULL;
        unsigned ch = *cursor;
        bool digit = ch >= '0' && ch <= '9';
        bool previous_digit = previous >= '0' && previous <= '9';
        // Цифры звучат отдельными словами даже внутри имени.
        if ((digit || previous_digit) && ch != ' ' && previous != ' ' && !AppendLabel(target, 1))
            return false;
        if (ch >= 'A' && ch <= 'Z')
            ch += 'a' - 'A';
        if (ch >= 'a' && ch <= 'z')
            pronunciation = latin[ch - 'a'];
        else if (digit)
            pronunciation = digits[ch - '0'];
        if (pronunciation) {
            next = (const unsigned char *)pronunciation;
            ++cursor;
        }
        do {
            if (!AppendLabel(target, RussianClass(&next)))
                return false;
        } while (pronunciation && *next);
        if (!pronunciation)
            cursor = next;
        previous = ch;
    }
    return true;
}

/* Безударное чтение русского имени меняет отдельные гласные при распознавании. */
static unsigned SpokenClass(unsigned label)
{
    switch (label) {
    case 2 + 0x043e - 0x0430:
        return 2;
    case 2 + 0x0438 - 0x0430:
    case 2 + 0x044d - 0x0430:
        return 2 + 0x0435 - 0x0430;
    default:
        return label;
    }
}

bool NameWake_MatchesText(const char *name, const char *transcript)
{
    NameTarget_t expected = { .count = 1 };
    NameTarget_t actual = { .count = 1 };
    bool standard = NameWake_Default(name);
    if (!Encode(&expected, standard ? "привет есп" : name) || !Encode(&actual, transcript) || actual.count < 3)
        return false;
    // Несколько обращений подряд могут прийти с сервера одной репликой.
    unsigned stride = expected.count + 1;
    if (!standard && actual.count > expected.count && (actual.count + 1) % stride == 0) {
        unsigned offset = 0;
        while (!memcmp(actual.label + offset, expected.label, expected.count)) {
            offset += expected.count;
            if (offset == actual.count)
                return true;
            if (actual.label[offset] != 1)
                break;
            ++offset;
        }
    }
    // Шлюз иногда делит длинное однословное имя на два фонетических слова.
    if (expected.count / 2 >= 6 && !memchr(expected.label, 1, expected.count)) {
        uint8_t *space = memchr(actual.label, 1, actual.count);
        if (space) {
            size_t remaining = actual.count - (size_t)(space - actual.label) - 2;
            if (!memchr(space + 2, 1, remaining)) {
                memmove(space, space + 2, remaining);
                actual.count -= 2;
            }
        }
    }
    unsigned left = expected.count / 2;
    unsigned right = actual.count / 2;
    if (expected.count == actual.count && !memcmp(expected.label, actual.label, expected.count))
        return true;
    if (left < 6 || left + 1 < right || right + 1 < left)
        return false;
    unsigned i = 0, j = 0;
    bool edited = false;
    while (i < left && j < right) {
        unsigned value = SpokenClass(expected.label[i * 2 + 1]);
        unsigned heard = SpokenClass(actual.label[j * 2 + 1]);
        if (value == heard) {
            ++i;
            ++j;
        } else {
            if (edited || standard || value == 1 || heard == 1)
                return false;
            edited = true;
            i += left >= right;
            j += right >= left;
        }
    }
    return left - i + right - j <= (unsigned)(!edited && !standard);
}

static void BeginTarget(NameTarget_t *target)
{
    target->last_gap = target->blank_gap = INFINITY;
    target->score[0] = 0;
    for (unsigned index = 1; index < target->count; ++index)
        target->score[index] = -INFINITY;
}

bool NameWake_Set(const char *name)
{
    if (!engine)
        engine = pww_engine_create();
    if (!detector)
        detector = heap_caps_calloc(1, sizeof(*detector), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!engine || !detector || !pww_frontend_init())
        return false;
    if (!detector->prepared) {
        static const float silence[160]; // Тишина для начального состояния модели
        for (unsigned index = 0; index < 24; ++index)
            pww_frontend_push(silence, 160, MelFrame, NULL);
        pww_frontend_save_start();
        pww_engine_save_start(engine);
        detector->start_half = detector->half;
        memcpy(detector->start_pending, detector->pending, sizeof(detector->pending));
        detector->prepared = true;
    }
    NameTarget_t *target = &detector->target;
    target->label[0] = 0;
    target->count = 1;
    return Encode(target, name) && target->count > 1;
}

void NameWake_Reset(void)
{
    retry_blocks = 0;
    if (!engine || !detector)
        return;
    detector->position = detector->recent = 0;
    detector->active = detector->quiet = 0;
    detector->half = detector->discard = false;
}

/* Кадр оценивается относительно лучшего класса. Обход с конца сохраняет предыдущие состояния. */
static void Advance(NameTarget_t *target, const float *frame, float best)
{
    for (unsigned position = target->count; position > 0; --position) {
        unsigned index = position - 1;
        unsigned label = target->label[index];
        float score = target->score[index];
        if (index)
            score = fmaxf(score, target->score[index - 1]);
        if (index >= 2 && label && label != target->label[index - 2])
            score = fmaxf(score, target->score[index - 2]);
        target->score[index] = score + frame[label] - best;
    }
}

/* Подтверждение последней буквы следует за тем же путём, что и оценка имени. */
static void AdvanceEnding(NameTarget_t *target, const float *frame, float best)
{
    unsigned blank = target->count - 1; // Последний пропуск
    unsigned letter = blank - 1; // Последняя буква
    if (target->score[letter] > target->score[blank])
        target->blank_gap = target->last_gap;
    bool stays = target->score[letter] >= target->score[letter - 1] &&
        (target->label[letter] == target->label[letter - 2] || target->score[letter] >= target->score[letter - 2]);
    float gap = best - frame[target->label[letter]];
    target->last_gap = stays ? fminf(target->last_gap, gap) : gap;
}

static void ScoreFrame(const float *frame)
{
    unsigned best = 0;
    for (unsigned label = 1; label < NAME_CLASSES; ++label) {
        if (frame[label] > frame[best])
            best = label;
    }
    if (best >= 2)
        detector->heard_letters |= UINT32_C(1) << (best - 2);
    if (detector->quiet_ending)
        AdvanceEnding(&detector->target, frame, frame[best]);
    Advance(&detector->target, frame, frame[best]);
}

static void MelFrame(const float *frame, void *unused)
{
    (void)unused;
    if (!detector->half) {
        memcpy(detector->pending, frame, sizeof(detector->pending));
        detector->half = true;
        return;
    }
    float result[NAME_CLASSES]; // Логиты по номеру класса
    detector->half = false;
    if (pww_engine_step(engine, detector->pending, frame, result) == 0)
        ScoreFrame(result);
}

static void FeedModel(const int16_t samples[NAME_PCM_BLOCK])
{
    float frame[160]; // Рабочая порция отсчётов от -1 до 1
    for (unsigned offset = 0; offset < NAME_PCM_BLOCK; offset += 160) {
        unsigned length = NAME_PCM_BLOCK - offset < 160 ? NAME_PCM_BLOCK - offset : 160;
        for (unsigned index = 0; index < length; ++index)
            frame[index] = samples[offset + index] / 32768.0f;
        pww_frontend_push(frame, length, MelFrame, NULL);
    }
}

static float Distance(const NameTarget_t *target)
{
    unsigned end = target->count - 1;
    return -fmaxf(target->score[end - 1], target->score[end]) / (end / 2);
}

unsigned NameWake_RetryBlocks(void)
{
    return retry_blocks;
}

bool NameWake_Feed(const int16_t *samples, unsigned count, bool music, int near_blocks)
{
    retry_blocks = 0;
    if (count != NAME_PCM_BLOCK)
        return false;
    bool analog = near_blocks >= 0;
    if (detector->music != music || detector->analog != analog) {
        detector->music = music;
        detector->analog = analog;
        detector->background = 0;
    }
    unsigned sum = 0;
    for (unsigned index = 0; index < count; ++index)
        sum += abs(samples[index]);
    float mean = (float)sum / count;
    unsigned quiet_limit = analog ? NAME_ANALOG_QUIET_BLOCKS :
        music ? NAME_MUSIC_QUIET_BLOCKS : NAME_QUIET_BLOCKS;
    // В тишине тихое имя лишь подаётся модели. Подтверждение по буквам и расстоянию остаётся строгим.
    float gate = music ? fmaxf(NAME_MUSIC_START_MIN, detector->background * 2.4f + 12) :
        fmaxf(NAME_START_MIN, detector->background * 1.6f + 7);
    bool voice = analog ? near_blocks >= NAME_WAKE_ANALOG_NEAR_BLOCKS : mean >= gate;
    if (voice) {
        // Пауза в конце только завершает фразу. Разрыв учитывается при возобновлении голоса.
        // Тихий согласный в длинном имени может разделить последовательность активных блоков.
        unsigned word_gap = detector->target.count / 2 >= 5 ? NAME_QUIET_LONG_WORD_GAP : NAME_QUIET_WORD_GAP;
        if (!music && !analog && detector->active && detector->quiet >= word_gap)
            detector->separated = true;
        detector->quiet = 0;
    }
    // После слишком длинной активности оценка постоянного шума в тишине снова обновляется.
    if (!detector->active && (!voice || (!music && !analog && detector->discard)))
        detector->background += .025f * (mean - detector->background);
    if (!voice && detector->quiet < quiet_limit)
        ++detector->quiet;
    if (detector->quiet == quiet_limit)
        detector->discard = false;

    if (!detector->discard && voice && !detector->active) {
        pww_engine_reset(engine);
        pww_frontend_reset();
        detector->half = detector->start_half;
        memcpy(detector->pending, detector->start_pending, sizeof(detector->pending));
        detector->separated = false;
        detector->heard_letters = 0;
        detector->quiet_ending = !music && !analog && detector->target.count / 2 == NAME_QUIET_SHORT_LETTERS &&
            !memchr(detector->target.label, 1, detector->target.count);
        BeginTarget(&detector->target);
        for (unsigned index = 0; index < detector->recent; ++index) {
            unsigned age = detector->recent - index;
            FeedModel(detector->history[(detector->position + NAME_WAKE_HISTORY_BLOCKS - age) % NAME_WAKE_HISTORY_BLOCKS]);
        }
        detector->active = 1;
    }
    memcpy(detector->history[detector->position], samples, sizeof(detector->history[0]));
    detector->position = (detector->position + 1) % NAME_WAKE_HISTORY_BLOCKS;
    if (detector->recent < NAME_WAKE_HISTORY_BLOCKS)
        ++detector->recent;
    if (!detector->active)
        return false;
    FeedModel(samples);
    unsigned letters = detector->target.count / 2;
    unsigned limit_blocks = letters * NAME_BLOCKS_PER_SYMBOL + quiet_limit;
    if (limit_blocks < NAME_MIN_LIMIT)
        limit_blocks = NAME_MIN_LIMIT;
    if (++detector->active > limit_blocks) {
        detector->active = 0;
        detector->discard = true;
        return false;
    }
    if (detector->quiet < quiet_limit)
        return false;

    unsigned active = detector->active - detector->quiet;
    unsigned completed = detector->active - 1;
    detector->active = 0;
    float distance = Distance(&detector->target);
    bool single_word = memchr(detector->target.label, 1, detector->target.count) == NULL;
    // В тишине длинное однословное имя требует подтверждения всех частей слова.
    float limit = fminf(2.65f, 1.65f + .24f * letters);
    if (!music && !analog && single_word && letters >= 5)
        limit = fminf(limit, 2.05f);
    // У короткого имени похожая чужая реплика требует более строгого совпадения.
    if (!music && !analog && single_word && letters == NAME_QUIET_SHORT_LETTERS)
        limit = 1.85f;
    // Для длинной реплики поверх музыки короткое имя требует большей уверенности.
    if (analog && letters == 4 && active >= NAME_ANALOG_LONG_BLOCKS)
        limit = 1.8f;
    // У короткого всплеска поверх музыки нет длительности полного имени.
    unsigned minimum = music ? (letters < 4 ? 4 : letters) : 3;
    // Пять активных блоков клавиатурного шума дали ложное короткое имя в тихой комнате.
    if (!music && !analog && single_word && letters == NAME_QUIET_SHORT_LETTERS)
        minimum = NAME_QUIET_SHORT_MIN_BLOCKS;
    // В тишине разнесённые во времени звуки не складываются в однословное имя.
    bool continuous = music || analog || !detector->separated || !single_word;
    bool matched = active >= minimum && distance <= limit && continuous;
    bool weak_music = music && distance > 2.0f;
    bool check_letters = !analog || weak_music;
    if (matched && check_letters && single_word && letters == NAME_QUIET_SHORT_LETTERS) {
        // Сходный шум проходит по пути CTC без отчётливого подтверждения букв имени.
        uint32_t expected = 0;
        for (unsigned index = 1; index < detector->target.count; index += 2)
            expected |= UINT32_C(1) << (detector->target.label[index] - 2);
        uint32_t heard = detector->heard_letters & expected;
        // Повторы букв модель сливает, поэтому проверка применяется к разным буквам.
        if (__builtin_popcount(expected) == NAME_QUIET_SHORT_LETTERS) {
            // Последняя буква отличает имя от похожего слова с тем же началом.
            uint32_t ending = UINT32_C(1) << (detector->target.label[detector->target.count - 2] - 2);
            // Сильное совпадение поверх цифровой опоры всё равно подтверждается буквой имени.
            unsigned required = weak_music ? 3 : music ? 1 : 2;
            unsigned distinct = __builtin_popcount(heard);
            bool end_heard = (heard & ending) != 0;
            if (!end_heard && !music && !analog && detector->quiet_ending && distinct >= required) {
                unsigned end = detector->target.count - 1;
                float gap = detector->target.score[end - 1] >= detector->target.score[end] ?
                    detector->target.last_gap : detector->target.blank_gap;
                end_heard = gap <= 1.0f;
            }
            // Сильный путь по целому имени компенсирует неразличимую последнюю гласную.
            bool strong_quiet = !music && !analog && (distance <= .90f ||
                (distance <= 1.50f && distinct >= 3));
            matched = distinct >= required && ((music && !weak_music) || end_heard || strong_quiet);
            // Слабое краткое совпадение двух букв оказалось чужим обращением к соседней колонке.
            if (!music && !analog && distinct == 2 && active < NAME_QUIET_WEAK_BLOCKS && distance > 1.65f)
                matched = false;
#ifdef PETBOX_AUDIO_DIAG
            ESP_LOGI("wake_name", "Name letters=%u end=%u required=%u", distinct, (unsigned)end_heard, required);
#endif
        }
    }
#ifdef PETBOX_AUDIO_DIAG
    ESP_LOGI("wake_name", "Name distance=%.2f blocks=%u match=%u", distance, active, (unsigned)matched);
#else
    if (matched && !music && !analog)
        ESP_LOGI("wake_name", "Quiet match distance=%.2f blocks=%u", (double)distance, active);
#endif
    // У близкого кандидата есть длительность имени, даже если буквенная проверка его отклонила.
    if (!matched && analog && music && active >= minimum && distance <= limit)
        retry_blocks = completed + NAME_WAKE_HISTORY_BLOCKS + 2;
    return matched;
}
