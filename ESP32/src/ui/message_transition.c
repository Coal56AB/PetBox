#include "message_transition.h"

#include <string.h>
#include "esp_heap_caps.h"
#include "media_layout.h"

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
static lv_point_t text_start; // Начало растра текста в свёрнутом состоянии
static int text_zoom; // Начальный масштаб текста, 256 соответствует 100%
static bool text_transition; // Читается один растр через растущую область
static bool opens; // Итоговая видимость страницы
static bool history_cached; // История нарисована в неподвижном растре
static bool menu_slide; // Меню входит справа, история одновременно уходит влево
static void (*on_complete)(void);

static int Interpolate(int from, int to, int progress)
{
    return from + ((to - from) * progress + (to >= from ? PROGRESS_MAX / 2 : -PROGRESS_MAX / 2)) / PROGRESS_MAX;
}

static int Fade(int progress, int begin, int end)
{
    return LV_CLAMP(0, (progress - begin) * LV_OPA_COVER / (end - begin), LV_OPA_COVER);
}

/* Изображение движется от центра карточки к центру общего элемента и равномерно растёт. */
static void PlaceElement(lv_obj_t *image, const lv_img_dsc_t *snapshot, int progress)
{
    int center_x = Interpolate((origin.x1 + origin.x2 + 1) / 2,
        (destination.x1 + destination.x2 + 1) / 2, progress);
    int center_y = Interpolate((origin.y1 + origin.y2 + 1) / 2,
        (destination.y1 + destination.y2 + 1) / 2, progress);
    int width = snapshot->header.w;
    int height = snapshot->header.h;
    int start = LV_MIN(lv_area_get_width(&origin) * LV_IMG_ZOOM_NONE / width,
        lv_area_get_height(&origin) * LV_IMG_ZOOM_NONE / height);
    lv_img_set_zoom(image, LV_MAX(1, Interpolate(start, LV_IMG_ZOOM_NONE, progress)));
    lv_obj_set_pos(image, center_x - width / 2, center_y - height / 2);
}

/* Один и тот же текст растёт, а область чтения постепенно открывает следующие строки. */
static void PlaceText(int progress)
{
    int x = Interpolate(origin.x1, destination.x1, progress);
    int y = Interpolate(origin.y1, destination.y1, progress);
    lv_obj_set_pos(element_clip, x, y);
    lv_obj_set_size(element_clip,
        Interpolate(lv_area_get_width(&origin), lv_area_get_width(&destination), progress),
        Interpolate(lv_area_get_height(&origin), lv_area_get_height(&destination), progress));
    lv_img_set_zoom(element_image, LV_MAX(1, Interpolate(text_zoom, LV_IMG_ZOOM_NONE, progress)));
    lv_obj_set_pos(element_image, Interpolate(text_start.x, destination.x1, progress) - x,
        Interpolate(text_start.y, destination.y1, progress) - y);
}

static void Animate(void *object, int32_t progress)
{
    (void)object;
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
        lv_obj_set_pos(moving_wave.object, Interpolate(origin.x1, destination.x1, progress),
            Interpolate(origin.y1, destination.y1, progress));
        lv_obj_set_size(moving_wave.object,
            Interpolate(lv_area_get_width(&origin), lv_area_get_width(&destination), progress),
            Interpolate(lv_area_get_height(&origin), lv_area_get_height(&destination), progress));
    }
    if (element_pixels) {
        if (text_transition)
            PlaceText(progress);
        else
            PlaceElement(element_image, &element_snapshot, progress);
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
static void CropContent(lv_obj_t *image, lv_img_dsc_t *snapshot, uint8_t **pixels)
{
    unsigned width = snapshot->header.w, height = snapshot->header.h;
    lv_color_t *bitmap = (lv_color_t *)*pixels;
    lv_color_t background = MediaTone(MEDIA_BACKGROUND);
    unsigned left = width, top = height, right = 0, bottom = 0;
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = 0; x < width; ++x) {
            if (bitmap[y * width + x].full == background.full)
                continue;
            left = LV_MIN(left, x);
            right = LV_MAX(right, x);
            top = LV_MIN(top, y);
            bottom = LV_MAX(bottom, y);
        }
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
    SetImage(image, snapshot);
    lv_obj_set_pos(image, left, top);
}

static void Finish(void)
{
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
    Release(element_image, &element_snapshot, &element_pixels);
    Release(history_image, &history_snapshot, &history_pixels);
    Release(details_image, &details_snapshot, &details_pixels);
    detail = shared_source = shared_target = NULL;
}

static void Completed(lv_anim_t *animation)
{
    (void)animation;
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
            CropContent(details_image, &details_snapshot, &details_pixels);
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
            CropContent(history_image, &history_snapshot, &history_pixels);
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

    lv_anim_t animation;
    lv_anim_init(&animation);
    lv_anim_set_var(&animation, overlay);
    lv_anim_set_values(&animation, opening ? 0 : PROGRESS_MAX, opening ? PROGRESS_MAX : 0);
    lv_anim_set_time(&animation, TRANSITION_MS);
    lv_anim_set_exec_cb(&animation, Animate);
    lv_anim_set_path_cb(&animation, lv_anim_path_ease_in_out);
    lv_anim_set_ready_cb(&animation, Completed);
    lv_anim_start(&animation);
}

bool MessageTransition_Start(const lv_area_t *row_rect, const lv_area_t *element_rect,
    lv_obj_t *source_element, lv_obj_t *detail_page, lv_obj_t *detail_element,
    const MessageWaveform_t *waveform, lv_obj_t *text_body, bool opening, void (*completed)(void))
{
    if (!overlay || !row_rect || !element_rect || !source_element || !detail_page || !detail_element || detail)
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
    if (!overlay || !menu || detail || !CaptureDetails(menu, false))
        return false;
    menu_slide = true;
    StartAnimation(menu, opening, completed);
    return true;
}

void MessageTransition_Cancel(void)
{
    if (!detail)
        return;
    lv_anim_del(overlay, Animate);
    on_complete = NULL;
    Finish();
}
