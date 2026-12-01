#include "id3.h"

#include <stdint.h>
#include <string.h>

enum {
    ID3_HEADER = 10,
    FRAME_HEADER = 10,
    MAX_FRAMES = 64,
    TEXT_BYTES = ID3_TEXT_BYTES * 2 + 2,
    V1_BYTES = 128,
    V1_FIELD_BYTES = 30,
};

/* Размер ID3v2.3 хранится целым big endian, в syncsafe каждый байт несет семь бит. */
static bool Size(const uint8_t *bytes, bool syncsafe, uint32_t *value)
{
    *value = 0;
    for (unsigned i = 0; i < 4; ++i) {
        if (syncsafe && bytes[i] & 0x80)
            return false;
        *value = (*value << (syncsafe ? 7 : 8)) | bytes[i];
    }
    return true;
}

/* Читает одну кодовую точку UTF-8 и отвергает лишние байты и недопустимые значения. */
static bool Utf8(const uint8_t **bytes, const uint8_t *end, uint32_t *code)
{
    uint8_t first = *(*bytes)++;
    *code = first;
    if (first < 0x80)
        return true;
    if (first < 0xc2 || first > 0xf4)
        return false;
    unsigned tail = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
    if ((size_t)(end - *bytes) < tail)
        return false;
    *code = first & (0x7f >> (tail + 1));
    for (unsigned i = 0; i < tail; ++i) {
        uint8_t byte = *(*bytes)++;
        if ((byte & 0xc0) != 0x80)
            return false;
        *code = (*code << 6) | (byte & 0x3f);
    }
    return (tail < 2 || *code >= 0x800) && (tail < 3 || *code >= 0x10000) &&
        *code <= 0x10ffff && (*code < 0xd800 || *code > 0xdfff);
}

/* Читает слово UTF-16 с учетом порядка байтов. */
static uint32_t Word(const uint8_t *bytes, bool little)
{
    return little ? bytes[0] | (uint32_t)bytes[1] << 8 : (uint32_t)bytes[0] << 8 | bytes[1];
}

/* Читает одну кодовую точку UTF-16, включая пары суррогатов. */
static bool Utf16(const uint8_t **bytes, const uint8_t *end, bool little, uint32_t *code)
{
    if (end - *bytes < 2)
        return false;
    *code = Word(*bytes, little);
    *bytes += 2;
    if (*code < 0xd800 || *code > 0xdfff)
        return true;
    if (*code >= 0xdc00 || end - *bytes < 2)
        return false;
    uint32_t low = Word(*bytes, little);
    *bytes += 2;
    if (low < 0xdc00 || low > 0xdfff)
        return false;
    *code = 0x10000 + ((*code - 0xd800) << 10) + (low - 0xdc00);
    return true;
}

/* Записывает целую кодовую точку либо сохраняет прежнюю границу строки. */
static unsigned PutUtf8(char *text, unsigned capacity, uint32_t code)
{
    unsigned width = code < 0x80 ? 1 : code < 0x800 ? 2 : code < 0x10000 ? 3 : 4;
    if (width > capacity)
        return 0;
    for (unsigned i = width - 1; i; --i) {
        text[i] = (char)(0x80 | (code & 0x3f));
        code >>= 6;
    }
    unsigned prefix = width == 1 ? 0 : (0xff << (8 - width)) & 0xff;
    text[0] = (char)(prefix | code);
    return width;
}

/* Берет первое текстовое значение и заменяет управляющие знаки пробелом. */
static void Text(char *text, const uint8_t *bytes, size_t count, unsigned encoding)
{
    const uint8_t *end = bytes + count;
    bool little = false;
    if (encoding == 1) {
        if (count < 2)
            return;
        uint32_t bom = Word(bytes, false);
        if (bom != 0xfffe && bom != 0xfeff)
            return;
        little = bom == 0xfffe;
        bytes += 2;
    } else if (encoding == 3 && count >= 3 && !memcmp(bytes, "\xef\xbb\xbf", 3)) {
        bytes += 3;
    }

    unsigned used = 0;
    while (bytes < end && used < ID3_TEXT_BYTES - 1) {
        uint32_t code;
        bool valid = true;
        if (encoding == 0)
            code = *bytes++;
        else if (encoding == 3)
            valid = Utf8(&bytes, end, &code);
        else
            valid = Utf16(&bytes, end, little, &code);
        if (!valid) {
            used = 0;
            break;
        }
        if (!code)
            break;
        if (code < 0x20 || (code >= 0x7f && code <= 0x9f))
            code = ' ';
        unsigned width = PutUtf8(text + used, ID3_TEXT_BYTES - 1 - used, code);
        if (!width)
            break;
        used += width;
    }
    while (used && text[used - 1] == ' ')
        --used;
    text[used] = 0;
}

/* Неизвестные флаги, группировка, преобразование размера и несинхронизация исключают чтение кадра. */
static bool PlainFrame(const uint8_t *header, bool v24)
{
    unsigned statusAllowed = v24 ? 0x70 : 0xe0;
    return !(header[8] & ~statusAllowed) && !header[9];
}

/* Тела обложек и других нетекстовых кадров пропускаются позиционированием. */
static void Frames(FILE *file, Id3Info_t *info, long cursor, long end, bool v24)
{
    uint8_t header[FRAME_HEADER];
    for (unsigned frame = 0; frame < MAX_FRAMES && end - cursor >= FRAME_HEADER; ++frame) {
        if (fseek(file, cursor, SEEK_SET) || fread(header, 1, sizeof(header), file) != sizeof(header))
            break;
        bool valid = true;
        for (unsigned i = 0; i < 4; ++i) {
            unsigned ch = header[i];
            valid &= (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
        }
        cursor += FRAME_HEADER;
        uint32_t size;
        if (!valid || !Size(header + 4, v24, &size) || size > (unsigned long)(end - cursor))
            break;
        char *out = !memcmp(header, "TIT2", 4) ? info->title : !memcmp(header, "TPE1", 4) ? info->artist : NULL;
        if (out && !*out && size > 1 && PlainFrame(header, v24)) {
            uint8_t text[TEXT_BYTES];
            size_t count = size < sizeof(text) ? size : sizeof(text);
            if (fread(text, 1, count, file) == count && text[0] <= (v24 ? 3 : 1))
                Text(out, text + 1, count - 1, text[0]);
        }
        if (info->title[0] && info->artist[0])
            break;
        cursor += size;
    }
}

/* Проверяет размер тега и различающиеся границы расширенного заголовка двух версий. */
static void ReadV2(FILE *file, long length, Id3Info_t *info)
{
    uint8_t header[ID3_HEADER];
    if (length < ID3_HEADER || fseek(file, 0, SEEK_SET) ||
        fread(header, 1, sizeof(header), file) != sizeof(header) || memcmp(header, "ID3", 3))
        return;
    bool v24 = header[3] == 4;
    unsigned allowed = v24 ? 0x50 : 0x40;
    uint32_t size;
    if ((!v24 && header[3] != 3) || header[4] == 0xff || (header[5] & ~allowed) ||
        !Size(header + 6, true, &size) || size > (unsigned long)(length - ID3_HEADER))
        return;
    long end = ID3_HEADER + (long)size;
    if (header[5] & 0x10) {
        uint8_t footer[ID3_HEADER];
        if (length - end < ID3_HEADER || fseek(file, end, SEEK_SET) ||
            fread(footer, 1, sizeof(footer), file) != sizeof(footer) ||
            memcmp(footer, "3DI", 3) || memcmp(footer + 3, header + 3, ID3_HEADER - 3) ||
            fseek(file, ID3_HEADER, SEEK_SET))
            return;
    }
    long cursor = ID3_HEADER;
    if (header[5] & 0x40) {
        uint8_t extension[4];
        uint32_t extra;
        if (size < sizeof(extension) || fread(extension, 1, sizeof(extension), file) != sizeof(extension) ||
            !Size(extension, v24, &extra))
            return;
        if (v24 ? extra < 6 || extra > size : (extra != 6 && extra != 10) || extra > size - sizeof(extension))
            return;
        cursor += extra + (v24 ? 0 : sizeof(extension));
    }
    Frames(file, info, cursor, end, v24);
}

/* ID3v1 дополняет отсутствующие поля из двух фиксированных строк в конце файла. */
static void ReadV1(FILE *file, long length, Id3Info_t *info)
{
    uint8_t tag[3 + 2 * V1_FIELD_BYTES];
    if (length < V1_BYTES || fseek(file, -V1_BYTES, SEEK_END) ||
        fread(tag, 1, sizeof(tag), file) != sizeof(tag) || memcmp(tag, "TAG", 3))
        return;
    if (!info->title[0])
        Text(info->title, tag + 3, V1_FIELD_BYTES, 0);
    if (!info->artist[0])
        Text(info->artist, tag + 3 + V1_FIELD_BYTES, V1_FIELD_BYTES, 0);
}

/* Размер файла ограничивает каждое позиционирование, исходный указатель восстанавливается. */
bool Id3_Read(FILE *file, Id3Info_t *info)
{
    if (!info)
        return false;
    *info = (Id3Info_t){0};
    if (!file)
        return false;
    long start = ftell(file);
    if (start < 0)
        return false;
    if (!fseek(file, 0, SEEK_END)) {
        long length = ftell(file);
        ReadV2(file, length, info);
        if (!info->title[0] || !info->artist[0])
            ReadV1(file, length, info);
    }
    if (fseek(file, start, SEEK_SET))
        *info = (Id3Info_t){0};
    return info->title[0] || info->artist[0];
}
