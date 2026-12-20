#include "voice_command.h"

#include <stdbool.h>
#include <string.h>

enum { VOICE_TEXT_BYTES = 96 }; // Предел входной строки без завершающего нуля, байты

VoiceCommand_t VoiceCommand_Parse(const char *text)
{
    static const char *const phrases[] = { // Фраза в нижнем регистре по номеру команды
        [VOICE_COMMAND_VOLUME_UP] = "громче",
        [VOICE_COMMAND_VOLUME_DOWN] = "тише",
        [VOICE_COMMAND_MUSIC_PLAY] = "включи музыку",
        [VOICE_COMMAND_MUSIC_PAUSE] = "пауза музыки",
        [VOICE_COMMAND_TIMER_START] = "запусти таймер",
        [VOICE_COMMAND_TIMER_PAUSE] = "пауза таймера",
        [VOICE_COMMAND_MUSIC_STOP] = "останови музыку",
        [VOICE_COMMAND_MUSIC_NEXT] = "следующий трек",
        [VOICE_COMMAND_MUSIC_PREVIOUS] = "предыдущий трек"
    };
    if (!text)
        return VOICE_COMMAND_NONE;

    size_t length = 0;
    while (length <= VOICE_TEXT_BYTES && text[length])
        ++length;
    if (length > VOICE_TEXT_BYTES)
        return VOICE_COMMAND_NONE;

    char normalized[VOICE_TEXT_BYTES + 1]; // UTF-8 после приведения регистра, по индексу байта
    size_t written = 0;
    bool space = false;
    const unsigned char *input = (const unsigned char *)text;
    for (size_t index = 0; index < length; ++index) {
        unsigned byte = input[index];
        if (byte == ' ') {
            space = written != 0;
            continue;
        }
        /* Единственный знак допустим после последнего слова. */
        if (byte == '.' || byte == '!' || byte == '?') {
            while (index + 1 < length && input[index + 1] == ' ')
                ++index;
            if (index + 1 != length)
                return VOICE_COMMAND_NONE;
            break;
        }

        if (space) {
            normalized[written++] = ' ';
            space = false;
        }
        if ((byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z')) {
            normalized[written++] = byte <= 'Z' ? byte + ('a' - 'A') : byte;
            continue;
        }
        /* Русские буквы и Ё занимают два байта; остальные последовательности отклоняются. */
        if ((byte != 0xd0 && byte != 0xd1) || index + 1 == length)
            return VOICE_COMMAND_NONE;
        unsigned next = input[++index];
        if ((next & 0xc0) != 0x80)
            return VOICE_COMMAND_NONE;
        unsigned letter = ((byte & 0x1f) << 6) | (next & 0x3f);
        if (letter >= 0x410 && letter <= 0x42f)
            letter += 0x20;
        if (letter == 0x401)
            letter = 0x451;
        if ((letter < 0x430 || letter > 0x44f) && letter != 0x451)
            return VOICE_COMMAND_NONE;
        normalized[written++] = 0xc0 | (letter >> 6);
        normalized[written++] = 0x80 | (letter & 0x3f);
    }

    normalized[written] = '\0';
    for (unsigned command = 1; command < sizeof(phrases) / sizeof(*phrases); ++command) {
        if (!strcmp(normalized, phrases[command]))
            return command;
    }
    return VOICE_COMMAND_NONE;
}

/* Десятичный аргумент занимает целое поле и не выходит за предел uint32_t. */
static bool VoiceUnsigned(const char **text, uint32_t *value)
{
    const char *input = *text;
    if (*input < '0' || *input > '9')
        return false;
    uint32_t parsed = 0;
    do {
        unsigned digit = *input++ - '0';
        if (parsed > (UINT32_MAX - digit) / 10)
            return false;
        parsed = parsed * 10 + digit;
    } while (*input >= '0' && *input <= '9');
    *text = input;
    *value = parsed;
    return true;
}

VoiceMusicAction_t VoiceCommand_Music(const char *text)
{
    static const char select[] = "MUSIC SELECT "; // Префикс поколения и индекса
    static const char order[] = "MUSIC ORDER "; // Префикс режима
    static const char start[] = "MUSIC START "; // Префикс пуска выбранного источника
    static const char find[] = "MUSIC FIND "; // Префикс найденной композиции
    static const char *const origins[MUSIC_ORIGIN_COUNT] = { "LOCAL", "YANDEX", "VK" }; // Название по источнику
    static const char *const modes[PLAY_ORDER_COUNT] = {
        [PLAY_ORDER_SINGLE] = "SINGLE",
        [PLAY_ORDER_REPEAT] = "TRACK",
        [PLAY_ORDER_SHUFFLE] = "SHUFFLE",
        [PLAY_ORDER_REPEAT_ALL] = "REPEAT",
    };
    if (text && !strncmp(text, select, sizeof(select) - 1)) {
        text += sizeof(select) - 1;
        uint32_t generation, index;
        if (VoiceUnsigned(&text, &generation) && generation && *text++ == ' ' &&
            VoiceUnsigned(&text, &index) && index < AUDIO_TRACK_LIMIT && !*text)
            return (VoiceMusicAction_t){ .kind = VOICE_MUSIC_SELECT, .generation = generation, .index = index };
    } else if (text && !strncmp(text, order, sizeof(order) - 1)) {
        text += sizeof(order) - 1;
        for (unsigned mode = 0; mode < PLAY_ORDER_COUNT; ++mode)
            if (!strcmp(text, modes[mode]))
                return (VoiceMusicAction_t){ .kind = VOICE_MUSIC_ORDER, .order = mode };
    } else if (text && !strncmp(text, start, sizeof(start) - 1)) {
        text += sizeof(start) - 1;
        for (unsigned index = 0; index < MUSIC_ORIGIN_COUNT; ++index)
            if (!strcmp(text, origins[index]))
                return (VoiceMusicAction_t){ .kind = VOICE_MUSIC_START_SOURCE, .origin = index };
    } else if (text && !strncmp(text, find, sizeof(find) - 1)) {
        text += sizeof(find) - 1;
        MusicOrigin_t origin = MUSIC_ORIGIN_YANDEX;
        if (!strncmp(text, "VK ", 3)) {
            origin = MUSIC_ORIGIN_VK;
            text += 3;
        }
        size_t length = strspn(text, "0123456789abcdef");
        if (length == MUSIC_TICKET_BYTES - 1 && !text[length]) {
            VoiceMusicAction_t action = { .kind = VOICE_MUSIC_FIND, .origin = origin };
            memcpy(action.ticket, text, sizeof(action.ticket));
            return action;
        }
    }
    return (VoiceMusicAction_t){0};
}

static VoicePlanStep_t PlanStep(const char *text, bool music_only)
{
    static const char *const names[] = { // Базовые действия по значению VoiceCommand_t
        [VOICE_COMMAND_VOLUME_UP] = "VOLUME UP",
        [VOICE_COMMAND_VOLUME_DOWN] = "VOLUME DOWN",
        [VOICE_COMMAND_MUSIC_PLAY] = "MUSIC PLAY",
        [VOICE_COMMAND_MUSIC_PAUSE] = "MUSIC PAUSE",
        [VOICE_COMMAND_MUSIC_STOP] = "MUSIC STOP",
        [VOICE_COMMAND_MUSIC_NEXT] = "MUSIC NEXT",
        [VOICE_COMMAND_MUSIC_PREVIOUS] = "MUSIC PREVIOUS",
        [VOICE_COMMAND_TIMER_START] = "TIMER START",
        [VOICE_COMMAND_TIMER_PAUSE] = "TIMER PAUSE",
        [VOICE_COMMAND_TIMER_RESET] = "TIMER RESET",
        [VOICE_COMMAND_DND_ON] = "DND ON",
        [VOICE_COMMAND_DND_OFF] = "DND OFF",
        [VOICE_COMMAND_ALARM_STOP] = "ALARM STOP",
        [VOICE_COMMAND_ALARM_SNOOZE] = "ALARM SNOOZE",
        [VOICE_COMMAND_REC_START] = "REC START",
        [VOICE_COMMAND_REC_STOP] = "REC STOP",
        [VOICE_COMMAND_REC_PLAY] = "REC PLAY",
        [VOICE_COMMAND_MESSAGE_PLAY] = "MESSAGE PLAY",
        [VOICE_COMMAND_MESSAGE_REPEAT] = "MESSAGE REPEAT",
        [VOICE_COMMAND_MESSAGE_STOP] = "MESSAGE STOP",
        [VOICE_COMMAND_MESSAGE_NEW] = "MESSAGE NEW",
        [VOICE_COMMAND_MESSAGE_REPLY] = "MESSAGE REPLY",
        [VOICE_COMMAND_STOPWATCH_START] = "STOPWATCH START",
        [VOICE_COMMAND_STOPWATCH_PAUSE] = "STOPWATCH PAUSE",
        [VOICE_COMMAND_STOPWATCH_RESET] = "STOPWATCH RESET",
        [VOICE_COMMAND_POMODORO_START] = "POMODORO START",
        [VOICE_COMMAND_POMODORO_PAUSE] = "POMODORO PAUSE",
        [VOICE_COMMAND_POMODORO_RESET] = "POMODORO RESET"
    };
    for (unsigned action = 1; action < sizeof(names) / sizeof(*names); ++action) {
        if (names[action] && !strcmp(text, names[action])) {
            if (music_only && strncmp(text, "MUSIC ", 6) && strncmp(text, "VOLUME ", 7))
                return (VoicePlanStep_t){0};
            return (VoicePlanStep_t){ .command = action };
        }
    }
    static const struct {
        const char *prefix; // Префикс перед числовым аргументом
        VoiceCommand_t command; // Действие с аргументом
        unsigned minimum, maximum; // Границы модуля аргумента в единицах команды
    } numbers[] = {
        {"VOLUME SET ", VOICE_COMMAND_VOLUME_SET, 0, 100},
        {"BRIGHTNESS SET ", VOICE_COMMAND_BRIGHTNESS_SET, 0, 100},
        {"TIMER MINUTES ", VOICE_COMMAND_TIMER_MINUTES, 1, 180},
        {"MUSIC SEEK ", VOICE_COMMAND_MUSIC_SEEK, 1, 300},
        {"ALARM TODAY ", VOICE_COMMAND_ALARM_TODAY, 0, 1439},
        {"ALARM TOMORROW ", VOICE_COMMAND_ALARM_TOMORROW, 0, 1439},
        {"ALARM NEXT ", VOICE_COMMAND_ALARM_NEXT, 0, 1439},
        {"ALARM OFF ", VOICE_COMMAND_ALARM_OFF, 1, 3},
        {"REMINDER TODAY ", VOICE_COMMAND_REMINDER_TODAY, 0, 1439},
        {"REMINDER TOMORROW ", VOICE_COMMAND_REMINDER_TOMORROW, 0, 1439},
        {"REMINDER NEXT ", VOICE_COMMAND_REMINDER_NEXT, 0, 1439},
        {"REMINDER OFF ", VOICE_COMMAND_REMINDER_OFF, 1, 3}
    };
    for (unsigned index = 0; index < sizeof(numbers) / sizeof(*numbers); ++index) {
        size_t length = strlen(numbers[index].prefix);
        if (strncmp(text, numbers[index].prefix, length))
            continue;
        const char *argument = text + length;
        uint32_t value;
        bool seek = numbers[index].command == VOICE_COMMAND_MUSIC_SEEK;
        bool backwards = seek && *argument == '-';
        if (backwards)
            ++argument;
        if ((music_only && !seek && numbers[index].command != VOICE_COMMAND_VOLUME_SET) ||
            !VoiceUnsigned(&argument, &value) || *argument ||
            value < numbers[index].minimum || value > numbers[index].maximum)
            return (VoicePlanStep_t){0};
        return (VoicePlanStep_t){ .command = numbers[index].command, .value = backwards ? -(int)value : (int)value };
    }
    static const char *const views[] = { // Название экрана по значению VoiceView_t
        [VOICE_VIEW_CLOCK] = "OPEN CLOCK",
        [VOICE_VIEW_TIMER] = "OPEN TIMER",
        [VOICE_VIEW_ALARMS] = "OPEN ALARMS",
        [VOICE_VIEW_RECORDER] = "OPEN RECORDER",
        [VOICE_VIEW_PLAYER] = "OPEN PLAYER",
        [VOICE_VIEW_MESSAGES] = "OPEN MESSAGES",
        [VOICE_VIEW_SETTINGS] = "OPEN SETTINGS",
        [VOICE_VIEW_WEATHER] = "OPEN WEATHER"
    };
    if (!music_only) {
        for (unsigned view = 1; view < sizeof(views) / sizeof(*views); ++view)
            if (!strcmp(text, views[view]))
                return (VoicePlanStep_t){ .command = VOICE_COMMAND_OPEN, .value = view };
    }
    return (VoicePlanStep_t){ .music = VoiceCommand_Music(text) };
}

bool VoiceCommand_Plan(const char *text, bool music_only, VoicePlan_t *plan)
{
    static const char prefix[] = "PLAN ";
    if (!text || strnlen(text, VOICE_TEXT_BYTES + 1) > VOICE_TEXT_BYTES ||
        strncmp(text, prefix, sizeof(prefix) - 1))
        return false;
    VoicePlan_t parsed = {0};
    text += sizeof(prefix) - 1;
    for (;;) {
        char item[VOICE_TEXT_BYTES + 1]; // Текущее действие без разделителя
        size_t length = strcspn(text, ";");
        if (!length || parsed.count == VOICE_PLAN_STEPS)
            return false;
        memcpy(item, text, length);
        item[length] = '\0';
        VoicePlanStep_t step = PlanStep(item, music_only);
        if (step.command == VOICE_COMMAND_NONE && step.music.kind == VOICE_MUSIC_NONE)
            return false;
        parsed.steps[parsed.count++] = step;
        if (!text[length])
            break;
        text += length + 1;
    }
    *plan = parsed;
    return true;
}

bool VoiceCommand_MusicPlan(const char *text, VoicePlan_t *plan)
{
    if (!text || strnlen(text, VOICE_TEXT_BYTES + 1) > VOICE_TEXT_BYTES)
        return false;
    if (!strncmp(text, "PLAN ", sizeof("PLAN ") - 1))
        return VoiceCommand_Plan(text, true, plan);
    VoicePlanStep_t step = { .music = VoiceCommand_Music(text) };
    if (step.music.kind == VOICE_MUSIC_NONE) {
        step.command = VoiceCommand_Parse(text);
        switch (step.command) {
        case VOICE_COMMAND_MUSIC_PLAY: case VOICE_COMMAND_MUSIC_PAUSE: case VOICE_COMMAND_MUSIC_STOP:
        case VOICE_COMMAND_MUSIC_NEXT: case VOICE_COMMAND_MUSIC_PREVIOUS:
        case VOICE_COMMAND_VOLUME_UP: case VOICE_COMMAND_VOLUME_DOWN:
            break;
        default:
            return false;
        }
    }
    *plan = (VoicePlan_t){ .steps = {step}, .count = 1 };
    return true;
}

const char *VoiceCommand_Answer(const char *text)
{
    static const char prefix[] = "ANSWER ";
    if (!text || strncmp(text, prefix, sizeof(prefix) - 1) != 0)
        return NULL;

    const char *answer = text + sizeof(prefix) - 1;
    const unsigned char *next = (const unsigned char *)answer;
    bool visible = false;
    while (*next) {
        unsigned lead = *next++;
        if (lead >= 0x20 && lead <= 0x7e) {
            visible |= lead != ' ';
            continue;
        }
        /* Диапазон шрифта U+0400–045F занимает D0 80–BF и D1 80–9F. */
        if ((lead != 0xd0 && lead != 0xd1) || *next < 0x80 || *next > (lead == 0xd0 ? 0xbf : 0x9f))
            return NULL;
        ++next;
        visible = true;
    }
    return visible ? answer : NULL;
}
