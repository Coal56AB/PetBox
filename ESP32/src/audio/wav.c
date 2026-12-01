#include "wav.h"

#include <string.h>

/* Собирает значение little endian без невыровненного доступа */
static uint32_t Little(const uint8_t *bytes)
{
    return bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

/* Проверяет базовый формат PCM и размеры кадра и потока */
static bool PcmFormat(const uint8_t *header, WavPcmInfo_t *format)
{
    uint32_t type = Little(header);
    uint32_t channels = type >> 16;
    uint32_t rate = Little(header + 4);
    uint32_t frameBytes = channels * 2;
    if ((type & UINT16_MAX) != 1 || (channels != 1 && channels != 2) ||
        (rate != 16000 && rate != 32000 && rate != 44100 && rate != 48000) ||
        Little(header + 8) != rate * frameBytes ||
        Little(header + 12) != (UINT32_C(16) << 16 | frameBytes))
        return false;
    format->rate = rate;
    format->channels = channels;
    return true;
}

/* Пропускает служебные секции RIFF с учетом четного выравнивания */
bool Wav_OpenMusic(FILE *file, WavPcmInfo_t *info)
{
    uint8_t header[16];
    if (!file || !info || fseek(file, 0, SEEK_END) != 0)
        return false;
    long length = ftell(file);
    if (length < 44 || fseek(file, 0, SEEK_SET) || fread(header, 1, 12, file) != 12 ||
        memcmp(header, "RIFF", 4) || memcmp(header + 8, "WAVE", 4))
        return false;

    uint32_t remaining = Little(header + 4);
    if (remaining < 4 || remaining > (unsigned long)length - 8)
        return false;
    remaining -= 4;
    WavPcmInfo_t format = {0};
    bool pcm = false;

    while (remaining >= 8 && fread(header, 1, 8, file) == 8) {
        uint32_t size = Little(header + 4);
        remaining -= 8;
        if (size > remaining || (size & 1) > remaining - size)
            return false;

        long payload = ftell(file);
        if (!memcmp(header, "fmt ", 4)) {
            if (size < 16 || fread(header, 1, 16, file) != 16)
                return false;
            pcm = PcmFormat(header, &format);
        }
        else if (!memcmp(header, "data", 4)) {
            if (!pcm || !size || size % (format.channels * 2))
                return false;
            format.frames = size / (format.channels * 2);
            *info = format;
            return true;
        }

        uint32_t padded = size + (size & 1);
        if (payload < 0 || payload > length || padded > (unsigned long)(length - payload) ||
            fseek(file, payload + (long)padded, SEEK_SET))
            return false;
        remaining -= padded;
    }
    return false;
}

/* Диктофон принимает только свой формат PCM16 с одним каналом и частотой 16 кГц */
bool Wav_Open(FILE *file, uint32_t *samples)
{
    WavPcmInfo_t info;
    if (!samples || !Wav_OpenMusic(file, &info) || info.rate != 16000 || info.channels != 1)
        return false;
    *samples = info.frames;
    return true;
}

/* Заполняет два счетчика длины в стандартном заголовке. */
bool Wav_MakeHeader(uint8_t header[WAV_HEADER_BYTES], uint32_t samples)
{
    static const uint8_t base[WAV_HEADER_BYTES] = { 'R','I','F','F', 0,0,0,0, 'W','A','V','E', 'f','m','t',' ',
        16,0,0,0, 1,0, 1,0, 0x80,0x3e,0,0, 0,0x7d,0,0, 2,0,16,0, 'd','a','t','a',0,0,0,0 };
    if (!header || samples > (UINT32_MAX - 36) / 2)
        return false;
    memcpy(header, base, sizeof(base));
    uint32_t bytes = samples * 2;
    for (unsigned index = 0; index < 4; ++index) {
        header[4 + index] = (uint8_t)((bytes + 36) >> (8 * index));
        header[40 + index] = (uint8_t)(bytes >> (8 * index));
    }
    return true;
}

bool Wav_Header(FILE *file, uint32_t samples)
{
    uint8_t header[WAV_HEADER_BYTES];
    return file && Wav_MakeHeader(header, samples) &&
        !fseek(file, 0, SEEK_SET) && fwrite(header, 1, sizeof(header), file) == sizeof(header);
}
