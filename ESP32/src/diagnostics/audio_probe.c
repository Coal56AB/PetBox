#include "audio_probe.h"

#ifdef PETBOX_AUDIO_DIAG
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "audio/audio.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static atomic_bool paused;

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

static void ProbeCommand(const char *line)
{
    char name[16] = {0};
    unsigned seconds = 10;
    if (sscanf(line, "%15s %u", name, &seconds) < 1)
        return;
    if (!strcmp(name, "ping")) {
        puts("PETREADY");
        return;
    }

    bool loop = !strcmp(name, "loop-on") || !strcmp(name, "loop-off");
    bool raw = loop || !strcmp(name, "raw-on") || !strcmp(name, "raw-off");
    bool tone = !strcmp(name, "tone-on") || !strcmp(name, "tone-off");
    bool stats = !strcmp(name, "stats");
    bool pause = !strcmp(name, "raw-off") || !strcmp(name, "tone-off") || !strcmp(name, "loop-off");
    if ((!raw && !tone && !stats) || !seconds || seconds > 30) {
        puts("PETERROR command");
        return;
    }
    AudioStatus_t status = {0};
    Audio_Status(&status);
    if (!status.ready || (!stats && status.mode != AUDIO_QUIET)) {
        puts("PETERROR audio_not_idle");
        return;
    }

    int16_t *samples = raw ? heap_caps_malloc(seconds * MIC_RATE_HZ * MIC_FRAME_WORDS * sizeof(*samples),
        MALLOC_CAP_SPIRAM) : NULL;
    if (raw && !samples) {
        puts("PETERROR psram");
        return;
    }
    atomic_store_explicit(&paused, pause, memory_order_relaxed);
    if (pause)
        vTaskDelay(pdMS_TO_TICKS(40));
    ProbeMode_t mode = loop ? PROBE_LOOP : raw ? PROBE_RAW : tone ? PROBE_TONE : PROBE_STATS;
    if (!Audio_ProbeStart(mode, samples, seconds)) {
        atomic_store_explicit(&paused, false, memory_order_relaxed);
        free(samples);
        puts("PETERROR busy");
        return;
    }
    ProbeReport_t report;
    while (!Audio_ProbeResult(&report))
        vTaskDelay(pdMS_TO_TICKS(20));
    atomic_store_explicit(&paused, false, memory_order_relaxed);

    /* Один поток stdout удерживает границы бинарной передачи */
    flockfile(stdout);
    PrintIo("rx", report.rx);
    PrintIo("tx", report.tx);
    printf("PETAUDIO dma rx_overruns=%u rx_lost=%u tx_queue=%u tx_zero=%u"
        " file_read_us=%u file_write_us=%u frames=%u elapsed_us=%u\n", report.rx_overruns, report.rx_lost,
        report.tx_queue, report.tx_zero, report.file_read_us, report.file_write_us, report.frames,
        report.elapsed_us);
    if (raw) {
        size_t bytes = report.frames * MIC_FRAME_WORDS * sizeof(*samples);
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
    char line[32];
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
    usb_serial_jtag_driver_config_t config = { .tx_buffer_size = 4096, .rx_buffer_size = 256 };
    if (usb_serial_jtag_driver_install(&config) == ESP_OK) {
        usb_serial_jtag_vfs_set_tx_line_endings(ESP_LINE_ENDINGS_LF);
        usb_serial_jtag_vfs_use_driver();
        xTaskCreatePinnedToCore(ProbeTask, "audio-probe", 4096, NULL, 2, NULL, 1);
    }
}
#endif
