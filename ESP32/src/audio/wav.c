#include "wav.h"

#include <limits.h>
#include <string.h>

/* Собирает значение little endian без невыровненного доступа */
static uint32_t Little(const uint8_t *bytes)
{
    return bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

/* Пропускает служебные секции RIFF с учетом четного выравнивания */
bool Wav_Open(FILE *file, uint32_t *samples)
{
    uint8_t header[16];
    if (!file || fseek(file, 0, SEEK_END) != 0)
        return false;
    long length = ftell(file);
    if (length < 44 || fseek(file, 0, SEEK_SET) || fread(header, 1, 12, file) != 12 ||
        memcmp(header, "RIFF", 4) || memcmp(header + 8, "WAVE", 4))
        return false;

    uint32_t remaining = Little(header + 4);
    if (remaining < 4 || remaining > (unsigned long)length - 8)
        return false;
    remaining -= 4;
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
            pcm = Little(header) == 0x00010001 && Little(header + 4) == 16000 &&
                Little(header + 8) == 32000 && Little(header + 12) == 0x00100002;
        }
        else if (!memcmp(header, "data", 4)) {
            *samples = size / 2;
            return pcm && size > 0 && !(size & 1);
        }

        uint32_t padded = size + (size & 1);
        if (payload < 0 || fseek(file, payload + (long)padded, SEEK_SET))
            return false;
        remaining -= padded;
    }
    return false;
}

/* Пишет два счетчика длины в стандартном 44-байтовом заголовке */
bool Wav_Header(FILE *file, uint32_t samples)
{
    uint8_t header[44] = { 'R','I','F','F', 0,0,0,0, 'W','A','V','E', 'f','m','t',' ',
        16,0,0,0, 1,0, 1,0, 0x80,0x3e,0,0, 0,0x7d,0,0, 2,0,16,0, 'd','a','t','a',0,0,0,0 };
    if (!file || samples > (UINT32_MAX - 36) / 2)
        return false;
    uint32_t bytes = samples * 2;
    for (unsigned index = 0; index < 4; ++index) {
        header[4 + index] = (uint8_t)((bytes + 36) >> (8 * index));
        header[40 + index] = (uint8_t)(bytes >> (8 * index));
    }
    return !fseek(file, 0, SEEK_SET) && fwrite(header, 1, sizeof(header), file) == sizeof(header);
}
