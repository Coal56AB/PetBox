#include "recordings.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

unsigned RecordingNumber(const char *name)
{
    if (!name || strlen(name) != 11 || strncasecmp(name, "PB", 2) || strcasecmp(name + 7, ".WAV"))
        return 0;
    unsigned number = 0;
    for (unsigned index = 2; index < 7; ++index) {
        if (name[index] < '0' || name[index] > '9')
            return 0;
        number = number * 10 + (unsigned)(name[index] - '0');
    }
    return number;
}

bool Recordings_ClearHistory(const char *directory)
{
    if (!directory || !*directory)
        return false;
    for (;;) {
        DIR *listing = opendir(directory);
        if (!listing)
            return errno == ENOENT;
        char path[512] = ""; // Путь записи по позиции символа
        bool valid = true;
        struct dirent *entry;
        errno = 0;
        while ((entry = readdir(listing))) {
            char name[12]; // Имя записи с нормализованным расширением по позиции символа
            if (strlen(entry->d_name) != 11)
                continue;
            memcpy(name, entry->d_name, sizeof(name));
            if (!strcasecmp(name + 7, ".TMP"))
                memcpy(name + 7, ".WAV", 5);
            if (!RecordingNumber(name))
                continue;
            int length = snprintf(path, sizeof(path), "%s/%s", directory, entry->d_name);
            valid = length > 0 && (size_t)length < sizeof(path);
            break;
        }
        bool failed = errno != 0;
        if (closedir(listing) || failed || !valid)
            return false;
        if (!path[0])
            return true;
        if (unlink(path) && errno != ENOENT)
            return false;
    }
}

/* Повторная команда не меняет ни бит, ни счетчик */
static bool SetPresent(RecordingIndex_t *index, unsigned number, bool present)
{
    if (!number || number > RECORDING_MAX)
        return false;
    unsigned bit = number - 1;
    unsigned mask = 1u << (bit % 8);
    uint8_t *byte = &index->bits[bit / 8];
    if (((*byte & mask) != 0) == present)
        return false;
    *byte ^= mask;
    if (present)
        ++index->count;
    else
        --index->count;
    return true;
}

bool RecordingIndex_Mark(RecordingIndex_t *index, unsigned number)
{
    return SetPresent(index, number, true);
}

bool RecordingIndex_Remove(RecordingIndex_t *index, unsigned number)
{
    return SetPresent(index, number, false);
}

/* Маска отбрасывает младшие номера начального байта */
static unsigned Forward(const RecordingIndex_t *index, unsigned start)
{
    unsigned mask = UINT8_MAX << (start % 8);
    for (unsigned byte = start / 8; byte < RECORDING_INDEX_BYTES; ++byte) {
        unsigned bits = index->bits[byte] & mask;
        if (bits) {
            unsigned bit = 0;
            while (!(bits & (1u << bit)))
                ++bit;
            return byte * 8 + bit + 1;
        }
        mask = UINT8_MAX;
    }
    return 0;
}

/* Поиск с конца отбрасывает старшие номера начального байта */
static unsigned Backward(const RecordingIndex_t *index, unsigned start)
{
    unsigned mask = (1u << (start % 8 + 1)) - 1;
    for (unsigned byte = start / 8;; --byte) {
        unsigned bits = index->bits[byte] & mask;
        if (bits) {
            unsigned bit = 7;
            while (!(bits & (1u << bit)))
                --bit;
            return byte * 8 + bit + 1;
        }
        if (!byte)
            break;
        mask = UINT8_MAX;
    }
    return 0;
}

unsigned RecordingIndex_Next(const RecordingIndex_t *index, unsigned number)
{
    if (!index->count)
        return 0;
    unsigned found = number < RECORDING_MAX ? Forward(index, number) : 0;
    return found ? found : Forward(index, 0);
}

unsigned RecordingIndex_Previous(const RecordingIndex_t *index, unsigned number)
{
    if (!index->count)
        return 0;
    unsigned found = number > 1 && number <= RECORDING_MAX ? Backward(index, number - 2) : 0;
    return found ? found : Backward(index, RECORDING_MAX - 1);
}
