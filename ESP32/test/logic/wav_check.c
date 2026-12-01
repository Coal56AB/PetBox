#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "audio/wav.h"

/* Проверяет файл диктофона, неверный формат и усеченные данные */
static void Wav(void)
{
    FILE *file = tmpfile();
    assert(file);
    int16_t pcm[] = { -32768, 0, 32767 };
    assert(Wav_Header(file, 0));
    assert(fwrite(pcm, sizeof(*pcm), 3, file) == 3);
    assert(Wav_Header(file, 3));
    uint32_t samples;
    assert(Wav_Open(file, &samples) && samples == 3);
    int16_t readback[3];
    assert(fread(readback, sizeof(*pcm), 3, file) == 3 && !memcmp(readback, pcm, sizeof(pcm)));

    assert(Wav_Header(file, 4));
    assert(!Wav_Open(file, &samples));
    assert(Wav_Header(file, 3));
    assert(!fseek(file, 22, SEEK_SET) && fputc(2, file) == 2);
    assert(!Wav_Open(file, &samples));
    fclose(file);

    /* Нечетная служебная секция перед данными дополняется одним байтом */
    file = tmpfile();
    assert(file && Wav_Header(file, 8));
    assert(!fseek(file, 36, SEEK_SET));
    const unsigned char chunks[] = { 'J','U','N','K', 1,0,0,0, 7,0,
        'd','a','t','a', 6,0,0,0, 1,0,2,0,3,0 };
    assert(fwrite(chunks, 1, sizeof(chunks), file) == sizeof(chunks));
    assert(Wav_Open(file, &samples) && samples == 3 && ftell(file) == 54);
    assert(!fseek(file, 40, SEEK_SET));
    const unsigned char overflow[] = { 255,255,255,255 };
    assert(fwrite(overflow, 1, 4, file) == 4 && !Wav_Open(file, &samples));
    fclose(file);
}

/* Сверяет формат диктофона и входной формат плеера */
int main(void)
{
    Wav();
    puts("wav: OK");
    return 0;
}
