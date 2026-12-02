#include "face_curve.h"

#include <math.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

enum { CACHE_COUNT = 8, CACHE_BYTES = 32 * 1024, ANCHOR_LIMIT = 32, SUBDIVISIONS = 4,
    SAMPLE_LIMIT = ANCHOR_LIMIT * SUBDIVISIONS + 1, FILL_ROWS = 4 };

typedef struct {
    float x, y; // Координаты внутри маски, пиксели
} CurvePoint_t;

typedef struct {
    const lv_point_t *anchors; // Постоянный массив точек по индексу опоры
    lv_opa_t *pixels;          // Покрытие по строкам, байт на пиксель
    unsigned width, height;    // Размеры маски, пиксели
    unsigned count, stroke;    // Число опор и толщина контура в пикселях
    uint32_t use;              // Номер последнего обращения
    bool fill, mirror;         // Заливка и отражение
} CurveMask_t;

static CurveMask_t cache[CACHE_COUNT]; // Маски по индексу записи кэша
static CurvePoint_t samples[SAMPLE_LIMIT]; // Точки по индексу вдоль линии
static unsigned allocated;
static uint32_t sequence;

/* Порядок обращения позволяет освободить маску, которая дольше всего не рисовалась. */
static CurveMask_t *Oldest(void)
{
    CurveMask_t *oldest = cache;
    for (unsigned index = 0; index < CACHE_COUNT; ++index) {
        CurveMask_t *entry = &cache[index];
        if (entry->pixels && (!oldest->pixels || entry->use < oldest->use))
            oldest = entry;
    }
    return oldest;
}

static void Release(CurveMask_t *mask)
{
    if (!mask->pixels)
        return;
#ifdef ESP_PLATFORM
    heap_caps_free(mask->pixels);
#else
    lv_mem_free(mask->pixels);
#endif
    allocated -= mask->width * mask->height;
    mask->pixels = NULL;
}

static lv_opa_t *Allocate(unsigned size)
{
#ifdef ESP_PLATFORM
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    return lv_mem_alloc(size);
#endif
}

/* Шаблонный сплайн сохраняет крайние точки открытой линии и кончик сердца. */
static float Spline(float a, float b, float c, float d, float t)
{
    return b + t * (0.5f * (c - a) + t * (a - 2.5f * b + 2 * c - 0.5f * d +
        t * (0.5f * (d - a) + 1.5f * (b - c))));
}

static unsigned Sample(const CurveMask_t *mask)
{
    const lv_point_t *anchors = mask->anchors;
    unsigned count = mask->count;
    bool loop = mask->fill && anchors[0].x == anchors[count - 1].x && anchors[0].y == anchors[count - 1].y;
    if (loop)
        --count;
    unsigned segments = mask->fill ? count : count - 1;
    int pad = mask->stroke / 2;
    float width = (mask->width - LV_MAX(mask->stroke, 1u)) * 0.01f;
    float height = (mask->height - LV_MAX(mask->stroke, 1u)) * 0.01f;
    unsigned used = 0;
    for (unsigned index = 0; index < segments; ++index) {
        unsigned previous = index ? index - 1 : mask->fill ? count - 1 : 0;
        unsigned next = (index + 1) % count;
        unsigned after = next + 1 < count ? next + 1 : mask->fill ? 0 : next;
        lv_point_t a = anchors[previous], b = anchors[index], c = anchors[next], d = anchors[after];
        for (unsigned part = 0; part < SUBDIVISIONS; ++part) {
            float t = (float)part / SUBDIVISIONS;
            float x = Spline(a.x, b.x, c.x, d.x, t);
            float y = Spline(a.y, b.y, c.y, d.y, t);
            samples[used++] = (CurvePoint_t){pad + (mask->mirror ? 100 - x : x) * width, pad + y * height};
        }
    }
    lv_point_t end = anchors[mask->fill ? 0 : count - 1];
    samples[used++] = (CurvePoint_t){pad + (mask->mirror ? 100 - end.x : end.x) * width, pad + end.y * height};
    return used;
}

/* Подстроки оценивают долю пикселя внутри заливки, включая вогнутую улыбку. */
static void Fill(CurveMask_t *mask, unsigned count)
{
    for (unsigned y = 0; y < mask->height; ++y) {
        lv_opa_t *row = mask->pixels + y * mask->width;
        for (unsigned sub = 0; sub < FILL_ROWS; ++sub) {
            float at = (float)y - 0.5f + ((float)sub + 0.5f) / FILL_ROWS;
            float crossings[SAMPLE_LIMIT]; // Пересечения по возрастанию координаты x
            unsigned used = 0;
            for (unsigned index = 1; index < count; ++index) {
                CurvePoint_t a = samples[index - 1], b = samples[index];
                if (!((a.y <= at && at < b.y) || (b.y <= at && at < a.y)))
                    continue;
                float x = a.x + (b.x - a.x) * (at - a.y) / (b.y - a.y);
                unsigned position = used++;
                while (position && crossings[position - 1] > x) {
                    crossings[position] = crossings[position - 1];
                    --position;
                }
                crossings[position] = x;
            }
            for (unsigned index = 1; index < used; index += 2) {
                float left = crossings[index - 1], right = crossings[index];
                int first = LV_MAX(0, (int)floorf(left + 0.5f));
                int last = LV_MIN((int)mask->width - 1, (int)floorf(right + 0.5f));
                for (int x = first; x <= last; ++x) {
                    float coverage = LV_MIN(right, x + 0.5f) - LV_MAX(left, x - 0.5f);
                    unsigned alpha = (unsigned)(LV_MAX(0, coverage) * (256.0f / FILL_ROWS));
                    row[x] = LV_MIN(255u, row[x] + alpha);
                }
            }
        }
    }
}

/* Кромка строится из общей дистанции до линии без наложения цветов на стыках. */
static void Stroke(CurveMask_t *mask, unsigned count)
{
    float edge = mask->stroke * 0.5f + 0.5f;
    float outer = edge * edge;
    float inner = (edge - 1) * (edge - 1);
    for (unsigned index = 1; index < count; ++index) {
        CurvePoint_t a = samples[index - 1], b = samples[index];
        float dx = b.x - a.x, dy = b.y - a.y;
        float length = dx * dx + dy * dy;
        float inverse = length > 0 ? 1 / length : 0;
        int left = LV_MAX(0, (int)floorf(LV_MIN(a.x, b.x) - edge));
        int right = LV_MIN((int)mask->width - 1, (int)ceilf(LV_MAX(a.x, b.x) + edge));
        int top = LV_MAX(0, (int)floorf(LV_MIN(a.y, b.y) - edge));
        int bottom = LV_MIN((int)mask->height - 1, (int)ceilf(LV_MAX(a.y, b.y) + edge));
        for (int y = top; y <= bottom; ++y) {
            lv_opa_t *row = mask->pixels + y * mask->width;
            for (int x = left; x <= right; ++x) {
                if (row[x] == LV_OPA_COVER)
                    continue;
                float px = x - a.x, py = y - a.y;
                float t = LV_CLAMP(0, (px * dx + py * dy) * inverse, 1);
                px -= t * dx;
                py -= t * dy;
                float distance = px * px + py * py;
                if (distance < outer) {
                    lv_opa_t alpha = distance <= inner ? LV_OPA_COVER : (lv_opa_t)((edge - sqrtf(distance)) * LV_OPA_COVER);
                    row[x] = LV_MAX(row[x], alpha);
                }
            }
        }
    }
}

/* Размер и отражение задают форму. Положение и цвет входят только в отрисовку. */
static CurveMask_t *Mask(unsigned width, unsigned height, const lv_point_t *anchors,
    unsigned count, unsigned stroke, bool fill, bool mirror)
{
    CurveMask_t *free_entry = NULL;
    for (unsigned index = 0; index < CACHE_COUNT; ++index) {
        CurveMask_t *entry = &cache[index];
        if (!entry->pixels)
            free_entry = entry;
        else if (entry->width == width && entry->height == height && entry->anchors == anchors &&
            entry->count == count && entry->stroke == stroke && entry->fill == fill && entry->mirror == mirror)
            return entry;
    }
    CurveMask_t *mask = free_entry ? free_entry : Oldest();
    Release(mask);
    unsigned size = width * height;
    while (allocated + size > CACHE_BYTES)
        Release(Oldest());
    lv_opa_t *pixels = Allocate(size);
    while (!pixels && allocated) {
        Release(Oldest());
        pixels = Allocate(size);
    }
    if (!pixels)
        return NULL;

    *mask = (CurveMask_t){anchors, pixels, width, height, count, stroke, 0, fill, mirror};
    allocated += size;
    memset(pixels, 0, size);
    unsigned points = Sample(mask);
    if (fill)
        Fill(mask, points);
    if (stroke)
        Stroke(mask, points);
    return mask;
}

/* LVGL смешивает цвет по покрытию уже рассчитанной маски A8. */
void FaceCurve_Draw(lv_draw_ctx_t *context, const lv_area_t *box, const lv_point_t *anchors,
    unsigned count, lv_color_t color, unsigned stroke, bool fill, bool mirror)
{
    int width = lv_area_get_width(box), height = lv_area_get_height(box);
    if (count < (fill ? 3u : 2u) || count > ANCHOR_LIMIT || (!fill && !stroke) ||
        width <= 0 || height <= 0 || (unsigned)width < stroke || (unsigned)height < stroke ||
        (uint32_t)width * height > CACHE_BYTES)
        return;
    CurveMask_t *mask = Mask(width, height, anchors, count, stroke, fill, mirror);
    if (!mask)
        return;
    mask->use = ++sequence;
    lv_draw_img_dsc_t draw;
    lv_draw_img_dsc_init(&draw);
    draw.recolor = color;
    draw.recolor_opa = LV_OPA_COVER;
    lv_draw_img_decoded(context, &draw, box, mask->pixels, LV_IMG_CF_ALPHA_8BIT);
}
