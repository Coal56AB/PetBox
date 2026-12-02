#include "palette_picker.h"

enum {
    LEFT = 84, RIGHT = 276, HUE_TOP = 193, HUE_BOTTOM = 208, FIELD_TOP = 221, FIELD_BOTTOM = 283,
    MARK_RADIUS = 7 // Положение и радиус в пикселях
};
enum { HUE_SECTOR = 256, HUE_MAX = 6 * HUE_SECTOR, LEVEL_MAX = 255, FIELD_COLUMNS = 48 };

static lv_obj_t *picker;
static int hue;        // Оттенок в HUE_MAX долях полного круга
static int saturation; // Насыщенность, 0-255
static int value;      // Яркость, 0-255
static uint32_t color; // Рабочий цвет RGB888

/* Начальные углы шести секторов в порядке оттенков. */
static const uint32_t hue_stops[] = {
    0xff0000, 0xffff00, 0x00ff00, 0x00ffff, 0x0000ff, 0xff00ff, 0xff0000
};

/* Целочисленная шкала совмещает края поля с крайними значениями HSV. */
static int Scale(int fraction, int from, int to)
{
    return (fraction * to + from / 2) / from;
}

/* Цвет задают полный канал, минимальный канал и канал перехода в секторе. */
static uint32_t Rgb(int h, int s, int v)
{
    h %= HUE_MAX;
    int chroma = Scale(s, LEVEL_MAX, v);
    int low = v - chroma;
    int rise = Scale(h % HUE_SECTOR, HUE_SECTOR, chroma);
    int up = low + rise, down = v - rise;
    switch (h / HUE_SECTOR) {
    case 0: return (uint32_t)(v << 16 | up << 8 | low);
    case 1: return (uint32_t)(down << 16 | v << 8 | low);
    case 2: return (uint32_t)(low << 16 | v << 8 | up);
    case 3: return (uint32_t)(low << 16 | down << 8 | v);
    case 4: return (uint32_t)(up << 16 | low << 8 | v);
    default: return (uint32_t)(v << 16 | low << 8 | down);
    }
}

/* Загрузка роли сохраняет исходные байты, включая значения между пикселями шкалы. */
void PalettePicker_Color(uint32_t rgb)
{
    color = rgb & 0xffffffu;
    int red = (color >> 16) & 255, green = (color >> 8) & 255, blue = color & 255;
    value = LV_MAX(red, LV_MAX(green, blue));
    int min = LV_MIN(red, LV_MIN(green, blue));
    int chroma = value - min;
    saturation = value ? Scale(chroma, value, LEVEL_MAX) : 0;
    hue = 0;
    if (chroma) {
        if (value == red)
            hue = HUE_SECTOR * (green - blue) / chroma;
        else if (value == green)
            hue = HUE_SECTOR * 2 + HUE_SECTOR * (blue - red) / chroma;
        else
            hue = HUE_SECTOR * 4 + HUE_SECTOR * (red - green) / chroma;
        hue = (hue + HUE_MAX) % HUE_MAX;
    }
    if (picker)
        lv_obj_invalidate(picker);
}

static int HueX(void)
{
    return LEFT + Scale(hue, HUE_MAX, RIGHT - LEFT);
}

static int FieldX(void)
{
    return LEFT + Scale(saturation, LEVEL_MAX, RIGHT - LEFT);
}

static int FieldY(void)
{
    return FIELD_BOTTOM - Scale(value, LEVEL_MAX, FIELD_BOTTOM - FIELD_TOP);
}

/* Области касания и отрисовки используют координаты круглого экрана. */
static lv_area_t At(lv_area_t area, const lv_area_t *bounds)
{
    int x = bounds->x1 - LEFT + MARK_RADIUS;
    int y = bounds->y1 - HUE_TOP + MARK_RADIUS;
    return (lv_area_t){area.x1 + x, area.y1 + y, area.x2 + x, area.y2 + y};
}

static lv_area_t MarkerArea(int x, int y)
{
    return (lv_area_t){x - MARK_RADIUS, y - MARK_RADIUS, x + MARK_RADIUS, y + MARK_RADIUS};
}

/* При смене насыщенности или яркости обновляются только обе позиции отметки. */
static void Invalidate(lv_area_t area)
{
    lv_area_t bounds;
    lv_obj_get_coords(picker, &bounds);
    area = At(area, &bounds);
    lv_obj_invalidate_area(picker, &area);
}

bool PalettePicker_Drag(int origin_x, int origin_y, int x, int y, uint32_t *rgb)
{
    if (!picker || !rgb || origin_x < LEFT || origin_x > RIGHT)
        return false;
    int px = LV_CLAMP(LEFT, x, RIGHT);
    if (origin_y >= HUE_TOP && origin_y <= HUE_BOTTOM) {
        int previous = HueX();
        int next = Scale(px - LEFT, RIGHT - LEFT, HUE_MAX);
        if (px != previous && hue != next) {
            hue = next;
            if (saturation && value)
                color = Rgb(hue, saturation, value);
            int y_mid = (HUE_TOP + HUE_BOTTOM) / 2;
            Invalidate(MarkerArea(previous, y_mid));
            Invalidate(MarkerArea(px, y_mid));
            Invalidate((lv_area_t){LEFT - MARK_RADIUS, FIELD_TOP - MARK_RADIUS,
                RIGHT + MARK_RADIUS, FIELD_BOTTOM + MARK_RADIUS});
        }
    } else if (origin_y >= FIELD_TOP && origin_y <= FIELD_BOTTOM) {
        int py = LV_CLAMP(FIELD_TOP, y, FIELD_BOTTOM);
        int previous_x = FieldX(), previous_y = FieldY();
        int next_s = px == previous_x && px > LEFT && px < RIGHT ? saturation :
            Scale(px - LEFT, RIGHT - LEFT, LEVEL_MAX);
        int next_v = py == previous_y && py > FIELD_TOP && py < FIELD_BOTTOM ? value :
            Scale(FIELD_BOTTOM - py, FIELD_BOTTOM - FIELD_TOP, LEVEL_MAX);
        if (saturation != next_s || value != next_v) {
            saturation = next_s;
            value = next_v;
            color = Rgb(hue, saturation, value);
            Invalidate(MarkerArea(previous_x, previous_y));
            Invalidate(MarkerArea(px, py));
        }
    } else {
        return false;
    }
    *rgb = color;
    return true;
}

/* Градиент на полосе и в колонках передает насыщенные и нейтральные края без подписей. */
static void Gradient(lv_draw_ctx_t *ctx, lv_area_t area, lv_grad_dir_t dir, uint32_t first, uint32_t last)
{
    lv_area_t clip;
    if (!_lv_area_intersect(&clip, &area, ctx->clip_area))
        return;
    lv_draw_rect_dsc_t rectangle;
    lv_draw_rect_dsc_init(&rectangle);
    rectangle.bg_color = lv_color_hex(first);
    rectangle.bg_grad.dir = dir;
    rectangle.bg_grad.stops_count = 2;
    rectangle.bg_grad.stops[0].color = rectangle.bg_color;
    rectangle.bg_grad.stops[0].frac = 0;
    rectangle.bg_grad.stops[1].color = lv_color_hex(last);
    rectangle.bg_grad.stops[1].frac = 255;
    lv_draw_rect(ctx, &rectangle, &area);
}

/* Две контрастные окружности оставляют выбранный цвет видимым в центре. */
static void Marker(lv_draw_ctx_t *ctx, lv_area_t area)
{
    lv_draw_rect_dsc_t ring;
    lv_draw_rect_dsc_init(&ring);
    ring.radius = LV_RADIUS_CIRCLE;
    ring.bg_opa = LV_OPA_TRANSP;
    ring.border_width = 3;
    ring.border_color = lv_color_black();
    lv_draw_rect(ctx, &ring, &area);
    area.x1 += 2;
    area.y1 += 2;
    area.x2 -= 2;
    area.y2 -= 2;
    ring.border_width = 2;
    ring.border_color = lv_color_white();
    lv_draw_rect(ctx, &ring, &area);
}

static void Draw(lv_event_t *event)
{
    lv_area_t bounds;
    lv_obj_get_coords(lv_event_get_target(event), &bounds);
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(event);
    for (unsigned sector = 0; sector < 6; ++sector) {
        int left = LEFT + (RIGHT - LEFT + 1) * (int)sector / 6;
        int right = LEFT + (RIGHT - LEFT + 1) * (int)(sector + 1) / 6 - 1;
        Gradient(ctx, At((lv_area_t){left, HUE_TOP, right, HUE_BOTTOM}, &bounds),
            LV_GRAD_DIR_HOR, hue_stops[sector], hue_stops[sector + 1]);
    }
    for (int column = 0; column < FIELD_COLUMNS; ++column) {
        int left = LEFT + (RIGHT - LEFT + 1) * column / FIELD_COLUMNS;
        int right = LEFT + (RIGHT - LEFT + 1) * (column + 1) / FIELD_COLUMNS - 1;
        int level = Scale(column, FIELD_COLUMNS - 1, LEVEL_MAX);
        Gradient(ctx, At((lv_area_t){left, FIELD_TOP, right, FIELD_BOTTOM}, &bounds),
            LV_GRAD_DIR_VER, Rgb(hue, level, LEVEL_MAX), 0);
    }
    Marker(ctx, At(MarkerArea(HueX(), (HUE_TOP + HUE_BOTTOM) / 2), &bounds));
    Marker(ctx, At(MarkerArea(FieldX(), FieldY()), &bounds));
}

void PalettePicker_Build(lv_obj_t *root)
{
    picker = lv_obj_create(root);
    lv_obj_remove_style_all(picker);
    lv_obj_set_pos(picker, LEFT - MARK_RADIUS, HUE_TOP - MARK_RADIUS);
    lv_obj_set_size(picker, RIGHT - LEFT + 2 * MARK_RADIUS + 1, FIELD_BOTTOM - HUE_TOP + 2 * MARK_RADIUS + 1);
    lv_obj_clear_flag(picker, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(picker, Draw, LV_EVENT_DRAW_MAIN_END, NULL);
}
