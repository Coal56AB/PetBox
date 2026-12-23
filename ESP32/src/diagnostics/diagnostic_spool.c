#define _POSIX_C_SOURCE 200809L
#include "diagnostic_spool.h"

#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

#ifndef DIAGNOSTIC_SPOOL_ROOT
#define DIAGNOSTIC_SPOOL_ROOT "/sd/PETBOX"
#endif
#ifndef DIAGNOSTIC_SPOOL_PACKETS
#define DIAGNOSTIC_SPOOL_PACKETS 512
#endif
#ifndef DIAGNOSTIC_SPOOL_BYTES
#define DIAGNOSTIC_SPOOL_BYTES (8u * 1024u * 1024u)
#endif

enum { PACKET_LIMIT = 16384, PATH_BYTES = 256, HEADER_BYTES = 12 };
static const char directory[] = DIAGNOSTIC_SPOOL_ROOT "/LOGS";
static const char temporary[] = DIAGNOSTIC_SPOOL_ROOT "/LOGS/.spool.tmp";
static uint64_t next_ticket; // Следующий номер файла
static unsigned dropped; // Утерянные пакеты с последнего чтения
static bool initialized; // Каталог восстановлен
typedef struct { uint64_t ticket; size_t bytes; } SpoolEntry_t;
static SpoolEntry_t *packets; // Файлы по возрастанию номера во внешней памяти
static unsigned packet_count; // Число файлов в очереди
static size_t packet_bytes; // Суммарный размер файлов, байты

/* Удаление первой записи обновляет снимок только после удаления файла. */
static void RemoveFirst(void)
{
    packet_bytes -= packets[0].bytes;
    --packet_count;
    memmove(packets, packets + 1, packet_count * sizeof(*packets));
}

/* Имя принадлежит только этому журналу и содержит номер в шестнадцатеричном виде. */
static uint64_t Ticket(const char *name)
{
    if (strlen(name) != 24 || strncmp(name, "log-", 4) || strcmp(name + 20, ".pkt"))
        return 0;
    uint64_t value = 0;
    for (unsigned index = 4; index < 20; ++index) {
        char c = name[index];
        unsigned digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : 16;
        if (digit > 15)
            return 0;
        value = (value << 4) | digit;
    }
    return value;
}

static bool Path(char *path, uint64_t ticket)
{
    int length = snprintf(path, PATH_BYTES, "%s/log-%016" PRIx64 ".pkt", directory, ticket);
    return length > 0 && length < PATH_BYTES;
}

/* Единственный обход при запуске восстанавливает упорядоченные метаданные. */
static bool Scan(uint64_t *last)
{
    DIR *listing = opendir(directory);
    if (!listing)
        return false;
    *last = 0;
    packet_count = 0;
    packet_bytes = 0;
    bool ok = true;
    struct dirent *entry;
    for (;;) {
        errno = 0;
        entry = readdir(listing);
        if (!entry) {
            ok = errno == 0;
            break;
        }
        uint64_t number = Ticket(entry->d_name);
        if (!number)
            continue;
        char path[PATH_BYTES];
        struct stat status;
        if (packet_count == DIAGNOSTIC_SPOOL_PACKETS || !Path(path, number) ||
            stat(path, &status) || !S_ISREG(status.st_mode) || status.st_size < 0) {
            ok = false;
            break;
        }
        unsigned position = packet_count;
        while (position && packets[position - 1].ticket > number) {
            packets[position] = packets[position - 1];
            --position;
        }
        packets[position].ticket = number;
        packets[position].bytes = (size_t)status.st_size;
        packet_bytes += (size_t)status.st_size;
        ++packet_count;
        if (number > *last)
            *last = number;
    }
    if (closedir(listing))
        ok = false;
    return ok;
}

/* Исчезнувший файл учитывается как потеря, прочая ошибка оставляет очередь прежней. */
static bool UnlinkFirst(void)
{
    char path[PATH_BYTES];
    if (!packet_count || !Path(path, packets[0].ticket))
        return false;
    if (unlink(path)) {
        if (errno == ENOENT) {
            RemoveFirst();
            if (dropped != UINT_MAX)
                ++dropped;
        }
        return false;
    }
    RemoveFirst();
    return true;
}

static uint32_t Hash(const unsigned char *data, size_t size)
{
    uint32_t value = UINT32_MAX;
    for (size_t index = 0; index < size; ++index) {
        value ^= data[index];
        for (unsigned bit = 0; bit < 8; ++bit)
            value = (value >> 1) ^ (0xedb88320u & (0u - (value & 1u)));
    }
    return ~value;
}

/* Сетевой заголовок сохраняет ID загрузки и номер пакета в исходном виде. */
static bool ValidPacket(const unsigned char *packet, size_t size)
{
    if (size <= 60 || memcmp(packet, "PETBOX-LOG ", 11) || packet[59] != '\n')
        return false;
    for (unsigned index = 11; index < 59; ++index)
        if (!((packet[index] >= '0' && packet[index] <= '9') ||
              (packet[index] >= 'a' && packet[index] <= 'f')))
            return false;
    return true;
}

static void Put32(unsigned char *target, uint32_t value)
{
    for (unsigned index = 0; index < 4; ++index)
        target[index] = (unsigned char)(value >> (index * 8));
}

static uint32_t Get32(const unsigned char *source)
{
    uint32_t value = 0;
    for (unsigned index = 0; index < 4; ++index)
        value |= (uint32_t)source[index] << (index * 8);
    return value;
}

bool DiagnosticSpool_Init(void)
{
    initialized = false;
    if (!packets) {
#ifdef ESP_PLATFORM
        packets = heap_caps_malloc(DIAGNOSTIC_SPOOL_PACKETS * sizeof(*packets), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
        packets = malloc(DIAGNOSTIC_SPOOL_PACKETS * sizeof(*packets));
#endif
        if (!packets)
            return false;
    }
    if (mkdir(DIAGNOSTIC_SPOOL_ROOT, 0777) && errno != EEXIST)
        return false;
    if (mkdir(directory, 0777) && errno != EEXIST)
        return false;
    if (unlink(temporary) && errno != ENOENT)
        return false;
    uint64_t last;
    if (!Scan(&last) || last == UINT64_MAX)
        return false;
    next_ticket = last + 1;
    initialized = true;
    return true;
}

bool DiagnosticSpool_Append(const void *packet, size_t size)
{
    if (!initialized || !packet || size > PACKET_LIMIT || !ValidPacket(packet, size) ||
        size + HEADER_BYTES > DIAGNOSTIC_SPOOL_BYTES || !next_ticket || next_ticket == UINT64_MAX)
        return false;
    while (packet_count >= DIAGNOSTIC_SPOOL_PACKETS || packet_bytes + size + HEADER_BYTES > DIAGNOSTIC_SPOOL_BYTES) {
        if (!UnlinkFirst())
            return false;
        if (dropped != UINT_MAX)
            ++dropped;
    }
    unsigned char header[HEADER_BYTES] = {'P','B','L','1'};
    Put32(header + 4, (uint32_t)size);
    Put32(header + 8, Hash(packet, size));
    FILE *file = fopen(temporary, "wb");
    if (!file)
        return false;
    bool ok = fwrite(header, 1, sizeof(header), file) == sizeof(header) &&
        fwrite(packet, 1, size, file) == size && fflush(file) == 0 && fsync(fileno(file)) == 0;
    if (fclose(file))
        ok = false;
    char path[PATH_BYTES];
    if (!ok || !Path(path, next_ticket) || rename(temporary, path)) {
        unlink(temporary);
        return false;
    }
    packets[packet_count].ticket = next_ticket++;
    packets[packet_count].bytes = size + HEADER_BYTES;
    packet_bytes += size + HEADER_BYTES;
    ++packet_count;
    return true;
}

bool DiagnosticSpool_Peek(void *out, size_t capacity, size_t *size, uint64_t *ticket)
{
    if (!initialized || !out || !size || !ticket)
        return false;
    for (;;) {
        if (!packet_count)
            return false;
        uint64_t first = packets[0].ticket;
        char path[PATH_BYTES];
        if (!Path(path, first))
            return false;
        FILE *file = fopen(path, "rb");
        if (!file) {
            if (errno == ENOENT) {
                RemoveFirst();
                if (dropped != UINT_MAX)
                    ++dropped;
            }
            return false;
        }
        unsigned char header[HEADER_BYTES];
        size_t read = fread(header, 1, sizeof(header), file);
        bool io = ferror(file) != 0;
        uint32_t length = read == sizeof(header) ? Get32(header + 4) : 0;
        bool corrupt = read != sizeof(header) || memcmp(header, "PBL1", 4) || !length || length > PACKET_LIMIT;
        if (!corrupt && capacity < length) {
            fclose(file);
            return false;
        }
        if (!corrupt) {
            read = fread(out, 1, length, file);
            io |= ferror(file) != 0;
            if (read != length || fgetc(file) != EOF || Hash(out, length) != Get32(header + 8) ||
                !ValidPacket(out, length))
                corrupt = true;
            io |= ferror(file) != 0;
        }
        if (fclose(file))
            io = true;
        if (io)
            return false;
        if (!corrupt) {
            *size = length;
            *ticket = first;
            return true;
        }
        if (!UnlinkFirst())
            return false;
        if (dropped != UINT_MAX)
            ++dropped;
    }
}

bool DiagnosticSpool_Acknowledge(uint64_t ticket)
{
    if (!initialized || !ticket)
        return false;
    if (!packet_count)
        return ticket < next_ticket;
    if (ticket < packets[0].ticket)
        return true;
    if (ticket != packets[0].ticket)
        return false;
    return UnlinkFirst();
}

bool DiagnosticSpool_Empty(void)
{
    return initialized && packet_count == 0;
}

unsigned DiagnosticSpool_TakeDropped(void)
{
    unsigned result = dropped;
    dropped = 0;
    return result;
}
