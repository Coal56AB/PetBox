#include "audio_probe.h"

#ifdef PETBOX_AUDIO_DIAG
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "display/display_port.h"
#include "diagnostics/performance.h"
#include "ui/ui.h"
#include "audio/audio.h"
#include "audio/speech_interrupt.h"
#include "audio/wake_word.h"
#include "network/hosted_music.h"
#include "sensors/services.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

static atomic_bool paused;
enum { TRACK_CHUNK_BYTES = 192 }; // Порция PCM меньше входного кольца USB

bool AudioProbe_Paused(void)
{
    return atomic_load_explicit(&paused, memory_order_relaxed);
}

/* Вывод накопленных данных происходит после завершения теста */
static void PrintIo(const char *name, CodecIo_t io)
{
    printf("PETAUDIO %s calls=%u frames=%u errors=%u partial=%u missing=%u"
        " gap_min_us=%u gap_max_us=%u wait_max_us=%u\n", name, (unsigned)io.calls, (unsigned)io.frames,
        (unsigned)io.errors, (unsigned)io.partial, (unsigned)io.missing, (unsigned)io.gap_min_us,
        (unsigned)io.gap_max_us, (unsigned)io.wait_max_us);
}

static unsigned RawChecksum(const uint8_t *data, size_t count)
{
    unsigned a = 1, b = 0;
    for (size_t index = 0; index < count; ++index) {
        a = (a + data[index]) % 65521;
        b = (b + a) % 65521;
    }
    return b << 16 | a;
}

static bool SendRaw(const uint8_t *data, size_t count)
{
    while (count) {
        size_t chunk = count < 1024 ? count : 1024;
        if (usb_serial_jtag_write_bytes(data, chunk, pdMS_TO_TICKS(1000)) != chunk)
            return false;
        data += chunk;
        count -= chunk;
    }
    return true;
}

/* Подтверждение порции сохраняет запас во входном кольце USB при задержках задачи. */
static bool ReceiveTrack(uint8_t *data, size_t count)
{
    const TickType_t timeout = pdMS_TO_TICKS(2000);
    while (count) {
        size_t chunk = count < TRACK_CHUNK_BYTES ? count : TRACK_CHUNK_BYTES;
        printf("PETTRACK %u\n", (unsigned)chunk);
        fflush(stdout);
        TickType_t start = xTaskGetTickCount();
        size_t received = 0;
        while (received < chunk) {
            TickType_t elapsed = xTaskGetTickCount() - start;
            if (elapsed >= timeout)
                return false;
            int got = usb_serial_jtag_read_bytes(data + received, chunk - received, timeout - elapsed);
            if (got <= 0)
                return false;
            received += got;
        }
        data += chunk;
        count -= chunk;
    }
    return true;
}

/* Состояние GUI поступает только из снимка задачи графики. */
static void PrintHealth(void)
{
    UiProbeStatus_t ui;
    Ui_ProbeStatus(&ui);
    AudioStatus_t playback = {0};
    Audio_Status(&playback);
    unsigned internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    unsigned external = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    unsigned wake_resets, wake_overflows;
    WakeWord_DiagCounters(&wake_resets, &wake_overflows);
    char encoded[2 * sizeof(ui.name) + 1]; // Шестнадцатеричные пары без пробелов
    for (unsigned index = 0; index < sizeof(ui.name); ++index)
        snprintf(encoded + index * 2, 3, "%02x", (unsigned char)ui.name[index]);
    printf("PETHEALTH uptime_ms=%lld ui_ms=%lld reset=%u done=%u page=%s carousel=%s"
        " internal=%u internal_min=%u internal_largest=%u psram=%u psram_min=%u psram_largest=%u"
        " lvgl=%u lvgl_largest=%u audio=%u speech=%u pair=%u source=%u recordings=%u name=%s"
        " timer=%u stopwatch=%u ringing=%u sleep=%u card=%u wake_resets=%u wake_overflows=%u"
        " message_status=%u message_attempt=%u message_count=%u message_current=%u history_voice=%u history_play_clicks=%u"
        " music_position=%u music_error=%u music_login=%u mood=%u brightness=%u track=%u reply=%u"
        " music_duration=%u music_order=%u music_title_tag=%u\n",
        (long long)(esp_timer_get_time() / 1000), (long long)ui.sampled_ms,
        (unsigned)esp_reset_reason(), Display_ProbeGestureDone(),
        ui.page ? ui.page : "starting", ui.carousel ? ui.carousel : "starting",
        (unsigned)heap_caps_get_free_size(internal), (unsigned)heap_caps_get_minimum_free_size(internal),
        (unsigned)heap_caps_get_largest_free_block(internal), (unsigned)heap_caps_get_free_size(external),
        (unsigned)heap_caps_get_minimum_free_size(external), (unsigned)heap_caps_get_largest_free_block(external),
        ui.lvgl_free, ui.lvgl_largest, ui.audio, ui.speech, ui.pair, ui.source, ui.recordings, encoded, ui.timer,
        (unsigned)ui.stopwatch, (unsigned)ui.ringing,
        (unsigned)ui.sleep, (unsigned)ui.card, wake_resets, wake_overflows, ui.message_status, ui.message_attempt,
        ui.message_count, ui.message_current, (unsigned)ui.history_voice, ui.history_play_clicks,
        (unsigned)playback.music_elapsed_s, (unsigned)playback.music_track_error,
        (unsigned)HostedMusic_LoginCopy(NULL, 0, NULL, 0), ui.mood, Display_ProbeBrightness(),
        playback.track_number, (unsigned)playback.speech_reply, (unsigned)playback.music_duration_s,
        (unsigned)playback.play_order, RawChecksum((const uint8_t *)playback.title,
            strnlen(playback.title, sizeof(playback.title))));
    fflush(stdout);
}

static void ProbeCommand(const char *line)
{
    if (!strcmp(line, "frame-span begin")) {
        Performance_ProbeBegin();
        puts("PETSPAN ready");
        fflush(stdout);
        return;
    }
    if (!strcmp(line, "frame-span end")) {
        PerformanceSpan_t span = Performance_ProbeEnd();
        printf("PETSPAN frames=%u elapsed_us=%u max_gap_us=%u\n", span.frames, span.elapsed_us, span.max_gap_us);
        fflush(stdout);
        return;
    }
    if (!strcmp(line, "health")) {
        PrintHealth();
        return;
    }
    if (!strcmp(line, "short-button")) {
        puts(Services_ProbeShortButton() ? "PETBUTTON" : "PETERROR short_button");
        fflush(stdout);
        return;
    }
    if (!strcmp(line, "frame")) {
        const unsigned bytes = 360 * 360 * sizeof(lv_color_t);
        lv_color_t *frame = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (frame && Display_ProbeFrame(frame)) {
            flockfile(stdout);
            esp_log_level_t level = esp_log_level_get("*");
            esp_log_level_set("*", ESP_LOG_NONE);
            printf("PETFRAME %u %08x %u\n", bytes, RawChecksum((const uint8_t *)frame, bytes), LV_COLOR_16_SWAP);
            fflush(stdout);
            bool sent = SendRaw((const uint8_t *)frame, bytes);
            puts(sent ? "\nPETDONE" : "\nPETERROR usb_transfer");
            fflush(stdout);
            esp_log_level_set("*", level);
            funlockfile(stdout);
        } else {
            puts("PETERROR frame");
            fflush(stdout);
        }
        free(frame);
        return;
    }
    if (!strncmp(line, "gesture ", 8)) {
        int x, y, end_x, end_y;
        unsigned duration_ms;
        char extra;
        unsigned id = 0;
        if (sscanf(line + 8, "%d %d %d %d %u %c", &x, &y, &end_x, &end_y, &duration_ms, &extra) == 5)
            id = Display_ProbeGesture(x, y, end_x, end_y, duration_ms);
        if (id)
            printf("PETGESTURE id=%u\n", id);
        else
            puts("PETERROR gesture");
        fflush(stdout);
        return;
    }
    char name[16] = {0};
    unsigned seconds = 10;
    ProbeSpeechConfig_t config = { .volume = 50, .gain = MIC_GAIN_MUSIC_DB, .mic_delay = -1 };
    unsigned checksum = 0;
    int fields = sscanf(line, "%15s %u %u %u %u %u %u %u %x %u %u %d %u %u", name, &seconds, &config.volume,
        &config.dsp, &config.gain, &config.continuous, &config.wake_threshold, &config.track_frames, &checksum,
        &config.votes, &config.pause_gate, &config.mic_delay, &config.counts_only, &config.analog_reference);
    if (fields < 1)
        return;
    if (!strcmp(name, "ping")) {
        puts("PETREADY");
        return;
    }

    bool loop = !strcmp(name, "loop-on") || !strcmp(name, "loop-off");
    bool raw = loop || !strcmp(name, "raw-on") || !strcmp(name, "raw-off");
    bool tone = !strcmp(name, "tone-on") || !strcmp(name, "tone-off");
    bool stats = !strcmp(name, "stats");
    bool music_pcm = !strcmp(name, "music-pcm");
    bool music = music_pcm || !strcmp(name, "music");
    bool wake_pcm = !strcmp(name, "wake-pcm");
    bool wake = !strcmp(name, "wake");
    bool reply = !strcmp(name, "reply");
    bool speech = music || wake || wake_pcm || reply;
    bool upload = music_pcm || wake_pcm || reply;
    bool delay = fields >= 12;
    bool delay_valid = !delay ||
        ((music || reply) && config.mic_delay >= ((config.counts_only || config.analog_reference) ? -1 : 0) &&
            config.mic_delay <= PROBE_MIC_DELAY_MAX) ||
        (wake_pcm && config.counts_only && config.mic_delay == -1);
    bool pause = !strcmp(name, "raw-off") || !strcmp(name, "tone-off") || !strcmp(name, "loop-off");
    if ((!raw && !tone && !stats && !speech) || !seconds || seconds > 30 || config.volume > 100 ||
        config.dsp >= SPEECH_INTERRUPT_DIAG_MODE_COUNT ||
        ((config.dsp == SPEECH_INTERRUPT_DIAG_REPLY_CONFIRM ||
            config.dsp == SPEECH_INTERRUPT_DIAG_DIRECTIONAL_REPLY) && !reply) ||
        (config.dsp == SPEECH_INTERRUPT_DIAG_PRODUCT_WAKE && (!music || !config.continuous)) ||
        (config.dsp == SPEECH_INTERRUPT_DIAG_ECHO_EVIDENCE && !music) ||
        (SpeechInterrupt_DiagUsesAfe(config.dsp) &&
            (!music || !config.continuous)) ||
        config.gain < 12 || config.gain > 30 || config.gain % 3 || config.continuous > 1 ||
        (config.wake_threshold && (!speech || config.wake_threshold < 40 || config.wake_threshold > 99)) ||
        (config.votes && (!reply || config.votes < 3 || config.votes > 15)) ||
        (config.pause_gate && (!reply || config.pause_gate > 1)) ||
        !delay_valid ||
        (fields == 13 && !config.counts_only) ||
        (config.counts_only && (!(wake_pcm || (music && config.continuous)) || config.counts_only != 1)) ||
        (fields == 14 && (!(music || reply) || config.analog_reference != 1 ||
            config.dsp == SPEECH_INTERRUPT_DIAG_PRODUCT_WAKE)) ||
        (reply && (config.continuous || config.wake_threshold)) ||
        (upload ? fields < 9 || (!reply && fields > 9 && !delay) || !config.track_frames ||
            config.track_frames > 30 * MIC_RATE_HZ : fields > 7 && !(delay && !config.track_frames && !checksum))) {
        puts("PETERROR command");
        return;
    }
    AudioStatus_t status = {0};
    Audio_Status(&status);
    if (!status.ready || (!stats && status.mode != AUDIO_QUIET)) {
        puts("PETERROR audio_not_idle");
        return;
    }
    if (speech && !status.speech_gateway) {
        puts("PETERROR speech_not_configured");
        return;
    }

    unsigned channels = speech ? PROBE_SPEECH_CHANNELS : MIC_FRAME_WORDS;
    unsigned capture_frames = config.counts_only ? PROBE_RING_BLOCKS * SPEECH_INTERRUPT_SAMPLES : seconds * MIC_RATE_HZ;
    int16_t *samples = raw || speech ? heap_caps_calloc(capture_frames * channels, sizeof(*samples),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
    if ((raw || speech) && !samples) {
        unsigned bytes = capture_frames * channels * sizeof(*samples);
        unsigned caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
        ESP_LOGW("audio_probe", "Capture allocation: requested=%u free=%u largest=%u", bytes,
            (unsigned)heap_caps_get_free_size(caps), (unsigned)heap_caps_get_largest_free_block(caps));
        puts("PETERROR psram");
        return;
    }
    int16_t *track = NULL; // Загруженные отсчёты принадлежат пробе до получения результата
    size_t track_bytes = config.track_frames * sizeof(*track);
    if (upload) {
        track = heap_caps_malloc(track_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!track) {
            free(samples);
            puts("PETERROR psram");
            return;
        }
    }
    bool duplex = config.dsp == SPEECH_INTERRUPT_DIAG_WIDE_FIR_AGGR ||
        config.dsp == SPEECH_INTERRUPT_DIAG_WIDE_FIR_SENSITIVE ||
        config.dsp == SPEECH_INTERRUPT_DIAG_AFE_FD ||
        config.dsp == SPEECH_INTERRUPT_DIAG_AFE_FD_NORMAL ||
        config.dsp == SPEECH_INTERRUPT_DIAG_AFE_DENOISE ||
        config.dsp == SPEECH_INTERRUPT_DIAG_REPLY_CONFIRM ||
        config.dsp == SPEECH_INTERRUPT_DIAG_DIRECTIONAL_REPLY;
    if (duplex && heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) < 512 * 1024) {
        // Большая запись может оставить неполный экземпляр FD внутри SDK.
        free(track);
        free(samples);
        ESP_LOGW("audio_probe", "Use a shorter capture or music --counts-only for full-duplex AEC");
        puts("PETERROR psram");
        return;
    }
    if (upload) {
        flockfile(stdout);
        esp_log_level_t level = esp_log_level_get("*");
        esp_log_level_set("*", ESP_LOG_NONE);
        bool received = ReceiveTrack((uint8_t *)track, track_bytes);
        esp_log_level_set("*", level);
        funlockfile(stdout);
        if (!received || RawChecksum((const uint8_t *)track, track_bytes) != checksum) {
            free(track);
            free(samples);
            puts("PETERROR usb_track");
            return;
        }
        config.track_pcm = track;
    }
    atomic_store_explicit(&paused, pause, memory_order_relaxed);
    if (pause)
        vTaskDelay(pdMS_TO_TICKS(40));
    ProbeMode_t mode = reply ? PROBE_REPLY : music ? PROBE_MUSIC : wake_pcm ? PROBE_WAKE_PCM_INPUT : wake ? PROBE_WAKE : loop ? PROBE_LOOP :
        raw ? PROBE_RAW : tone ? PROBE_TONE : PROBE_STATS;
    if (!Audio_ProbeStart(mode, samples, seconds, config)) {
        atomic_store_explicit(&paused, false, memory_order_relaxed);
        free(track);
        free(samples);
        puts("PETERROR busy");
        return;
    }
    puts("PETSTART");
    fflush(stdout);
    ProbeReport_t report;
    while (!Audio_ProbeResult(&report))
        vTaskDelay(pdMS_TO_TICKS(20));
    free(track);
    atomic_store_explicit(&paused, false, memory_order_relaxed);

    /* Один поток stdout удерживает границы бинарной передачи */
    flockfile(stdout);
    PrintIo("rx", report.rx);
    PrintIo("tx", report.tx);
    printf("PETAUDIO dma rx_overruns=%u rx_lost=%u tx_queue=%u tx_zero=%u"
        " file_read_us=%u file_write_us=%u frames=%u elapsed_us=%u\n", report.rx_overruns, report.rx_lost,
        report.tx_queue, report.tx_zero, report.file_read_us, report.file_write_us, report.frames,
        report.elapsed_us);
    if (speech)
        printf("PETAUDIO speech aligned=%u wake=%u wake_ms=%u requests=%u track=%u ram=%u psram=%u"
            " dsp_resets=%u dsp_overflows=%u wake_resets=%u wake_overflows=%u cpu0=%u cpu1=%u\n",
            report.aligned, report.wake, report.wake_ms, report.requests, report.track, report.ram, report.psram,
            report.dsp_resets, report.dsp_overflows, report.wake_resets, report.wake_overflows,
            report.cpu_load[0], report.cpu_load[1]);
    if ((raw || speech) && !config.counts_only) {
        size_t bytes = report.frames * channels * sizeof(*samples);
        esp_log_level_t log_level = esp_log_level_get("*");
        esp_log_level_set("*", ESP_LOG_NONE);
        printf("PETRAW %u %08x\n", (unsigned)bytes, RawChecksum((const uint8_t *)samples, bytes));
        fflush(stdout);
        bool sent = SendRaw((const uint8_t *)samples, bytes);
        putchar('\n');
        if (!sent)
            puts("PETERROR usb_transfer");
        esp_log_level_set("*", log_level);
    }
    puts("PETDONE");
    fflush(stdout);
    funlockfile(stdout);
    free(samples);
}

/* USB принимает короткие команды, аудиозадача выполняет только захват и вывод */
static void ProbeTask(void *unused)
{
    char line[64];
    unsigned used = 0;
    for (;;) {
        uint8_t c;
        if (usb_serial_jtag_read_bytes(&c, 1, pdMS_TO_TICKS(100)) != 1)
            continue;
        if (c == '\n' || c == '\r') {
            if (used) {
                line[used] = 0;
                ProbeCommand(line);
                used = 0;
            }
        }
        else if (used + 1 < sizeof(line))
            line[used++] = (char)c;
    }
}

void AudioProbe_Init(void)
{
    usb_serial_jtag_driver_config_t config = { .tx_buffer_size = 2048, .rx_buffer_size = 256 };
    esp_err_t error = usb_serial_jtag_driver_install(&config);
    if (error != ESP_OK) {
        ESP_LOGW("audio_probe", "USB driver unavailable: %s", esp_err_to_name(error));
        return;
    }
    // Внутренняя память остаётся у Wi-Fi и буферов DMA.
    if (xTaskCreatePinnedToCoreWithCaps(ProbeTask, "audio-probe", 4096, NULL, 2, NULL, 1,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        usb_serial_jtag_driver_uninstall();
        ESP_LOGW("audio_probe", "USB probe task unavailable");
        return;
    }
    usb_serial_jtag_vfs_set_tx_line_endings(ESP_LINE_ENDINGS_LF);
    usb_serial_jtag_vfs_use_driver();
    ESP_LOGI("audio_probe", "USB ready");
}
#endif
