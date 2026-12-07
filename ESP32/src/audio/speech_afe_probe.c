#include "speech_afe_probe.h"

#ifdef PETBOX_AUDIO_DIAG
#include "esp_afe_sr_models.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

enum {
    AFE_PROBE_SAMPLE_RATE = 16000, // Частота PCM, Гц
    AFE_PROBE_RING_FRAMES = 3,    // Ёмкость кольца AFE в кадрах ESP-SR
    AFE_PROBE_MAX_FRAME = 1024,   // Верхняя граница кадра, отсчётов на канал
    AFE_PROBE_LABELS = 16,        // Номера входных блоков до выдачи очищенных отсчётов
};

struct SpeechAfeProbe {
    const esp_afe_sr_iface_t *iface;          // Интерфейс ESP-SR
    esp_afe_sr_data_t *afe;                   // Экземпляр AFE
    int16_t *input;                          // Индекс: отсчёт, затем канал MMR или MR
    unsigned input_channels;                 // Число каналов в кадре подачи
    int16_t clean[SPEECH_INTERRUPT_SAMPLES]; // Индекс: отсчёт выходного блока
    unsigned labels[AFE_PROBE_LABELS];       // Индекс: позиция блока в очереди номеров
    unsigned feed_samples;                   // Размер подачи, отсчётов на канал
    unsigned fetch_samples;                  // Размер чтения, отсчётов моно
    unsigned input_samples;                  // Отсчётов на канал в незавершённой подаче
    unsigned pending_samples;                // Подано в SDK, но ещё не считано, отсчётов на канал
    unsigned clean_samples;                  // Отсчётов в незавершённом выходном блоке
    unsigned label_head;                     // Индекс первого номера в очереди
    unsigned label_count;                    // Число номеров в очереди
    int feed_bytes;                          // Размер полной записи SDK в байтах
    bool feed_logged;                        // Первая запись SDK уже отражена в журнале
    bool fetch_logged;                       // Первое чтение SDK уже отражено в журнале
    bool ready;                              // Поток синхронизирован, подача разрешена
};

/* Обёртка размещает свои буферы в PSRAM и проверяет формат экземпляра SDK. */
SpeechAfeProbe_t *SpeechAfeProbe_Create(bool full_duplex, bool aggressive, bool denoise)
{
    const unsigned caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    /* WakeNet уже загрузил общий список встроенных моделей. */
    char *ns_model = denoise ? esp_srmodel_filter(get_static_srmodels(), ESP_NSNET_PREFIX, "nsnet2") : NULL;
    if (denoise && !ns_model) {
        ESP_LOGW("speech_afe_probe", "NSNet2 unavailable in speech model package");
        return NULL;
    }

    SpeechAfeProbe_t *probe = heap_caps_calloc(1, sizeof(*probe), caps);
    if (!probe)
        return NULL;

    const unsigned mic_channels = denoise ? 1 : 2;
    const char *input_format = denoise ? "MR" : "MMR";
    afe_type_t type = full_duplex ? AFE_TYPE_FD : AFE_TYPE_SR;
    afe_config_t *config = afe_config_init(input_format, NULL, type, AFE_MODE_HIGH_PERF);
    if (!config) {
        SpeechAfeProbe_Destroy(probe);
        return NULL;
    }

    /* Для двух микрофонов SDK отдаёт приоритет SE перед отдельным шумоподавлением. */
    config->aec_init = true;
    if (full_duplex)
        config->aec_nlp_level = aggressive ? AEC_NLP_LEVEL_AGGR : AEC_NLP_LEVEL_NORMAL;
    config->se_init = !denoise;
    config->ns_init = denoise;
    if (denoise) {
        config->afe_ns_mode = AFE_NS_MODE_NET;
        config->ns_model_name = ns_model;
    }
    config->vad_init = false;
    config->vad_mute_playback = false;
    config->wakenet_init = false;
    config->agc_init = false;
    config->afe_linear_gain = 1.0f;
    config->output_playback_channel = false;
    config->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;
    config->afe_ringbuf_size = AFE_PROBE_RING_FRAMES;
    afe_config_t *checked = afe_config_check(config);
    if (!checked || checked->pcm_config.mic_num != (int)mic_channels ||
        checked->pcm_config.ref_num != 1 || (denoise && (!checked->aec_init || !checked->ns_init))) {
        afe_config_free(config);
        SpeechAfeProbe_Destroy(probe);
        return NULL;
    }
    config = checked;
    probe->iface = esp_afe_handle_from_config(config);
    if (probe->iface)
        probe->afe = probe->iface->create_from_config(config);
    afe_config_free(config);
    if (!probe->afe) {
        SpeechAfeProbe_Destroy(probe);
        return NULL;
    }

    const esp_afe_sr_iface_t *iface = probe->iface;
    /* SDK может создать AFE, даже когда выделение памяти для отдельного алгоритма не удалось. */
    if (denoise && (iface->enable_aec(probe->afe) != 1 || iface->enable_ns(probe->afe) != 1)) {
        SpeechAfeProbe_Destroy(probe);
        return NULL;
    }

    probe->input_channels = mic_channels + 1;
    int feed_samples = iface->get_feed_chunksize(probe->afe);
    int fetch_samples = iface->get_fetch_chunksize(probe->afe);
    if (feed_samples <= 0 || feed_samples > AFE_PROBE_MAX_FRAME ||
        fetch_samples <= 0 || fetch_samples > AFE_PROBE_MAX_FRAME ||
        iface->get_feed_channel_num(probe->afe) != (int)probe->input_channels ||
        iface->get_fetch_channel_num(probe->afe) != 1 ||
        iface->get_samp_rate(probe->afe) != AFE_PROBE_SAMPLE_RATE ||
        (unsigned)(feed_samples + fetch_samples) >
            (AFE_PROBE_LABELS - 1) * SPEECH_INTERRUPT_SAMPLES) {
        SpeechAfeProbe_Destroy(probe);
        return NULL;
    }

    probe->input = heap_caps_aligned_alloc(16,
        (size_t)feed_samples * probe->input_channels * sizeof(*probe->input), caps);
    if (!probe->input) {
        SpeechAfeProbe_Destroy(probe);
        return NULL;
    }
    probe->feed_samples = (unsigned)feed_samples;
    probe->fetch_samples = (unsigned)fetch_samples;
    probe->ready = true;
    ESP_LOGI("speech_afe_probe", "%s feed=%d fetch=%d samples", input_format, feed_samples, fetch_samples);
    iface->print_pipeline(probe->afe);
    return probe;
}

void SpeechAfeProbe_Destroy(SpeechAfeProbe_t *probe)
{
    if (!probe)
        return;
    if (probe->afe)
        probe->iface->destroy(probe->afe);
    heap_caps_free(probe->input);
    heap_caps_free(probe);
}

bool SpeechAfeProbe_Reset(SpeechAfeProbe_t *probe)
{
    if (!probe)
        return false;
    probe->input_samples = 0;
    probe->pending_samples = 0;
    probe->clean_samples = 0;
    probe->label_head = 0;
    probe->label_count = 0;
    probe->ready = probe->iface->reset_buffer(probe->afe) == 1;
    return probe->ready;
}

/* Чтение запускается только при наличии полного кадра в кольце SDK. */
static bool ReadClean(SpeechAfeProbe_t *probe, SpeechAfeProbeOutput_t output, void *context)
{
    while (probe->pending_samples >= probe->fetch_samples) {
        afe_fetch_result_t *result = probe->iface->fetch_with_delay(probe->afe, 0);
        if (!probe->fetch_logged) {
            ESP_LOGI("speech_afe_probe", "first fetch: status=%d bytes=%d raw_channels=%d",
                result ? result->ret_value : -1, result ? result->data_size : 0,
                result ? result->raw_data_channels : 0);
            probe->fetch_logged = true;
        }
        if (!result || result->ret_value != 0 || !result->data ||
            result->data_size != (int)(probe->fetch_samples * sizeof(*result->data))) {
            return false;
        }
        probe->pending_samples -= probe->fetch_samples;
        for (unsigned sample = 0; sample < probe->fetch_samples; ++sample) {
            if (!probe->label_count)
                return false;
            probe->clean[probe->clean_samples++] = result->data[sample];
            if (probe->clean_samples == SPEECH_INTERRUPT_SAMPLES) {
                unsigned sequence = probe->labels[probe->label_head];
                probe->label_head = (probe->label_head + 1) % AFE_PROBE_LABELS;
                --probe->label_count;
                probe->clean_samples = 0;
                output(context, probe->clean, sequence);
            }
        }
    }
    return true;
}

bool SpeechAfeProbe_Feed(SpeechAfeProbe_t *probe,
    const int16_t mic_first[SPEECH_INTERRUPT_SAMPLES],
    const int16_t mic_second[SPEECH_INTERRUPT_SAMPLES],
    const int16_t reference[SPEECH_INTERRUPT_SAMPLES], unsigned sequence,
    SpeechAfeProbeOutput_t output, void *context)
{
    if (!probe || !probe->ready || !output)
        return false;
    if (probe->label_count == AFE_PROBE_LABELS) {
        probe->ready = false;
        return false;
    }

    /* Очередь хранит исходные номера без предположения об их непрерывности. */
    unsigned label_tail = (probe->label_head + probe->label_count) % AFE_PROBE_LABELS;
    probe->labels[label_tail] = sequence;
    ++probe->label_count;
    for (unsigned sample = 0; sample < SPEECH_INTERRUPT_SAMPLES; ++sample) {
        int16_t *frame = &probe->input[probe->input_samples * probe->input_channels];
        frame[0] = mic_first[sample];
        if (probe->input_channels == 3)
            frame[1] = mic_second[sample];
        frame[probe->input_channels - 1] = reference[sample];
        if (++probe->input_samples == probe->feed_samples) {
            /* SDK возвращает размер записи обработанного PCM во внутреннее кольцо. */
            int written = probe->iface->feed(probe->afe, probe->input);
            int channel_bytes = (int)(probe->feed_samples * sizeof(*probe->input));
            if (!probe->feed_logged) {
                ESP_LOGI("speech_afe_probe", "first feed: written=%d bytes channel_bytes=%d",
                    written, channel_bytes);
                probe->feed_logged = true;
            }
            if (!probe->feed_bytes && written >= channel_bytes &&
                written <= (int)probe->input_channels * channel_bytes && written % channel_bytes == 0) {
                probe->feed_bytes = written;
            }
            if (written <= 0 || written != probe->feed_bytes) {
                probe->ready = false;
                return false;
            }
            probe->input_samples = 0;
            probe->pending_samples += probe->feed_samples;
            if (!ReadClean(probe, output, context)) {
                probe->ready = false;
                return false;
            }
        }
    }
    return true;
}
#endif
