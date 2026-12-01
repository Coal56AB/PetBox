#include "audio.h"

#include <dirent.h>
#include <fcntl.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "codec.h"
#include "wav.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

enum { RATE = MIC_RATE_HZ, BLOCK = 160, RAM_SECONDS = 30, MAX_TRACKS = 32, PATH_BYTES = 272 };
typedef struct {
    AudioCommand_t command; // Операция рабочего потока
    int value;              // Громкость, чувствительность или номер звука
} Request_t;

static QueueHandle_t requests, snapshots;
static Codec_t codec;
static AudioStatus_t state;
static int volume, sensitivity;
static unsigned selected, track_count, record_number, last_number;
static char (*tracks)[PATH_BYTES];
static char record_path[48];
static int16_t *memory;
static bool last_in_ram;
static unsigned alarm_left;
static FILE *stream;
static uint32_t position, total, memory_length;
static Sound_t sound;
static int16_t mono[BLOCK], input[BLOCK * MIC_FRAME_WORDS];
static int32_t output[BLOCK * 2];
static int64_t quiet_until;
static AcousticState_t acoustics;
static AcousticFocus_t focus;

/* Время поступает с монотонного таймера в микросекундах */
static int64_t Now(void)
{
    return esp_timer_get_time();
}

/* Читает действительные WAV и находит последнюю запись прошлых сеансов */
static void ScanCard(void)
{
    DIR *dir = opendir("/sd");
    if (!dir)
        return;

    struct dirent *entry;
    while ((entry = readdir(dir))) {
        const char *suffix = strrchr(entry->d_name, '.');
        if (!suffix || strcasecmp(suffix, ".wav"))
            continue;

        char path[PATH_BYTES];
        if (snprintf(path, sizeof(path), "/sd/%s", entry->d_name) >= sizeof(path))
            continue;
        FILE *file = fopen(path, "rb");
        uint32_t samples = 0;
        bool valid = Wav_Open(file, &samples);
        if (file)
            fclose(file);
        if (!valid)
            continue;

        unsigned number;
        int consumed = 0;
        if (sscanf(entry->d_name, "PB%5u.WAV%n", &number, &consumed) == 1 &&
            consumed == strlen(entry->d_name) && number > last_number) {
            last_number = number;
            state.saved = true;
            state.recorded_ms = samples / (RATE / 1000);
        }
        if (tracks && track_count < MAX_TRACKS)
            strlcpy(tracks[track_count++], path, PATH_BYTES);
    }
    closedir(dir);
    record_number = last_number;
}

/* Закрывает поток и публикует только целый файл с верным заголовком */
static void Stop(void)
{
    if (state.mode == AUDIO_RECORD && stream) {
        bool ok = !state.error && position && Wav_Header(stream, position);
        if (fclose(stream))
            ok = false;
        stream = NULL;
        char final_path[48];
        snprintf(final_path, sizeof(final_path), "/sd/PB%05u.WAV", record_number);
        if (ok && rename(record_path, final_path) == 0) {
            last_number = record_number;
            last_in_ram = false;
            state.saved = true;
            if (tracks && track_count < MAX_TRACKS)
                strlcpy(tracks[track_count++], final_path, PATH_BYTES);
        }
        else {
            unlink(record_path);
            state.error = true;
        }
    }
    else if (state.mode == AUDIO_RECORD) {
        memory_length = position;
        last_in_ram = true;
        state.saved = position > 0;
    }
    if (stream) {
        fclose(stream);
        stream = NULL;
    }

    /* Шлейф собственного звука не вызывает повторную реакцию */
    if (state.mode != AUDIO_QUIET && state.mode != AUDIO_RECORD)
        quiet_until = Now() + 350000;
    alarm_left = 0;
    state.mode = AUDIO_QUIET;
    position = 0;
}

/* Резервирует уникальное имя, сохраняет предыдущие записи и чужие файлы */
static bool StartRecord(void)
{
    if (state.card) {
        while (record_number < 99999) {
            ++record_number;
            char final_path[48];
            struct stat info;
            snprintf(final_path, sizeof(final_path), "/sd/PB%05u.WAV", record_number);
            if (!stat(final_path, &info))
                continue;
            snprintf(record_path, sizeof(record_path), "/sd/PB%05u.TMP", record_number);
            int fd = open(record_path, O_WRONLY | O_CREAT | O_EXCL, 0666);
            if (fd < 0 && errno == EEXIST)
                continue;
            if (fd < 0)
                return false;
            stream = fdopen(fd, "wb");
            if (!stream) {
                close(fd);
                unlink(record_path);
                return false;
            }
            if (!Wav_Header(stream, 0)) {
                fclose(stream);
                stream = NULL;
                unlink(record_path);
                return false;
            }
            break;
        }
        if (!stream)
            return false;
    }
    else if (!memory)
        return false;

    state.mode = AUDIO_RECORD;
    state.recorded_ms = 0;
    return true;
}

/* Проверяет формат до начала выдачи в динамик */
static bool StartFile(const char *path, AudioMode_t mode)
{
    stream = fopen(path, "rb");
    if (!Wav_Open(stream, &total)) {
        Stop();
        return false;
    }
    state.mode = mode;
    return true;
}

/* Мелодия и короткие сигналы имеют разные огибающие и высоты */
static void StartTone(Sound_t effect)
{
    sound = effect;
    total = effect == SOUND_MELODY ? RATE * 8 : effect == SOUND_TIMER ? RATE * 2 : RATE / 2;
    state.mode = effect == SOUND_MELODY ? AUDIO_MUSIC : AUDIO_EFFECT;
}

/* Выбирает источник и допускает прерывание пользователем */
static void Command(Request_t request)
{
    if (request.command == AUDIO_VOLUME) {
        volume = request.value;
        return;
    }
    if (request.command == AUDIO_SENSITIVITY) {
        sensitivity = request.value;
        return;
    }
    if (request.command == AUDIO_CHIME && state.mode != AUDIO_QUIET) {
        if (request.value != SOUND_TIMER)
            return;
        if (state.mode == AUDIO_RECORD) {
            alarm_left = RATE * 2;
            return;
        }
    }
    Stop();
    state.error = false;
    switch (request.command) {
    case AUDIO_NEXT:
        selected = (selected + 1) % (track_count + 1);
        const char *name = selected ? tracks[selected - 1] + 4 : "Утренний мотив";
        size_t length = strnlen(name, sizeof(state.title) - 1);
        while (length && ((unsigned char)name[length] & 0xc0) == 0x80)
            --length;
        memcpy(state.title, name, length);
        state.title[length] = 0;
        break;
    case AUDIO_PLAY:
        if (selected)
            state.error = !StartFile(tracks[selected - 1], AUDIO_MUSIC);
        else
            StartTone(SOUND_MELODY);
        break;
    case AUDIO_CAPTURE:
        state.error = !StartRecord();
        break;
    case AUDIO_LAST:
        if (state.saved && last_in_ram) {
            total = memory_length;
            state.mode = AUDIO_REPLAY;
        }
        else if (state.saved) {
            char path[48];
            snprintf(path, sizeof(path), "/sd/PB%05u.WAV", last_number);
            state.error = !StartFile(path, AUDIO_REPLAY);
        }
        break;
    case AUDIO_CHIME:
        StartTone(request.value);
        break;
    default:
        break;
    }
}

/* Синусоидальный голос с короткой атакой плавно затихает на границе каждой ноты */
static int16_t Tone(Sound_t voice, uint32_t frame, unsigned frames)
{
    static const unsigned melody[] = { 330,392,494,440,392,330,294,392,330,392,523,494,440,330,294,262 };
    static const unsigned effects[][3] = { {330,440,554},{262,392,494},{440,554,659},{392,587,784},
        {494,440,554},{392,330,262},{523,659,784} };
    unsigned length = voice == SOUND_MELODY ? RATE / 2 : frames / 3;
    unsigned note = frame / length;
    unsigned hz = voice == SOUND_MELODY ? melody[note % 16] : effects[voice][note % 3];
    /* Фазовый аккумулятор повторно использует таблицу синуса */
    static int16_t sine[256];
    static bool initialized;
    if (!initialized) {
        for (unsigned index = 0; index < 256; ++index)
            sine[index] = (int16_t)(sinf(index * 0.024543693f) * 14500);
        initialized = true;
    }
    unsigned offset = frame % length;
    unsigned phase = (offset * hz * 256ULL / RATE) & 255;
    unsigned attack = offset < 100 ? offset : 100;
    return (int32_t)sine[phase] * (int32_t)attack / 100 * (int32_t)(length - offset) / (int32_t)length;
}

/* Уровень и пересечения нуля различают импульс и продолжительную активность */
static void Analyze(bool listen)
{
    AcousticBlock_t block = Acoustics_Measure(mono, BLOCK);
    state.level = block.peak * 100 / 32768;
    int64_t now = Now();
    bool listening = listen && sensitivity > 0 && now >= quiet_until;
    Noise_t event = Acoustics_Update(&acoustics, block, sensitivity, listening, now / 1000);
    state.locating = listening && acoustics.warmup >= 25;
    if (state.locating) {
        /* В тишине корреляция не расходует время звуковой задачи */
        float gate = acoustics.background * 1.65f + 150 + (100 - sensitivity) * 4;
        SoundBearing_t bearing = BEARING_UNKNOWN;
        if (block.mean > gate) {
            state.signal_ms = now / 1000;
            bearing = Acoustics_Bearing(input, BLOCK);
        }
        bearing = Acoustics_Focus(&focus, bearing, event, now / 1000);
        if (bearing != BEARING_UNKNOWN) {
            state.bearing = bearing;
            state.bearing_ms = now / 1000;
            ++state.look_serial;
        }
    }
    else {
        focus = (AcousticFocus_t){0};
        /* Собственный отклик не стирает отметку вызвавшего его хлопка */
        if (!sensitivity || (state.mode != AUDIO_QUIET && state.mode != AUDIO_EFFECT)) {
            state.signal_ms = 0;
            state.bearing_ms = 0;
        }
    }

    if (event != NO_NOISE) {
        state.noise = event;
        ++state.noise_serial;
    }
}
/* Обслуживает источник блоками по 10 мс */
static void PlayBlock(void)
{
    unsigned count = total - position;
    if (count > BLOCK)
        count = BLOCK;
    if (stream) {
        if (fread(mono, sizeof(*mono), count, stream) != count) {
            state.error = true;
            Stop();
            return;
        }
    }
    else if (state.mode == AUDIO_REPLAY)
        memcpy(mono, memory + position, count * sizeof(*mono));
    else {
        for (unsigned index = 0; index < count; ++index)
            mono[index] = Tone(sound, position + index, total);
    }
    /* Неполный хвост дополняется тишиной перед анализом уровня */
    memset(mono + count, 0, (BLOCK - count) * sizeof(*mono));
    Analyze(false);
    for (unsigned index = 0; index < count; ++index) {
        int32_t sample = (int32_t)mono[index] * volume / 100 * 65536;
        output[2 * index] = sample;
        output[2 * index + 1] = sample;
    }
    state.error = esp_codec_dev_write(codec.speaker, output, count * 2 * sizeof(*output)) != ESP_OK;
    position += count;
    if (position == total || state.error)
        Stop();
}

/* Обе физические микрофонные дорожки занимают позиции 1 и 3 формата RMNM */
static void AudioTask(void *context)
{
    state.card = Board_MountCard();
    if (state.card) {
        tracks = heap_caps_calloc(MAX_TRACKS, PATH_BYTES, MALLOC_CAP_SPIRAM);
        ScanCard();
    }
    else
        memory = heap_caps_malloc(RAM_SECONDS * RATE * sizeof(*memory), MALLOC_CAP_SPIRAM);
    strlcpy(state.title, "Утренний мотив", sizeof(state.title));
    xQueueOverwrite(snapshots, &state);
    if (!state.ready) {
        vTaskDelete(NULL);
        return;
    }

    for (;;) {
        Request_t request;
        while (xQueueReceive(requests, &request, 0))
            Command(request);
        /* Вход задает такт работы даже при отключенном динамике */
        if (esp_codec_dev_read(codec.microphone, input, sizeof(input)) != ESP_OK) {
            state.error = true;
            state.locating = false;
            state.signal_ms = 0;
            state.bearing_ms = 0;
            focus = (AcousticFocus_t){0};
            Stop();
            xQueueOverwrite(snapshots, &state);
            vTaskDelay(pdMS_TO_TICKS(40));
            continue;
        }
        if (state.mode == AUDIO_QUIET || state.mode == AUDIO_RECORD) {
            for (unsigned index = 0; index < BLOCK; ++index)
                mono[index] = ((int)input[index * MIC_FRAME_WORDS + MIC_FIRST_SLOT] +
                    input[index * MIC_FRAME_WORDS + MIC_SECOND_SLOT]) / 2;
            Analyze(state.mode == AUDIO_QUIET);
            if (state.mode == AUDIO_RECORD) {
                if (stream)
                    state.error = fwrite(mono, sizeof(*mono), BLOCK, stream) != BLOCK;
                else
                    memcpy(memory + position, mono, sizeof(mono));
                /* Таймер звучит вовремя при записи, счетчик и файл остаются у диктофона */
                if (alarm_left) {
                    for (unsigned index = 0; index < BLOCK; ++index) {
                        int32_t sample = Tone(SOUND_TIMER, RATE * 2 - alarm_left + index, RATE * 2);
                        sample = sample * volume / 100 * 65536;
                        output[index * 2] = sample;
                        output[index * 2 + 1] = sample;
                    }
                    if (esp_codec_dev_write(codec.speaker, output, sizeof(output)) != ESP_OK)
                        alarm_left = 0;
                    else
                        alarm_left -= BLOCK;
                    quiet_until = Now() + 350000;
                }
                position += BLOCK;
                state.recorded_ms = position / (RATE / 1000);
                if (state.error || position >= (stream ? 600u : RAM_SECONDS) * RATE)
                    Stop();
            }
        }
        else
            PlayBlock();
        xQueueOverwrite(snapshots, &state);
    }
}

/* Очередь команд и однопозиционный снимок отделяют графику от I2S и SD */
bool Audio_Init(Board_t *board, int initial_volume, int initial_sensitivity)
{
    volume = initial_volume;
    sensitivity = initial_sensitivity;
    state.ready = board->bus && Codec_Init(&codec, board->bus) == ESP_OK;
    requests = xQueueCreate(16, sizeof(Request_t));
    snapshots = xQueueCreate(1, sizeof(state));
    return requests && snapshots && xTaskCreatePinnedToCore(AudioTask, "audio", 8192, NULL, 5, NULL, 0) == pdPASS;
}

/* Команда ограничена емкостью очереди, вызывающая задача не ждет */
bool Audio_Command(AudioCommand_t command, int value)
{
    Request_t request = { command, value };
    return requests && xQueueSend(requests, &request, 0) == pdTRUE;
}

/* Только рабочая задача меняет исходный снимок */
void Audio_Status(AudioStatus_t *status)
{
    if (snapshots)
        xQueuePeek(snapshots, status, 0);
}
