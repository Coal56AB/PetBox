#include <assert.h>
#include "app/voice_command.h"

int main(void)
{
    VoicePlan_t plan;
    assert(VoiceCommand_Plan("PLAN ALARM TOMORROW 540;REMINDER TODAY 0;MUSIC SEEK -10", false, &plan));
    assert(plan.count == 3);
    assert(plan.steps[0].command == VOICE_COMMAND_ALARM_TOMORROW && plan.steps[0].value == 540);
    assert(plan.steps[1].command == VOICE_COMMAND_REMINDER_TODAY && plan.steps[1].value == 0);
    assert(plan.steps[2].command == VOICE_COMMAND_MUSIC_SEEK && plan.steps[2].value == -10);
    assert(VoiceCommand_Plan("PLAN STOPWATCH START;POMODORO RESET;REC PLAY;MESSAGE REPLY", false, &plan));
    assert(plan.steps[0].command == VOICE_COMMAND_STOPWATCH_START);
    assert(plan.steps[1].command == VOICE_COMMAND_POMODORO_RESET);
    assert(plan.steps[2].command == VOICE_COMMAND_REC_PLAY);
    assert(plan.steps[3].command == VOICE_COMMAND_MESSAGE_REPLY);
    assert(VoiceCommand_Plan("PLAN MUSIC SEEK 300;VOLUME SET 70", true, &plan));
    assert(VoiceCommand_MusicPlan("PLAN MUSIC SEEK 30;VOLUME SET 70", &plan));
    assert(plan.count == 2 && plan.steps[0].value == 30 && plan.steps[1].value == 70);
    assert(VoiceCommand_MusicPlan("следующий трек", &plan));
    assert(plan.count == 1 && plan.steps[0].command == VOICE_COMMAND_MUSIC_NEXT);
    assert(VoiceCommand_MusicPlan("MUSIC ORDER SHUFFLE", &plan));
    assert(plan.count == 1 && plan.steps[0].music.kind == VOICE_MUSIC_ORDER);
    assert(!VoiceCommand_MusicPlan("запусти таймер", &plan));
    assert(!VoiceCommand_MusicPlan("PLAN VOLUME UP;OPEN PLAYER", &plan));
    assert(!VoiceCommand_MusicPlan("HEARD:луна", &plan));
    assert(!VoiceCommand_MusicPlan("NO_COMMAND", &plan));
    assert(VoiceCommand_Plan("PLAN OPEN CLOCK", false, &plan));
    assert(plan.steps[0].command == VOICE_COMMAND_OPEN && plan.steps[0].value == VOICE_VIEW_CLOCK);
    assert(!VoiceCommand_Plan("PLAN OPEN CLOCK", true, &plan));
    assert(!VoiceCommand_Plan("PLAN MUSIC PLAY;ALARM TOMORROW 540", true, &plan));
    assert(!VoiceCommand_Plan("PLAN MESSAGE NEW", true, &plan));
    assert(!VoiceCommand_Plan("PLAN REC START", true, &plan));
    assert(!VoiceCommand_Plan("PLAN ALARM TODAY 1440", false, &plan));
    assert(!VoiceCommand_Plan("PLAN ALARM OFF 0", false, &plan));
    assert(!VoiceCommand_Plan("PLAN REMINDER OFF 4", false, &plan));
    assert(!VoiceCommand_Plan("PLAN MUSIC SEEK -301", false, &plan));
    assert(!VoiceCommand_Plan("PLAN MUSIC SEEK -0", false, &plan));
    assert(!VoiceCommand_Plan("PLAN TIMER MINUTES 5;ALARM TOMORROW 540x", false, &plan));
    VoiceMusicAction_t start = VoiceCommand_Music("MUSIC START YANDEX");
    assert(start.kind == VOICE_MUSIC_START_SOURCE && start.origin == MUSIC_ORIGIN_YANDEX);
    assert(VoiceCommand_Plan("PLAN MUSIC START VK;MUSIC PLAY", true, &plan));
    assert(plan.steps[0].music.kind == VOICE_MUSIC_START_SOURCE);
    assert(plan.steps[0].music.origin == MUSIC_ORIGIN_VK);
    assert(VoiceCommand_Music("MUSIC START LOCAL").origin == MUSIC_ORIGIN_LOCAL);
    assert(VoiceCommand_Music("MUSIC START YANDEX ").kind == VOICE_MUSIC_NONE);
    assert(!VoiceCommand_Plan("PLAN MUSIC START OTHER", false, &plan));
    VoiceMusicAction_t found = VoiceCommand_Music("MUSIC FIND 0123456789abcdef0123456789abcdef");
    assert(found.kind == VOICE_MUSIC_FIND && found.origin == MUSIC_ORIGIN_YANDEX);
    assert(VoiceCommand_Plan("PLAN MUSIC FIND VK 0123456789abcdef0123456789abcdef;MUSIC ORDER REPEAT", false, &plan));
    assert(plan.steps[0].music.kind == VOICE_MUSIC_FIND && plan.steps[0].music.origin == MUSIC_ORIGIN_VK);
    assert(VoiceCommand_Music("MUSIC FIND OTHER 0123456789abcdef0123456789abcdef").kind == VOICE_MUSIC_NONE);
    assert(found.ticket[0] == '0' && found.ticket[MUSIC_TICKET_BYTES - 1] == 0);
    assert(VoiceCommand_Plan("PLAN MUSIC FIND 0123456789abcdef0123456789abcdef", true, &plan));
    assert(plan.steps[0].music.kind == VOICE_MUSIC_FIND);
    assert(VoiceCommand_Music("MUSIC FIND 0123456789ABCDEF0123456789abcdef").kind == VOICE_MUSIC_NONE);
    assert(VoiceCommand_Music("MUSIC FIND 0123456789abcdef0123456789abcdefx").kind == VOICE_MUSIC_NONE);
    return 0;
}
