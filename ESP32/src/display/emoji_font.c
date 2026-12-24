#include "emoji_font.h"
#include "emoji_asset.h"

#include <stdint.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "miniz.h"

LV_FONT_DECLARE(petbox_ui_font);
LV_FONT_DECLARE(petbox_ui_name_font);
LV_FONT_DECLARE(petbox_ui_title_font);
#include "emoji_font_data.inc"
#include "emoji_color_asset.inc"
#include "emoji_gift_color.inc"

_Static_assert(EMOJI_BPP == 1, "Emoji reading glyphs use one bit per pixel");

enum { EMOJI_FIRST = 0xe000, EMOJI_COLOR_FIRST = 0xe900, EMOJI_READING_PIXELS = 24, EMOJI_LARGE_PIXELS = 36,
       EMOJI_LIST_PIXELS = 20, COLOR_CACHE_SLOTS = 8, LARGE_BITMAP_BYTES = 4096 }; // Диапазоны и размеры глифов, пиксели и байты
enum { EMOJI_HEART_FALLBACK = EMOJI_COLOR_FIRST + EMOJI_COLOR_GLYPHS,
       EMOJI_SMILE_FALLBACK, EMOJI_PARTY_FALLBACK }; // Цветные глифы письма без загруженного ресурса
_Static_assert(EMOJI_FIRST + EMOJI_GLYPHS <= EMOJI_COLOR_FIRST &&
               EMOJI_PARTY_FALLBACK < 0xf900, "Emoji PUA ranges");
static uint8_t *atlas;           // Таблица последовательностей и битовые карты в PSRAM
static bool attempted;           // Распаковка выполняется единожды в задаче интерфейса
typedef struct {
    lv_img_dsc_t image; // Дескриптор цветного глифа для LVGL
    unsigned glyph;     // Номер глифа в атласе плюс один, ноль для пустой записи
    unsigned size;      // Размер изображения, пиксели
    uint8_t pixels[EMOJI_LARGE_PIXELS * EMOJI_LARGE_PIXELS * 3]; // RGB565 и альфа на пиксель
} ColorSlot_t;
static ColorSlot_t *color_cache; // Декодированные глифы, которыми владеет задача интерфейса
static tinfl_decompressor *color_decoder; // Рабочие таблицы декодера в PSRAM
static unsigned color_next; // Следующая запись кэша для замещения
static uint8_t *large_bitmap; // Рабочая альфа-маска крупного глифа в PSRAM

static bool ColorSlotsReady(void)
{
    if (!color_cache)
        color_cache = heap_caps_calloc(COLOR_CACHE_SLOTS, sizeof(*color_cache), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!color_decoder)
        color_decoder = heap_caps_malloc(sizeof(*color_decoder), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return color_cache && color_decoder;
}

bool EmojiFont_ColorReady(void)
{
    return EmojiAsset_Data() && ColorSlotsReady();
}

/* ROM miniz распаковывает неизменяемые данные без отдельного декодера во Flash. */
static bool Load(void)
{
    if (!attempted) {
        attempted = true;
        atlas = heap_caps_malloc(EMOJI_RAW_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        // Рабочие таблицы miniz превышают размер стека графической задачи.
        tinfl_decompressor *decoder = heap_caps_malloc(sizeof(*decoder), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        size_t input = sizeof(emoji_compressed);
        size_t output = EMOJI_RAW_BYTES;
        tinfl_status status = TINFL_STATUS_FAILED;
        if (atlas && decoder) {
            tinfl_init(decoder);
            status = tinfl_decompress(decoder, emoji_compressed, &input, atlas, atlas, &output,
                TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
        }
        heap_caps_free(decoder);
        if (status != TINFL_STATUS_DONE || input != sizeof(emoji_compressed) || output != EMOJI_RAW_BYTES) {
            heap_caps_free(atlas);
            atlas = NULL;
        }
    }
    return atlas != NULL;
}

/* Поля дерева хранятся отдельными плоскостями байтов по индексу узла. */
static unsigned NodeField(const uint8_t *tree, unsigned nodes, unsigned node, unsigned plane, unsigned bytes)
{
    unsigned value = 0;
    for (unsigned byte = 0; byte < bytes; ++byte)
        value |= (unsigned)tree[(plane + byte) * nodes + node] << (8 * byte);
    return value;
}

/* Дочерние узлы отсортированы по кодовой точке Unicode. */
static unsigned Find(const uint8_t *tree, unsigned nodes, unsigned node, uint32_t codepoint)
{
    unsigned left = NodeField(tree, nodes, node, 3, 2);
    unsigned right = left + NodeField(tree, nodes, node, 5, 2);
    while (left < right) {
        unsigned middle = left + (right - left) / 2;
        uint32_t value = NodeField(tree, nodes, middle, 0, 3);
        if (value == codepoint)
            return middle;
        if (value < codepoint)
            left = middle + 1;
        else
            right = middle;
    }
    return 0;
}

/* Декодер LVGL читает ровно один символ, включая неизвестные кодовые точки. */
static uint32_t Next(const char **text)
{
    uint32_t offset = 0;
    uint32_t value = _lv_txt_encoded_next(*text, &offset);
    *text += offset ? offset : 1;
    return value;
}

/* Наиболее длинная точная последовательность учитывает ZWJ и пропускает FE0F. */
static unsigned Match(const uint8_t *tree, unsigned nodes, const char *text, const char **end)
{
    unsigned node = 0;
    unsigned glyph = 0;
    while (*text) {
        uint32_t value = Next(&text);
        if (value == 0xfe0f && node) {
            if (NodeField(tree, nodes, node, 7, 2))
                *end = text;
            continue;
        }
        if (value == 0xfe0e)
            return 0;
        node = Find(tree, nodes, node, value);
        if (!node)
            break;
        unsigned terminal = NodeField(tree, nodes, node, 7, 2);
        if (terminal) {
            glyph = terminal;
            *end = text;
        }
    }
    return glyph;
}

static unsigned EmojiSize(const lv_font_t *font, unsigned small)
{
    return font->line_height >= 48 ? EMOJI_LARGE_PIXELS : font->line_height > 24 ? EMOJI_READING_PIXELS : small;
}

static bool Glyph(const lv_font_t *font, lv_font_glyph_dsc_t *dsc, uint32_t letter, uint32_t next)
{
    (void)next;
    if ((letter >= EMOJI_COLOR_FIRST && letter < EMOJI_COLOR_FIRST + EMOJI_COLOR_GLYPHS && EmojiFont_ColorReady()) ||
            ((letter >= EMOJI_HEART_FALLBACK && letter <= EMOJI_PARTY_FALLBACK) && ColorSlotsReady())) {
        unsigned size = EmojiSize(font, EMOJI_LIST_PIXELS);
        *dsc = (lv_font_glyph_dsc_t){.adv_w = size + 2, .box_w = size,
            .box_h = size, .ofs_x = 1, .ofs_y = -2, .bpp = LV_IMGFONT_BPP};
        return true;
    }
    if (!atlas || letter < EMOJI_FIRST || letter >= EMOJI_FIRST + EMOJI_GLYPHS)
        return false;
    unsigned size = EmojiSize(font, EMOJI_PIXELS);
    *dsc = (lv_font_glyph_dsc_t){.adv_w = size + 2, .box_w = size,
        .box_h = size, .ofs_x = 1, .ofs_y = -2, .bpp = EMOJI_BPP};
    return true;
}

static uint32_t Little32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

/* Проверенный сжатый глиф распаковывается в общий кэш цветных изображений. */
static const uint8_t *DecodeColorBitmap(unsigned key, unsigned size, const uint8_t *compressed, size_t length)
{
    for (unsigned i = 0; i < COLOR_CACHE_SLOTS; ++i)
        if (color_cache[i].glyph == key && color_cache[i].size == size)
            return (const uint8_t *)&color_cache[i].image;
    size_t input = length;
    uint8_t raw[EMOJI_COLOR_GLYPH_BYTES]; // Палитра и индексы одного глифа
    size_t output = sizeof(raw);
    tinfl_init(color_decoder);
    tinfl_status status = tinfl_decompress(color_decoder, compressed, &input,
        raw, raw, &output, TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
    if (status != TINFL_STATUS_DONE || input != length || output != sizeof(raw))
        return NULL;
    ColorSlot_t *slot = &color_cache[color_next++ % COLOR_CACHE_SLOTS];
    if (slot->glyph)
        lv_img_cache_invalidate_src(&slot->image);
    slot->glyph = key;
    slot->size = size;
    for (unsigned y = 0; y < size; ++y) {
        for (unsigned x = 0; x < size; ++x) {
            unsigned from = y * EMOJI_COLOR_PIXELS / size * EMOJI_COLOR_PIXELS + x * EMOJI_COLOR_PIXELS / size;
            unsigned packed = raw[48 + from / 2];
            unsigned color = from % 2 ? packed & 15 : packed >> 4;
            uint8_t *target = slot->pixels + (y * size + x) * 3;
            const uint8_t *source = raw + color * 3;
#if LV_COLOR_16_SWAP
            target[0] = source[1];
            target[1] = source[0];
#else
            target[0] = source[0];
            target[1] = source[1];
#endif
            target[2] = source[2];
        }
    }
    slot->image = (lv_img_dsc_t){.header = {.cf = LV_IMG_CF_TRUE_COLOR_ALPHA, .w = size, .h = size},
        .data_size = size * size * 3, .data = slot->pixels};
    return (const uint8_t *)&slot->image;
}

/* Основной цветной атлас и встроенные глифы используют одинаковый формат. */
static const uint8_t *ColorBitmap(unsigned glyph, unsigned size)
{
    const uint8_t *index = EmojiAsset_Data() + EMOJI_COLOR_HEADER_BYTES + EMOJI_COLOR_TREE_BYTES;
    uint32_t start = Little32(index + glyph * 4);
    uint32_t end = Little32(index + (glyph + 1) * 4);
    return DecodeColorBitmap(glyph + 1, size, index + EMOJI_COLOR_INDEX_BYTES + start, end - start);
}

static const uint8_t *Bitmap(const lv_font_t *font, uint32_t letter)
{
    if (letter == EMOJI_HEART_FALLBACK && ColorSlotsReady())
        return DecodeColorBitmap(EMOJI_COLOR_GLYPHS + 1, EmojiSize(font, EMOJI_LIST_PIXELS),
            heart_compressed, sizeof(heart_compressed));
    if (letter == EMOJI_PARTY_FALLBACK && ColorSlotsReady())
        return DecodeColorBitmap(EMOJI_COLOR_GLYPHS + 3, EmojiSize(font, EMOJI_LIST_PIXELS),
            party_compressed, sizeof(party_compressed));
    if (letter == EMOJI_SMILE_FALLBACK && ColorSlotsReady())
        return DecodeColorBitmap(EMOJI_COLOR_GLYPHS + 2, EmojiSize(font, EMOJI_LIST_PIXELS),
            smile_compressed, sizeof(smile_compressed));
    if (letter >= EMOJI_COLOR_FIRST && letter < EMOJI_COLOR_FIRST + EMOJI_COLOR_GLYPHS && EmojiFont_ColorReady())
        return ColorBitmap(letter - EMOJI_COLOR_FIRST, EmojiSize(font, EMOJI_LIST_PIXELS));
    if (!atlas || letter < EMOJI_FIRST || letter >= EMOJI_FIRST + EMOJI_GLYPHS)
        return NULL;
    const uint8_t *source = atlas + EMOJI_NODE_BYTES + (letter - EMOJI_FIRST) * EMOJI_BITMAP_BYTES;
    unsigned size = EmojiSize(font, EMOJI_PIXELS);
    if (size == EMOJI_PIXELS)
        return source;
    // Задача графики последовательно рисует глифы из одного временного буфера.
    static uint8_t scaled[EMOJI_LARGE_PIXELS * EMOJI_LARGE_PIXELS / 8]; // Битовая карта крупного глифа
    memset(scaled, 0, sizeof(scaled));
    for (unsigned y = 0; y < size; ++y) {
        for (unsigned x = 0; x < size; ++x) {
            unsigned from = y * EMOJI_PIXELS / size * EMOJI_PIXELS + x * EMOJI_PIXELS / size;
            unsigned to = y * size + x;
            if (source[from / 8] & (0x80u >> (from % 8)))
                scaled[to / 8] |= 0x80u >> (to % 8);
        }
    }
    return scaled;
}

static const lv_font_t emoji_font = {
    .get_glyph_dsc = Glyph, .get_glyph_bitmap = Bitmap,
    .line_height = 24, .base_line = 5, .fallback = &petbox_ui_font
};

static const lv_font_t emoji_read_font = {
    .get_glyph_dsc = Glyph, .get_glyph_bitmap = Bitmap,
    .line_height = 30, .base_line = 6, .fallback = &petbox_ui_name_font
};

static const lv_font_t emoji_title_font = {
    .get_glyph_dsc = Glyph, .get_glyph_bitmap = Bitmap,
    .line_height = 34, .base_line = 7, .fallback = &petbox_ui_title_font
};

/* Крупный шрифт использует контуры штатного заголовочного шрифта в масштабе 3:2. */
static int LargeMetric(int value)
{
    return (3 * value + (value >= 0 ? 1 : -1)) / 2;
}

static bool LargeGlyph(const lv_font_t *font, lv_font_glyph_dsc_t *glyph, uint32_t letter, uint32_t next)
{
    if (Glyph(font, glyph, letter, next))
        return true;
    if (!lv_font_get_glyph_dsc(&petbox_ui_title_font, glyph, letter, next))
        return false;
    glyph->adv_w = LargeMetric(glyph->adv_w);
    glyph->box_w = LargeMetric(glyph->box_w);
    glyph->box_h = LargeMetric(glyph->box_h);
    glyph->ofs_x = LargeMetric(glyph->ofs_x);
    glyph->ofs_y = LargeMetric(glyph->ofs_y);
    return true;
}

static unsigned Alpha4(const uint8_t *pixels, unsigned width, unsigned x, unsigned y)
{
    unsigned offset = y * width + x;
    return offset % 2 ? pixels[offset / 2] & 15 : pixels[offset / 2] >> 4;
}

/* Интерполяция альфа-маски сохраняет сглаживание при крупном чтении. */
static const uint8_t *LargeBitmap(const lv_font_t *font, uint32_t letter)
{
    lv_font_glyph_dsc_t glyph;
    if (Glyph(font, &glyph, letter, 0))
        return Bitmap(font, letter);
    if (!lv_font_get_glyph_dsc(&petbox_ui_title_font, &glyph, letter, 0) || glyph.bpp != 4)
        return NULL;
    const uint8_t *source = lv_font_get_glyph_bitmap(&petbox_ui_title_font, letter);
    unsigned width = LargeMetric(glyph.box_w), height = LargeMetric(glyph.box_h);
    uint8_t *pixels = large_bitmap;
    if (!pixels || !source || !width || !height || (width * height + 1) / 2 > LARGE_BITMAP_BYTES)
        return NULL;
    memset(pixels, 0, (width * height + 1) / 2);
    for (unsigned y = 0; y < height; ++y) {
        unsigned fy = y * glyph.box_h * 256 / height, y0 = fy / 256;
        unsigned y1 = LV_MIN(y0 + 1, glyph.box_h - 1), wy = fy % 256;
        for (unsigned x = 0; x < width; ++x) {
            unsigned fx = x * glyph.box_w * 256 / width, x0 = fx / 256;
            unsigned x1 = LV_MIN(x0 + 1, glyph.box_w - 1), wx = fx % 256;
            unsigned a = Alpha4(source, glyph.box_w, x0, y0) * (256 - wx) + Alpha4(source, glyph.box_w, x1, y0) * wx;
            unsigned b = Alpha4(source, glyph.box_w, x0, y1) * (256 - wx) + Alpha4(source, glyph.box_w, x1, y1) * wx;
            unsigned value = (a * (256 - wy) + b * wy + 32768) / 65536;
            unsigned offset = y * width + x;
            pixels[offset / 2] |= offset % 2 ? value : value << 4;
        }
    }
    return pixels;
}

static const lv_font_t emoji_large_font = {
    .get_glyph_dsc = LargeGlyph, .get_glyph_bitmap = LargeBitmap,
    .line_height = 51, .base_line = 11, .fallback = &petbox_ui_title_font
};

const lv_font_t *EmojiFont_Font(void)
{
    return Load() || EmojiFont_ColorReady() ? &emoji_font : &petbox_ui_font;
}

const lv_font_t *EmojiFont_ReadFont(void)
{
    return Load() || EmojiFont_ColorReady() ? &emoji_read_font : &petbox_ui_name_font;
}

const lv_font_t *EmojiFont_TitleFont(void)
{
    return Load() || EmojiFont_ColorReady() ? &emoji_title_font : &petbox_ui_title_font;
}

const lv_font_t *EmojiFont_LargeFont(void)
{
    Load();
    if (!large_bitmap)
        large_bitmap = heap_caps_malloc(LARGE_BITMAP_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return large_bitmap ? &emoji_large_font : EmojiFont_TitleFont();
}

void EmojiFont_Format(const char *text, char *out, size_t capacity)
{
    if (!capacity)
        return;
    if (!text)
        text = "";
    bool color = EmojiFont_ColorReady();
    const uint8_t *tree = color ? EmojiAsset_Data() + EMOJI_COLOR_HEADER_BYTES : Load() ? atlas : NULL;
    unsigned nodes = color ? EMOJI_COLOR_NODES : EMOJI_NODES;
    size_t written = 0;
    while (*text) {
        const char *end = text;
        unsigned glyph = tree ? Match(tree, nodes, text, &end) : 0;
        if (glyph) {
            uint32_t value = (color ? EMOJI_COLOR_FIRST : EMOJI_FIRST) + glyph - 1;
            const char *first = text;
            uint32_t codepoint = Next(&first);
            if (!color && (codepoint == 0x2764 || codepoint == 0x1f60a || codepoint == 0x1f389) && (first == end ||
                    (first < end && Next(&first) == 0xfe0f && first == end)) && ColorSlotsReady()) {
                value = codepoint == 0x2764 ? EMOJI_HEART_FALLBACK :
                    codepoint == 0x1f60a ? EMOJI_SMILE_FALLBACK : EMOJI_PARTY_FALLBACK;
            }
            if (capacity - written < 4)
                break;
            out[written++] = (char)(0xe0 | value >> 12);
            out[written++] = (char)(0x80 | (value >> 6 & 0x3f));
            out[written++] = (char)(0x80 | (value & 0x3f));
        } else {
            end = text;
            Next(&end);
            size_t bytes = end - text;
            if (bytes >= capacity - written)
                break;
            memcpy(out + written, text, bytes);
            written += bytes;
        }
        text = end;
    }
    out[written] = '\0';
}
