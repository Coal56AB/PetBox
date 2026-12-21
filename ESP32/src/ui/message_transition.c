#include "message_transition.h"

#include <string.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "display/display_port.h"
#include "media_layout.h"
#ifdef PETBOX_AUDIO_DIAG
#include "diagnostics/performance.h"
#endif

enum {
    TRANSITION_MS = 340, // Длительность перехода, мс
    SCREEN_SIZE = 360,   // Сторона экрана, пиксели
    PROGRESS_MAX = 256,  // Полностью открытая карточка
    BACKGROUND_END = 152 // Конец проявления однотонного фона
};

static lv_obj_t *overlay, *backdrop, *history_image, *details_image, *element_clip, *element_image;
static lv_obj_t *detail, *shared_source, *shared_target; // Штатные объекты за накладкой
static lv_opa_t source_opacity, target_opacity; // Прозрачность штатных элементов до захвата
static MessageWaveform_t moving_wave; // Шкала меняет геометрию во время перехода
static lv_img_dsc_t history_snapshot, details_snapshot, element_snapshot;
static uint8_t *history_pixels, *details_pixels, *element_pixels; // Растры в PSRAM
static lv_area_t origin, destination; // Области общего элемента относительно корня
static lv_area_t history_area, details_area; // Границы обрезанных неподвижных растров
typedef struct {
    uint16_t first, end; // Непустой интервал строки, пиксели
} RowSpan_t;
static lv_point_t text_start; // Начало растра текста в свёрнутом состоянии
static int text_zoom; // Начальный масштаб текста, 256 соответствует 100%
static bool text_transition; // Читается один растр через растущую область
static bool opens; // Итоговая видимость страницы
static bool history_cached; // История нарисована в неподвижном растре
static bool menu_slide; // Меню входит справа, история одновременно уходит влево
static bool direct; // Полосами дисплея владеет прямой вывод
static int frame_progress; // Положение перехода для всех полос одного кадра
static lv_color_t frame_background; // Цвет общего фона кадра
static lv_area_t frame_element, frame_clip, frame_ink, frame_wave; // Геометрия элементов на текущем кадре
static lv_draw_img_dsc_t frame_image; // Масштаб и точка опоры растра общего элемента
typedef struct {
    uint16_t index; // Ближайший отсчёт по оси, UINT16_MAX вне растра
    int8_t step; // Соседний отсчёт, 0 за границей растра
    uint8_t weight; // Вес соседа, 0–254
} ScaleSample_t;
typedef struct {
    RowSpan_t history[SCREEN_SIZE], details[SCREEN_SIZE]; // Строки по абсолютному y
    ScaleSample_t columns[SCREEN_SIZE]; // Отсчёты исходного растра по x текущего кадра
} TransitionScratch_t;
static TransitionScratch_t *scratch; // Геометрия прямого вывода в PSRAM
static bool frame_ink_visible;
static int inverse_zoom; // Обратный масштаб в долях 1/256
static lv_timer_t *transition_timer; // Таймер графической задачи
static int64_t transition_started; // Начало движения после подготовки растров, мкс
static void (*on_complete)(void);

static int Interpolate(int from, int to, int progress)
{
    return from + ((to - from) * progress + (to >= from ? PROGRESS_MAX / 2 : -PROGRESS_MAX / 2)) / PROGRESS_MAX;
}

static int Fade(int progress, int begin, int end)
{
    return LV_CLAMP(0, (progress - begin) * LV_OPA_COVER / (end - begin), LV_OPA_COVER);
}

/* Область чтения или волна перемещается вместе с изменением размеров. */
static lv_area_t BetweenAreas(int progress)
{
    int x = Interpolate(origin.x1, destination.x1, progress);
    int y = Interpolate(origin.y1, destination.y1, progress);
    int width = Interpolate(lv_area_get_width(&origin), lv_area_get_width(&destination), progress);
    int height = Interpolate(lv_area_get_height(&origin), lv_area_get_height(&destination), progress);
    return (lv_area_t){x, y, x + width - 1, y + height - 1};
}

/* Сосед и вес соответствуют сглаживанию масштабируемого RGB565A8 в LVGL. */
static ScaleSample_t ScaleSample(int coord, int pivot, int length)
{
    int fixed = (coord - pivot) * inverse_zoom + pivot * 256 + 128;
    int base = fixed >> 8;
    if (base < 0 || base >= length)
        return (ScaleSample_t){.index = UINT16_MAX};
    int fraction = fixed & 255;
    int step = fraction < 128 ? -1 : 1;
    int weight = fraction < 128 ? (127 - fraction) * 2 : (fraction - 128) * 2;
    if (base + step < 0 || base + step >= length)
        step = 0;
    return (ScaleSample_t){base, step, weight};
}

/* Геометрия одинакова у прямого и штатного вывода, текст остаётся одним растром. */
static void ElementGeometry(int progress)
{
    int width = element_snapshot.header.w, height = element_snapshot.header.h;
    int x, y, start;
    if (text_transition) {
        frame_clip = BetweenAreas(progress);
        x = Interpolate(text_start.x, destination.x1, progress);
        y = Interpolate(text_start.y, destination.y1, progress);
        start = text_zoom;
    } else {
        frame_clip = (lv_area_t){0, 0, SCREEN_SIZE - 1, SCREEN_SIZE - 1};
        x = Interpolate((origin.x1 + origin.x2 + 1) / 2,
            (destination.x1 + destination.x2 + 1) / 2, progress) - width / 2;
        y = Interpolate((origin.y1 + origin.y2 + 1) / 2,
            (destination.y1 + destination.y2 + 1) / 2, progress) - height / 2;
        start = LV_MIN(lv_area_get_width(&origin) * LV_IMG_ZOOM_NONE / width,
            lv_area_get_height(&origin) * LV_IMG_ZOOM_NONE / height);
    }
    frame_element = (lv_area_t){x, y, x + width - 1, y + height - 1};
    frame_image.zoom = LV_MAX(1, Interpolate(start, LV_IMG_ZOOM_NONE, progress));
    _lv_img_buf_get_transformed_area(&frame_ink, width, height, 0, frame_image.zoom, &frame_image.pivot);
    lv_area_move(&frame_ink, x, y);
    if (direct) {
        const lv_area_t screen = {0, 0, SCREEN_SIZE - 1, SCREEN_SIZE - 1};
        frame_ink_visible = _lv_area_intersect(&frame_ink, &frame_ink, &frame_clip) &&
            _lv_area_intersect(&frame_ink, &frame_ink, &screen);
        inverse_zoom = 65536 / frame_image.zoom;
        if (frame_ink_visible) {
            for (int column = frame_ink.x1; column <= frame_ink.x2; ++column)
                scratch->columns[column] = ScaleSample(column - x, frame_image.pivot.x, width);
        }
    }
}

static lv_color_t PixelColor(const uint8_t *pixel)
{
    return (lv_color_t){.full = (uint16_t)(pixel[0] | ((uint16_t)pixel[1] << 8))};
}

/* Масштаб без поворота использует общие отсчёты по x и одну строку по y.
 * Прозрачные участки пропускаются до смешивания цвета и не требуют промежуточного растра. */
static void DrawElement(int y, unsigned rows, lv_color_t *pixels)
{
    if (!element_pixels || !frame_ink_visible)
        return;
    int width = element_snapshot.header.w, height = element_snapshot.header.h;
    int first = LV_MAX(y, frame_ink.y1);
    int end = LV_MIN(y + (int)rows, frame_ink.y2 + 1);
    bool scaled = frame_image.zoom != LV_IMG_ZOOM_NONE;
    for (int line = first; line < end; ++line) {
        ScaleSample_t sample = ScaleSample(line - frame_element.y1, frame_image.pivot.y, height);
        if (sample.index == UINT16_MAX)
            continue;
        const uint8_t *row = element_pixels + (unsigned)sample.index * width * 3u;
        const uint8_t *neighbor = row + sample.step * width * 3;
        lv_color_t *dest = pixels + (line - y) * SCREEN_SIZE;
        for (int x = frame_ink.x1; x <= frame_ink.x2; ++x) {
            ScaleSample_t column = scratch->columns[x];
            if (column.index == UINT16_MAX)
                continue;
            unsigned offset = column.index * 3u;
            const uint8_t *base = row + offset;
            unsigned alpha = base[2];
            lv_color_t color;
            if (scaled && column.step && sample.step) {
                const uint8_t *horizontal = base + column.step * 3;
                const uint8_t *vertical = neighbor + offset;
                unsigned h = horizontal[2], v = vertical[2];
                if (!(alpha | h | v))
                    continue;
                h = h == alpha ? alpha : (h * column.weight + alpha * (256u - column.weight)) >> 8;
                v = v == alpha ? alpha : (v * sample.weight + alpha * (256u - sample.weight)) >> 8;
                alpha = (h + v) >> 1;
                if (!alpha)
                    continue;
                color = PixelColor(base);
                lv_color_t hc = PixelColor(horizontal), vc = PixelColor(vertical);
                if (color.full != hc.full || color.full != vc.full) {
                    hc = lv_color_mix(hc, color, column.weight);
                    vc = lv_color_mix(vc, color, sample.weight);
                    color = lv_color_mix(hc, vc, LV_OPA_50);
                }
            } else {
                if (scaled)
                    alpha = (alpha * (255u - (column.step ? sample.weight : column.weight))) >> 8;
                if (!alpha)
                    continue;
                color = PixelColor(base);
            }
            dest[x] = alpha >= LV_OPA_MAX ? color : lv_color_mix(color, dest[x], alpha);
        }
    }
}

/* Фон уже собран в RGB565. За пределами его содержимого достаточно одной заливки. */
static void DrawBackdrop(int y, unsigned rows, lv_color_t *pixels)
{
    if (menu_slide) {
        unsigned offset = Interpolate(0, SCREEN_SIZE, frame_progress);
        unsigned left = SCREEN_SIZE - offset;
        for (unsigned row = 0; row < rows; ++row) {
            unsigned index = (y + row) * SCREEN_SIZE;
            lv_color_t *dest = pixels + row * SCREEN_SIZE;
            if (left)
                memcpy(dest, (lv_color_t *)history_pixels + index + offset, left * sizeof(*dest));
            if (offset)
                memcpy(dest + left, (lv_color_t *)details_pixels + index, offset * sizeof(*dest));
        }
        return;
    }

    lv_color_fill(pixels, frame_background, rows * SCREEN_SIZE);
    bool history = frame_progress < BACKGROUND_END;
    const lv_color_t *source = (const lv_color_t *)(history ? history_pixels : details_pixels);
    if (!source) {
        DrawElement(y, rows, pixels);
        return;
    }
    const lv_area_t *bounds = history ? &history_area : &details_area;
    const RowSpan_t *spans = history ? scratch->history : scratch->details;
    lv_opa_t opacity = history ? LV_OPA_COVER - Fade(frame_progress, 0, BACKGROUND_END) :
        Fade(frame_progress, BACKGROUND_END, PROGRESS_MAX);
    int width = lv_area_get_width(bounds);
    int first = LV_MAX(y, bounds->y1);
    int end = LV_MIN(y + (int)rows, bounds->y2 + 1);
    for (int line = first; opacity && line < end; ++line) {
        RowSpan_t span = spans[line];
        if (span.first >= span.end)
            continue;
        lv_color_t *dest = pixels + (line - y) * SCREEN_SIZE + span.first;
        const lv_color_t *src = source + (line - bounds->y1) * width + span.first - bounds->x1;
        unsigned count = span.end - span.first;
        if (opacity == LV_OPA_COVER) {
            memcpy(dest, src, count * sizeof(*dest));
        } else {
            for (unsigned x = 0; x < count; ++x) {
                if (src[x].full != frame_background.full)
                    dest[x] = lv_color_mix(src[x], frame_background, opacity);
            }
        }
    }
    DrawElement(y, rows, pixels);
}

/* Полоса получает только движущийся элемент с прежней интерполяцией и обрезкой. */
static void DrawForeground(lv_draw_ctx_t *context, const lv_area_t *stripe)
{
    if (!lv_obj_has_flag(moving_wave.object, LV_OBJ_FLAG_HIDDEN))
        MessageWaveform_Draw(&moving_wave, context, &frame_wave);
    (void)stripe;
}

static void Animate(int progress)
{
    if (!menu_slide) {
        if (element_pixels)
            ElementGeometry(progress);
        if (!lv_obj_has_flag(moving_wave.object, LV_OBJ_FLAG_HIDDEN))
            frame_wave = BetweenAreas(progress);
    }
    if (direct) {
        frame_progress = progress;
        if (Display_DirectFrame(DrawBackdrop, lv_obj_has_flag(moving_wave.object, LV_OBJ_FLAG_HIDDEN) ? NULL : DrawForeground))
            return;
        direct = false;
    }
    if (menu_slide) {
        int offset = Interpolate(0, SCREEN_SIZE, progress);
        if (history_cached)
            lv_obj_set_x(history_image, -offset);
        lv_obj_set_x(details_image, SCREEN_SIZE - offset);
        return;
    }
    lv_opa_t background_opacity = Fade(progress, 0, BACKGROUND_END);
    if (history_cached) {
        lv_opa_t opacity = LV_OPA_COVER - background_opacity;
        if (history_pixels && lv_obj_get_style_img_opa(history_image, 0) != opacity)
            lv_obj_set_style_img_opa(history_image, opacity, 0);
    } else if (lv_obj_get_style_bg_opa(backdrop, 0) != background_opacity) {
        lv_obj_set_style_bg_opa(backdrop, background_opacity, 0);
    }
    lv_opa_t detail_opacity = Fade(progress, BACKGROUND_END, PROGRESS_MAX);
    if (details_pixels && lv_obj_get_style_img_opa(details_image, 0) != detail_opacity)
        lv_obj_set_style_img_opa(details_image, detail_opacity, 0);

    if (!lv_obj_has_flag(moving_wave.object, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_set_pos(moving_wave.object, frame_wave.x1, frame_wave.y1);
        lv_obj_set_size(moving_wave.object, lv_area_get_width(&frame_wave), lv_area_get_height(&frame_wave));
    }
    if (element_pixels) {
        lv_obj_set_pos(element_clip, frame_clip.x1, frame_clip.y1);
        lv_obj_set_size(element_clip, lv_area_get_width(&frame_clip), lv_area_get_height(&frame_clip));
        lv_img_set_zoom(element_image, frame_image.zoom);
        lv_obj_set_pos(element_image, frame_element.x1 - frame_clip.x1, frame_element.y1 - frame_clip.y1);
    }
}

/* Снимки относятся к отдельному элементу либо к статичным деталям. */
static bool Capture(lv_obj_t *object, lv_img_cf_t format, lv_img_dsc_t *snapshot, uint8_t **pixels)
{
    uint32_t size = lv_snapshot_buf_size_needed(object, format);
    if (!size)
        return false;
    *pixels = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!*pixels)
        return false;
    if (lv_snapshot_take_to_buf(object, format, snapshot, *pixels, size) != LV_RES_OK) {
        heap_caps_free(*pixels);
        *pixels = NULL;
        return false;
    }
    snapshot->data_size = size;
    return true;
}

static void Release(lv_obj_t *image, lv_img_dsc_t *snapshot, uint8_t **pixels)
{
    // У освобождённого источника LVGL рисует служебную надпись No data.
    lv_obj_add_flag(image, LV_OBJ_FLAG_HIDDEN);
    if (!*pixels)
        return;
    lv_img_set_src(image, NULL);
    lv_img_cache_invalidate_src(snapshot);
    heap_caps_free(*pixels);
    *pixels = NULL;
}

static void SetImage(lv_obj_t *image, lv_img_dsc_t *snapshot)
{
    lv_img_set_src(image, snapshot);
    lv_obj_set_size(image, snapshot->header.w, snapshot->header.h);
    lv_obj_clear_flag(image, LV_OBJ_FLAG_HIDDEN);
}

/* За пределами содержимого непрозрачный фон совпадает с растром.
 * При смене прозрачности обновляется только ограниченная область. */
static void CropContent(lv_obj_t *image, lv_img_dsc_t *snapshot, uint8_t **pixels,
    lv_area_t *bounds, RowSpan_t spans[SCREEN_SIZE])
{
    unsigned width = snapshot->header.w, height = snapshot->header.h;
    lv_color_t *bitmap = (lv_color_t *)*pixels;
    lv_color_t background = MediaTone(MEDIA_BACKGROUND);
    unsigned left = width, top = height, right = 0, bottom = 0;
    for (unsigned y = 0; y < height; ++y) {
        RowSpan_t span = {width, 0};
        for (unsigned x = 0; x < width; ++x) {
            if (bitmap[y * width + x].full == background.full)
                continue;
            span.first = LV_MIN(span.first, x);
            span.end = x + 1;
        }
        if (spans)
            spans[y] = span;
        if (span.first >= span.end)
            continue;
        left = LV_MIN(left, span.first);
        right = LV_MAX(right, span.end - 1);
        top = LV_MIN(top, y);
        bottom = y;
    }
    if (left == width) {
        Release(image, snapshot, pixels);
        return;
    }
    unsigned cropped_width = right - left + 1, cropped_height = bottom - top + 1;
    for (unsigned y = 0; y < cropped_height; ++y)
        memmove(bitmap + y * cropped_width, bitmap + (y + top) * width + left,
            cropped_width * sizeof(*bitmap));
    snapshot->header.w = cropped_width;
    snapshot->header.h = cropped_height;
    snapshot->data_size = cropped_width * cropped_height * sizeof(*bitmap);
    *bounds = (lv_area_t){left, top, right, bottom};
    SetImage(image, snapshot);
    lv_obj_set_pos(image, left, top);
}

static void Finish(void)
{
    lv_timer_pause(transition_timer);
    lv_obj_add_flag(overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(moving_wave.object, LV_OBJ_FLAG_HIDDEN);
    if (shared_source)
        lv_obj_set_style_opa_layered(shared_source, source_opacity, 0);
    if (shared_target)
        lv_obj_set_style_opa_layered(shared_target, target_opacity, 0);
    if (opens)
        lv_obj_clear_flag(detail, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(detail, LV_OBJ_FLAG_HIDDEN);
    if (direct) {
        Display_DirectEnd();
        direct = false;
    }
#ifdef PETBOX_AUDIO_DIAG
    Performance_ProbeMotion(false);
#endif
    Release(element_image, &element_snapshot, &element_pixels);
    Release(history_image, &history_snapshot, &history_pixels);
    Release(details_image, &details_snapshot, &details_pixels);
    detail = shared_source = shared_target = NULL;
}

static void TransitionTick(lv_timer_t *timer)
{
    (void)timer;
    // Подготовка снимков может занимать заметное время, отсчёт начинается после неё.
    int elapsed = LV_MIN(TRANSITION_MS, (esp_timer_get_time() - transition_started) / 1000);
    lv_anim_t motion = {.start_value = opens ? 0 : PROGRESS_MAX, .end_value = opens ? PROGRESS_MAX : 0,
        .time = TRANSITION_MS, .act_time = elapsed};
    Animate(lv_anim_path_ease_in_out(&motion));
    if (elapsed < TRANSITION_MS)
        return;
    void (*callback)(void) = on_complete;
    Finish();
    on_complete = NULL;
    if (callback)
        callback();
}

static lv_obj_t *Picture(lv_obj_t *parent)
{
    lv_obj_t *image = lv_img_create(parent);
    lv_obj_remove_style_all(image);
    lv_obj_clear_flag(image, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(image, LV_OBJ_FLAG_HIDDEN);
    return image;
}

void MessageTransition_Build(lv_obj_t *parent)
{
    if (!scratch)
        scratch = heap_caps_malloc(sizeof(*scratch), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!transition_timer) {
        transition_timer = lv_timer_create(TransitionTick, LV_DISP_DEF_REFR_PERIOD, NULL);
        if (transition_timer)
            lv_timer_pause(transition_timer);
    }
    overlay = lv_obj_create(parent);
    lv_obj_remove_style_all(overlay);
    lv_obj_set_pos(overlay, 0, 0);
    lv_obj_set_size(overlay, SCREEN_SIZE, SCREEN_SIZE);
    lv_obj_clear_flag(overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(overlay, LV_OBJ_FLAG_HIDDEN | LV_OBJ_FLAG_CLICKABLE);
    backdrop = overlay;
    MediaColor(backdrop, MEDIA_BACKGROUND);
    history_image = Picture(overlay);
    details_image = Picture(overlay);
    element_clip = lv_obj_create(overlay);
    lv_obj_remove_style_all(element_clip);
    lv_obj_clear_flag(element_clip, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(element_clip, 0, 0);
    lv_obj_set_size(element_clip, SCREEN_SIZE, SCREEN_SIZE);
    element_image = Picture(element_clip);
    MessageWaveform_Build(&moving_wave, overlay, 0, 0, 1, 1);
    lv_obj_add_flag(moving_wave.object, LV_OBJ_FLAG_HIDDEN);
}

/* Полноэкранный статичный слой сохраняет исходные позиции всех деталей. */
static bool CaptureDetails(lv_obj_t *page, bool crop)
{
    lv_obj_add_flag(details_image, LV_OBJ_FLAG_HIDDEN);
    if (Capture(page, LV_IMG_CF_TRUE_COLOR, &details_snapshot, &details_pixels) &&
            details_snapshot.header.w == SCREEN_SIZE && details_snapshot.header.h == SCREEN_SIZE) {
        if (crop) {
            CropContent(details_image, &details_snapshot, &details_pixels, &details_area, scratch ? scratch->details : NULL);
        } else {
            SetImage(details_image, &details_snapshot);
            lv_obj_set_pos(details_image, 0, 0);
        }
        return true;
    }
    Release(details_image, &details_snapshot, &details_pixels);
    return false;
}

static void StartAnimation(lv_obj_t *page, bool opening, void (*completed)(void))
{
    detail = page;
    opens = opening;
    on_complete = completed;
    lv_obj_add_flag(detail, LV_OBJ_FLAG_HIDDEN);
    // Один растр истории исключает повторную раскладку и отрисовку текста во время затухания.
    lv_obj_add_flag(history_image, LV_OBJ_FLAG_HIDDEN);
    history_cached = Capture(lv_obj_get_parent(overlay), LV_IMG_CF_TRUE_COLOR, &history_snapshot, &history_pixels) &&
        history_snapshot.header.w == SCREEN_SIZE && history_snapshot.header.h == SCREEN_SIZE;
    if (history_cached) {
        if (menu_slide) {
            SetImage(history_image, &history_snapshot);
            lv_obj_set_pos(history_image, 0, 0);
            lv_obj_set_style_img_opa(history_image, LV_OPA_COVER, 0);
        } else {
            CropContent(history_image, &history_snapshot, &history_pixels, &history_area, scratch ? scratch->history : NULL);
        }
        lv_obj_set_style_bg_opa(backdrop, LV_OPA_COVER, 0);
    } else {
        Release(history_image, &history_snapshot, &history_pixels);
        if (menu_slide)
            lv_obj_set_style_bg_opa(backdrop, LV_OPA_TRANSP, 0);
    }
    if (menu_slide)
        lv_obj_set_style_img_opa(details_image, LV_OPA_COVER, 0);
    lv_obj_move_foreground(overlay);
    lv_obj_clear_flag(overlay, LV_OBJ_FLAG_HIDDEN);
    frame_background = MediaTone(MEDIA_BACKGROUND);
    direct = scratch && history_cached && (!menu_slide || (history_pixels && details_pixels)) && Display_DirectBegin();

#ifdef PETBOX_AUDIO_DIAG
    Performance_ProbeMotion(true);
#endif
    transition_started = esp_timer_get_time();
    Animate(opening ? 0 : PROGRESS_MAX);
    lv_timer_reset(transition_timer);
    lv_timer_resume(transition_timer);
}

bool MessageTransition_Start(const lv_area_t *row_rect, const lv_area_t *element_rect,
    lv_obj_t *source_element, lv_obj_t *detail_page, lv_obj_t *detail_element,
    const MessageWaveform_t *waveform, lv_obj_t *text_body, bool opening, void (*completed)(void))
{
    if (!overlay || !transition_timer || !row_rect || !element_rect || !source_element || !detail_page || !detail_element || detail)
        return false;
    lv_obj_update_layout(detail_page);
    lv_area_t root;
    lv_obj_get_coords(lv_obj_get_parent(overlay), &root);
    if (!_lv_area_intersect(&origin, row_rect, element_rect) || !_lv_area_intersect(&origin, &origin, &root))
        return false;
    lv_area_move(&origin, -root.x1, -root.y1);
    lv_obj_get_coords(detail_element, &destination);
    lv_area_move(&destination, -root.x1, -root.y1);
    lv_obj_add_flag(element_image, LV_OBJ_FLAG_HIDDEN);
    text_transition = text_body != NULL;

    if (!waveform) {
        // В текстовой странице движется надпись, фон относится к неподвижным деталям.
        lv_opa_t target_bg = lv_obj_get_style_bg_opa(detail_element, 0);
        if (text_transition)
            lv_obj_set_style_bg_opa(detail_element, LV_OPA_TRANSP, 0);
        bool captured = Capture(detail_element, LV_IMG_CF_TRUE_COLOR_ALPHA, &element_snapshot, &element_pixels);
        if (text_transition)
            lv_obj_set_style_bg_opa(detail_element, target_bg, 0);
        if (!captured)
            return false;
        int ext_x = (element_snapshot.header.w - lv_area_get_width(&destination)) / 2;
        int ext_y = (element_snapshot.header.h - lv_area_get_height(&destination)) / 2;
        lv_area_increase(&destination, ext_x, ext_y);
        SetImage(element_image, &element_snapshot);
        lv_obj_set_style_img_opa(element_image, LV_OPA_COVER, 0);
        lv_draw_img_dsc_init(&frame_image);
        if (text_transition) {
            const lv_font_t *source_font = lv_obj_get_style_text_font(source_element, 0);
            const lv_font_t *target_font = lv_obj_get_style_text_font(text_body, 0);
            text_zoom = LV_IMG_ZOOM_NONE * source_font->line_height / target_font->line_height;
            text_start.x = element_rect->x1 - root.x1;
            text_start.y = element_rect->y1 - root.y1;
            // У длинного текста растр включает видимую область прокрутки с её отступом.
            lv_area_t body;
            lv_obj_get_coords(text_body, &body);
            text_start.x -= LV_MAX(0, body.x1 - root.x1 - destination.x1) * text_zoom / LV_IMG_ZOOM_NONE;
            text_start.y -= LV_MAX(0, body.y1 - root.y1 - destination.y1) * text_zoom / LV_IMG_ZOOM_NONE;
            lv_img_set_pivot(element_image, 0, 0);
        } else {
            lv_obj_set_pos(element_clip, 0, 0);
            lv_obj_set_size(element_clip, SCREEN_SIZE, SCREEN_SIZE);
            lv_img_set_pivot(element_image, element_snapshot.header.w / 2, element_snapshot.header.h / 2);
            frame_image.pivot = (lv_point_t){element_snapshot.header.w / 2, element_snapshot.header.h / 2};
        }
    }

    // Скрытие целого слоя сохраняет геометрию строк и не сдвигает прокрутку.
    target_opacity = lv_obj_get_style_opa_layered(detail_element, 0);
    lv_obj_set_style_opa_layered(detail_element, LV_OPA_TRANSP, 0);
    if (!CaptureDetails(detail_page, true)) {
        Release(element_image, &element_snapshot, &element_pixels);
        lv_obj_set_style_opa_layered(detail_element, target_opacity, 0);
        return false;
    }
    shared_source = source_element;
    shared_target = detail_element;
    source_opacity = lv_obj_get_style_opa_layered(source_element, 0);
    lv_obj_set_style_opa_layered(source_element, LV_OPA_TRANSP, 0);
    if (waveform) {
        MessageWaveform_Set(&moving_wave, waveform->peaks, waveform->ready, waveform->progress);
        lv_obj_clear_flag(moving_wave.object, LV_OBJ_FLAG_HIDDEN);
    }
    menu_slide = false;
    StartAnimation(detail_page, opening, completed);
    return true;
}

bool MessageTransition_Menu(lv_obj_t *menu, bool opening, void (*completed)(void))
{
    if (!overlay || !transition_timer || !menu || detail || !CaptureDetails(menu, false))
        return false;
    menu_slide = true;
    StartAnimation(menu, opening, completed);
    return true;
}

void MessageTransition_Cancel(void)
{
    if (!detail)
        return;
    on_complete = NULL;
    Finish();
}
