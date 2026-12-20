#include "startup_ring.h"
#include "widgets.h"

#include <math.h>
#include <stdint.h>
#include "esp_heap_caps.h"
#include "src/draw/sw/lv_draw_sw_blend.h"

enum { RING_SIZE = 360, RING_CENTER = 180, RING_RADIUS = 171, RING_WIDTH = 4,
    RING_ANGLE_UNIT = 16, RING_TURN = 360 * RING_ANGLE_UNIT, RING_PIXEL_CAPACITY = 6400,
    RING_TAIL = 36 * RING_ANGLE_UNIT, RING_HEAD = 3 * RING_ANGLE_UNIT };

typedef struct {
    uint16_t offset; // Первый пиксель участка в массиве геометрии
    uint16_t x; // Начальный столбец, пиксели
    uint16_t count; // Длина участка, пиксели
} RingRun_t;

typedef struct {
    uint16_t angle; // Полярный угол в долях градуса
    lv_opa_t coverage; // Покрытие пикселя гладкой границей окружности
} RingPixel_t;

typedef struct {
    RingRun_t rows[RING_SIZE][2]; // Строка экрана и не более двух участков кольца
    RingPixel_t pixels[RING_PIXEL_CAPACITY]; // Углы и покрытие последовательных участков
} RingRaster_t;

static RingRaster_t *raster; // Геометрия хранится в PSRAM до завершения загрузки
static lv_obj_t *ring_object;
static StartupRing_t ring;

/* Края окружности имеют субпиксельное покрытие, углы считаются один раз. */
static void PrepareRaster(void)
{
    raster = heap_caps_calloc(1, sizeof(*raster), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!raster)
        return;
    const int outer = RING_RADIUS + 1, inner = RING_RADIUS - RING_WIDTH - 1;
    unsigned used = 0;
    for (unsigned y = 0; y < RING_SIZE; ++y) {
        int dy = (int)y - RING_CENTER;
        unsigned runs = 0;
        bool inside = false;
        for (unsigned x = 0; x < RING_SIZE; ++x) {
            int dx = (int)x - RING_CENTER;
            int squared = dx * dx + dy * dy;
            float coverage = 0;
            if (squared <= outer * outer && squared >= inner * inner) {
                float radius = sqrtf((float)squared);
                coverage = fminf(radius - (RING_RADIUS - RING_WIDTH - 0.5f), RING_RADIUS + 0.5f - radius);
            }
            if (coverage <= 0) {
                inside = false;
                continue;
            }
            if (!inside) {
                if (runs >= 2)
                    goto failed;
                raster->rows[y][runs++] = (RingRun_t){ .offset = used, .x = x };
                inside = true;
            }
            if (used >= RING_PIXEL_CAPACITY)
                goto failed;
            int angle = (int)lroundf(atan2f((float)dy, (float)dx) * (180.0f / 3.14159265f) * RING_ANGLE_UNIT);
            raster->pixels[used++] = (RingPixel_t){ .angle = (unsigned)(angle + RING_TURN) % RING_TURN,
                .coverage = (lv_opa_t)lroundf(fminf(1, coverage) * LV_OPA_COVER) };
            ++raster->rows[y][runs - 1].count;
        }
    }
    return;

failed:
    heap_caps_free(raster);
    raster = NULL;
}

/* Нулевая скорость на краях градиента убирает заметные ступени непрозрачности. */
static unsigned Fade(unsigned position, unsigned length)
{
    unsigned t = LV_MIN(position, length) * 255 / length;
    return t * t * (765 - 2 * t) / (255 * 255);
}

/* Длинный хвост затухает, у головы остаётся короткий мягкий край. */
static lv_opa_t ArcMask(RingPixel_t pixel, unsigned start, unsigned length, unsigned tail, unsigned head)
{
    if (length == RING_TURN)
        return pixel.coverage;
    unsigned along = (pixel.angle + RING_TURN - start) % RING_TURN;
    if (along >= length)
        return 0;
    unsigned fade = LV_OPA_COVER;
    if (tail && along < tail)
        fade = Fade(along, tail);
    if (head && length - along < head)
        fade = LV_MIN(fade, Fade(length - along, head));
    return (lv_opa_t)(pixel.coverage * fade / LV_OPA_COVER);
}

/* Все пиксели дуги смешиваются с фоном ровно один раз. */
static void RingDraw(lv_event_t *event)
{
    if (!ring.opacity || !ring.span)
        return;
    lv_area_t box, clip;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    lv_draw_ctx_t *context = lv_event_get_draw_ctx(event);
    if (!_lv_area_intersect(&clip, context->clip_area, &box))
        return;
    lv_color_t color = Ui_ThemeTone(UI_TONE_ACCENT);
    if (!raster) {
        lv_draw_arc_dsc_t pen;
        lv_draw_arc_dsc_init(&pen);
        pen.color = color;
        pen.width = RING_WIDTH;
        pen.opa = ring.opacity;
        pen.rounded = true;
        lv_point_t center = {box.x1 + RING_CENTER, box.y1 + RING_CENTER};
        if (ring.span == 360)
            lv_draw_arc(context, &pen, &center, RING_RADIUS, 0, 360);
        else
            lv_draw_arc(context, &pen, &center, RING_RADIUS, ring.angle, (ring.angle + ring.span) % 360);
        return;
    }
    unsigned length = ring.span * RING_ANGLE_UNIT, start = ring.angle * RING_ANGLE_UNIT;
    unsigned tail = LV_MIN(RING_TAIL, length * 3 / 5), head = LV_MIN(RING_HEAD, length / 6);
    // При замыкании градиент сужается, полный круг имеет равномерный цвет.
    if (ring.span > 100) {
        tail = tail * (360 - ring.span) / 260;
        head = head * (360 - ring.span) / 260;
    }
    lv_opa_t mask[RING_SIZE]; // Покрытие видимого участка одной строки
    lv_area_t area;
    lv_draw_sw_blend_dsc_t blend = {.blend_area = &area, .mask_area = &area, .mask_buf = mask,
        .mask_res = LV_DRAW_MASK_RES_CHANGED, .color = color, .opa = ring.opacity};
    for (int y = clip.y1; y <= clip.y2; ++y) {
        const RingRun_t *runs = raster->rows[y - box.y1];
        for (unsigned part = 0; part < 2; ++part) {
            const RingRun_t *run = &runs[part];
            if (!run->count)
                continue;
            int first = LV_MAX(box.x1 + run->x, clip.x1);
            int last = LV_MIN(box.x1 + run->x + run->count - 1, clip.x2);
            if (first > last)
                continue;
            const RingPixel_t *pixel = raster->pixels + run->offset + first - box.x1 - run->x;
            bool visible = false;
            for (int x = first; x <= last; ++x, ++pixel) {
                mask[x - first] = ArcMask(*pixel, start, length, tail, head);
                visible |= mask[x - first] != 0;
            }
            if (visible) {
                area = (lv_area_t){first, y, last, y};
                lv_draw_sw_blend(context, &blend);
            }
        }
    }
}

/* Перерисовываются локальные участки прежней и новой дуги. */
static void RingInvalidate(StartupRing_t pose)
{
    if (!pose.opacity || !pose.span)
        return;
    lv_area_t box;
    lv_obj_get_coords(ring_object, &box);
    unsigned angle = pose.angle % 360, remaining = pose.span;
    while (remaining) {
        unsigned part = LV_MIN(remaining, 45 - angle % 45);
        lv_area_t area;
        lv_draw_arc_get_area(box.x1 + RING_CENTER, box.y1 + RING_CENTER, RING_RADIUS,
            angle, angle + part, RING_WIDTH, true, &area);
        lv_obj_invalidate_area(ring_object, &area);
        angle = (angle + part) % 360;
        remaining -= part;
    }
}

lv_obj_t *StartupRing_Create(lv_obj_t *parent)
{
    ring_object = lv_obj_create(parent);
    lv_obj_remove_style_all(ring_object);
    lv_obj_set_size(ring_object, RING_SIZE, RING_SIZE);
    lv_obj_center(ring_object);
    lv_obj_clear_flag(ring_object, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_move_background(ring_object);
    ring = (StartupRing_t){0};
    PrepareRaster();
    lv_obj_add_event_cb(ring_object, RingDraw, LV_EVENT_DRAW_MAIN_END, NULL);
    return ring_object;
}

void StartupRing_Update(StartupRing_t pose)
{
    if (pose.angle == ring.angle && pose.span == ring.span && pose.opacity == ring.opacity)
        return;
    RingInvalidate(ring);
    ring = pose;
    RingInvalidate(ring);
}

void StartupRing_Destroy(void)
{
    lv_obj_del(ring_object);
    ring_object = NULL;
    heap_caps_free(raster);
    raster = NULL;
}
