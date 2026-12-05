#include "mp3_index.h"

#include <string.h>
#include "esp_heap_caps.h"

enum {
    HEADER_BYTES = 4,
    ID3_HEADER_BYTES = 10,
    ID3V1_BYTES = 128,
    MAX_FRAME_BYTES = 1441,
    WINDOW_BYTES = MAX_FRAME_BYTES * 2 + HEADER_BYTES,
    SEARCH_BYTES = 65536,
    ANCHORS = 128,
    INITIAL_STRIDE = 16,
};

typedef struct {
    uint16_t bytes; // Полный размер кадра, байты
    uint16_t rate;  // Частота PCM, Гц
} Header_t;

typedef struct {
    uint8_t window[WINDOW_BYTES]; // Последовательное окно, байты от абсолютного offset
    uint32_t offset;             // Абсолютная позиция первого байта окна
    uint32_t next;               // Следующее смещение внешнего куска, байты
    uint32_t frame;              // Номер ближайшего ожидаемого MPEG-кадра
    uint32_t xing_frames;        // Число звуковых кадров из Xing/Info либо ноль
    uint32_t skip;               // Остаток пропуска начального ID3v2, байты
    uint32_t searched;           // Пропущенные байты при поиске первого sync
    uint16_t head;               // Индекс первого байта окна
    uint16_t count;              // Число байтов в окне
    uint16_t rate;               // Частота подтвержденного потока, Гц
    bool initial;                // Проверка начального ID3v2 еще ожидается
    bool anchor;                 // Скан требует совпадения с подтвержденной опорой
    bool locked;                 // Найдена непрерывная цепочка заголовков
    Mp3IndexResult_t result;     // Состояние приема либо итог
} Parser_t;

typedef struct {
    uint32_t frame;  // Абсолютный номер MPEG-кадра
    uint32_t offset; // Абсолютная позиция заголовка, байты
} Anchor_t;

struct Mp3Index {
    Parser_t parser;         // Последовательный разбор заголовков
    Anchor_t anchors[ANCHORS]; // Опоры по возрастанию номера кадра
    uint32_t stride;         // Интервал между опорами, кадры
    unsigned count;          // Число занятых опор
};

struct Mp3IndexScan {
    Parser_t parser;    // Разбор от известной границы кадра
    uint32_t target;    // Номер кадра начала прогрева
    uint32_t found;     // Абсолютное смещение начала прогрева, байты
};

typedef bool (*FrameVisitor_t)(void *context, uint32_t frame, uint32_t offset);

/* Вычисляет размер обычного кадра Layer III по его собственному битрейту. */
static bool Header(const uint8_t *data, Header_t *header)
{
    static const uint16_t rates[] = {44100, 48000, 32000}; // Частоты MPEG-1 по индексу заголовка, Гц
    static const uint16_t mpeg1[] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320}; // кбит/с
    static const uint16_t mpeg2[] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160}; // кбит/с
    unsigned version = (data[1] >> 3) & 3;
    unsigned bitrate = data[2] >> 4;
    unsigned frequency = (data[2] >> 2) & 3;
    if (data[0] != 0xff || (data[1] & 0xe6) != 0xe2 || (version != 3 && version != 2) ||
        !bitrate || bitrate == 15 || frequency == 3 || (data[3] & 3) == 2)
        return false;
    bool low = version == 2;
    unsigned rate = rates[frequency] >> low;
    if (low && rate != 16000)
        return false;
    unsigned bytes = (low ? 72000 * mpeg2[bitrate] : 144000 * mpeg1[bitrate]) / rate +
        ((data[2] >> 1) & 1);
    header->bytes = bytes;
    header->rate = rate;
    return true;
}

/* Сдвиг окна сохраняет абсолютную позицию при подаче сдвинутых кусков. */
static void Consume(Parser_t *parser, unsigned bytes)
{
    parser->offset += bytes;
    parser->head += bytes;
    parser->count -= bytes;
    if (!parser->count)
        parser->head = 0;
}

/* Начальный ID3v2 пропускается по syncsafe размеру вместе с его возможным footer. */
static Mp3IndexResult_t Start(Parser_t *parser, bool eof)
{
    const uint8_t *data = parser->window + parser->head;
    if (parser->count < 3)
        return eof ? (parser->count ? MP3_INDEX_INVALID : MP3_INDEX_END) : MP3_INDEX_MORE;
    if (memcmp(data, "ID3", 3)) {
        parser->initial = false;
        return MP3_INDEX_MORE;
    }
    if (parser->count < ID3_HEADER_BYTES)
        return eof ? MP3_INDEX_INVALID : MP3_INDEX_MORE;
    unsigned version = data[3];
    unsigned allowed = version == 2 ? 0xc0 : version == 3 ? 0xe0 : 0xf0;
    if (version < 2 || version > 4 || data[4] == 0xff || (data[5] & ~allowed))
        return MP3_INDEX_INVALID;
    uint32_t size = 0;
    for (unsigned i = 6; i < ID3_HEADER_BYTES; ++i) {
        if (data[i] & 0x80)
            return MP3_INDEX_INVALID;
        size = size << 7 | data[i];
    }
    parser->skip = size + (version == 4 && (data[5] & 0x10) ? ID3_HEADER_BYTES : 0);
    Consume(parser, ID3_HEADER_BYTES);
    parser->initial = false;
    return MP3_INDEX_MORE;
}

/* Захват требует три заголовка на вычисленных границах с одной частотой. */
static Mp3IndexResult_t Lock(Parser_t *parser, const Header_t *first, bool eof)
{
    const uint8_t *data = parser->window + parser->head;
    Header_t second, third;
    if (!first->bytes || (parser->anchor && first->rate != parser->rate))
        return MP3_INDEX_INVALID;
    unsigned next = first->bytes;
    if (parser->count < next + HEADER_BYTES)
        return eof ? MP3_INDEX_INVALID : MP3_INDEX_MORE;
    if (!Header(data + next, &second) || second.rate != first->rate)
        return MP3_INDEX_INVALID;
    next += second.bytes;
    if (parser->count < next + HEADER_BYTES)
        return eof ? MP3_INDEX_INVALID : MP3_INDEX_MORE;
    if (!Header(data + next, &third) || third.rate != first->rate)
        return MP3_INDEX_INVALID;
    parser->locked = true;
    parser->rate = first->rate;
    return MP3_INDEX_MORE;
}

/* Xing/Info использует фиксированное смещение по версии и каналам, в том числе при CRC. */
static uint32_t XingFrames(const uint8_t *data, const Header_t *header)
{
    bool mono = (data[3] >> 6) == 3;
    unsigned side = header->rate == 16000 ? (mono ? 9 : 17) : (mono ? 17 : 32);
    unsigned offset = HEADER_BYTES + side;
    if (header->bytes < offset + 12)
        return 0;
    const uint8_t *tag = data + offset;
    if ((memcmp(tag, "Xing", 4) && memcmp(tag, "Info", 4)) || tag[4] || tag[5] || tag[6] ||
        tag[7] > 15 || !(tag[7] & 1))
        return 0;
    unsigned options = (tag[7] & 2 ? 4 : 0) + (tag[7] & 4 ? 100 : 0) + (tag[7] & 8 ? 4 : 0);
    if (header->bytes < offset + 12 + options)
        return 0;
    return (uint32_t)tag[8] << 24 | (uint32_t)tag[9] << 16 | (uint32_t)tag[10] << 8 | tag[11];
}

/* До захвата поиск ограничен; после захвата разрыв запрещает дальнейшую нумерацию. */
static Mp3IndexResult_t Parse(Parser_t *parser, bool eof, FrameVisitor_t visit, void *context)
{
    if (parser->initial) {
        Mp3IndexResult_t result = Start(parser, eof);
        if (parser->initial || result != MP3_INDEX_MORE)
            return result;
    }
    if (parser->skip) {
        unsigned skip = parser->count < parser->skip ? parser->count : parser->skip;
        Consume(parser, skip);
        parser->skip -= skip;
        if (parser->skip)
            return eof ? MP3_INDEX_INVALID : MP3_INDEX_MORE;
    }
    while (parser->count >= HEADER_BYTES) {
        Header_t header = {0};
        const uint8_t *data = parser->window + parser->head;
        bool valid = Header(data, &header);
        if (!parser->locked) {
            Mp3IndexResult_t result = Lock(parser, &header, eof);
            if (result == MP3_INDEX_INVALID) {
                if (parser->anchor || parser->searched == SEARCH_BYTES)
                    return MP3_INDEX_INVALID;
                ++parser->searched;
                Consume(parser, 1);
                continue;
            }
            if (!parser->locked)
                return MP3_INDEX_MORE;
        }
        if (!valid || header.rate != parser->rate) {
            // ID3v1 допустим только целиком в конце файла.
            if (!memcmp(data, "TAG", 3) && parser->count <= ID3V1_BYTES) {
                if (!eof)
                    return MP3_INDEX_MORE;
                if (parser->count == ID3V1_BYTES)
                    return MP3_INDEX_END;
            }
            return MP3_INDEX_INVALID;
        }
        if (parser->count < header.bytes)
            return eof ? MP3_INDEX_INVALID : MP3_INDEX_MORE;
        if (!parser->frame && !parser->anchor)
            parser->xing_frames = XingFrames(data, &header);
        if (visit(context, parser->frame, parser->offset))
            return MP3_INDEX_FOUND;
        ++parser->frame;
        Consume(parser, header.bytes);
    }
    if (!eof)
        return MP3_INDEX_MORE;
    return parser->count || !parser->locked ? MP3_INDEX_INVALID : MP3_INDEX_END;
}

/* Кусок больше окна разбивается, а буфер смещается только после заполнения. */
static Mp3IndexResult_t Feed(Parser_t *parser, uint32_t offset, const uint8_t *bytes, size_t size,
    bool eof, FrameVisitor_t visit, void *context)
{
    if (offset != parser->next || size > MP3_INDEX_FEED_BYTES || size > UINT32_MAX - offset || (size && !bytes))
        return MP3_INDEX_INVALID;
    if (parser->result != MP3_INDEX_MORE)
        return size ? MP3_INDEX_INVALID : parser->result;
    parser->next = offset + size;
    while (size) {
        if (parser->skip && !parser->count) {
            size_t skip = size < parser->skip ? size : parser->skip;
            parser->skip -= skip;
            parser->offset += skip;
            bytes += skip;
            size -= skip;
            if (!size)
                break;
        }
        unsigned tail = parser->head + parser->count;
        if (tail == WINDOW_BYTES && parser->head) {
            memmove(parser->window, parser->window + parser->head, parser->count);
            parser->head = 0;
            tail = parser->count;
        }
        unsigned room = WINDOW_BYTES - tail;
        if (!room)
            return parser->result = MP3_INDEX_INVALID;
        unsigned part = size < room ? size : room;
        memcpy(parser->window + tail, bytes, part);
        parser->count += part;
        bytes += part;
        size -= part;
        parser->result = Parse(parser, eof && !size, visit, context);
        if (parser->result != MP3_INDEX_MORE)
            return parser->result;
    }
    if (eof)
        parser->result = Parse(parser, true, visit, context);
    return parser->result;
}

/* При заполнении сохраняются четные опоры и удваивается интервал. */
static bool SaveAnchor(void *context, uint32_t frame, uint32_t offset)
{
    Mp3Index_t *index = context;
    if (frame % index->stride)
        return false;
    if (index->count == ANCHORS) {
        for (unsigned i = 0; i < ANCHORS / 2; ++i)
            index->anchors[i] = index->anchors[2 * i];
        index->count = ANCHORS / 2;
        index->stride *= 2;
    }
    if (!(frame % index->stride))
        index->anchors[index->count++] = (Anchor_t){.frame = frame, .offset = offset};
    return false;
}

Mp3Index_t *Mp3Index_Open(void)
{
    Mp3Index_t *index = heap_caps_calloc(1, sizeof(*index), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (index) {
        index->parser.initial = true;
        index->stride = INITIAL_STRIDE;
    }
    return index;
}

void Mp3Index_Close(Mp3Index_t *index)
{
    heap_caps_free(index);
}

Mp3IndexResult_t Mp3Index_Feed(Mp3Index_t *index, uint32_t offset, const uint8_t *bytes, size_t size, bool eof)
{
    if (!index)
        return MP3_INDEX_INVALID;
    return Feed(&index->parser, offset, bytes, size, eof, SaveAnchor, index);
}

uint32_t Mp3Index_NextOffset(const Mp3Index_t *index)
{
    return index ? index->parser.next : 0;
}

/* Чистый конец подтверждает длительность по фактическому числу кадров. */
uint64_t Mp3Index_Duration(const Mp3Index_t *index)
{
    if (!index || !index->parser.locked || index->parser.result == MP3_INDEX_INVALID)
        return 0;
    const Parser_t *parser = &index->parser;
    uint32_t frames = parser->xing_frames;
    if (parser->result == MP3_INDEX_END)
        frames = parser->frame - (frames != 0);
    else if (!frames || parser->frame > (uint64_t)frames + 1)
        return 0;
    unsigned samples = parser->rate == 16000 ? 576 : 1152;
    return (uint64_t)frames * samples * 16000 / parser->rate;
}

/* Опора остается не позже старта прогрева и имеет проверяемых соседей. */
bool Mp3Index_Plan(const Mp3Index_t *index, uint32_t target_frame, uint32_t preroll, Mp3IndexPlan_t *plan)
{
    if (!index || !plan || !index->count ||
        (index->parser.result != MP3_INDEX_MORE && target_frame >= index->parser.frame))
        return false;
    uint32_t start = target_frame > preroll ? target_frame - preroll : 0;
    unsigned i = index->count - 1;
    while (i && (index->anchors[i].frame > start || index->parser.frame - index->anchors[i].frame < 3))
        --i;
    *plan = (Mp3IndexPlan_t){
        .offset = index->anchors[i].offset,
        .frame = index->anchors[i].frame,
        .start_frame = start,
        .target_frame = target_frame,
        .audio_first_frame = index->parser.xing_frames ? 1 : 0,
        .sample_rate = index->parser.rate,
        .samples_per_frame = index->parser.rate == 16000 ? 576 : 1152,
    };
    return true;
}

/* Скан заканчивается только на подтвержденном полном кадре. */
static bool FindFrame(void *context, uint32_t frame, uint32_t offset)
{
    Mp3IndexScan_t *scan = context;
    if (frame != scan->target)
        return false;
    scan->found = offset;
    return true;
}

Mp3IndexScan_t *Mp3IndexScan_Open(const Mp3IndexPlan_t *plan)
{
    if (!plan || plan->frame > plan->start_frame || plan->start_frame > plan->target_frame ||
        plan->frame == UINT32_MAX || (plan->sample_rate != 16000 && plan->sample_rate != 32000 &&
        plan->sample_rate != 44100 && plan->sample_rate != 48000))
        return NULL;
    Mp3IndexScan_t *scan = heap_caps_calloc(1, sizeof(*scan), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (scan) {
        scan->parser.offset = plan->offset;
        scan->parser.next = plan->offset;
        scan->parser.frame = plan->frame;
        scan->parser.rate = plan->sample_rate;
        scan->parser.anchor = true;
        scan->target = plan->start_frame;
    }
    return scan;
}

void Mp3IndexScan_Close(Mp3IndexScan_t *scan)
{
    heap_caps_free(scan);
}

Mp3IndexResult_t Mp3IndexScan_Feed(Mp3IndexScan_t *scan, uint32_t offset, const uint8_t *bytes,
    size_t size, bool eof, uint32_t *found_offset)
{
    if (!scan || !found_offset)
        return MP3_INDEX_INVALID;
    Mp3IndexResult_t result = Feed(&scan->parser, offset, bytes, size, eof, FindFrame, scan);
    if (result == MP3_INDEX_FOUND)
        *found_offset = scan->found;
    return result;
}
