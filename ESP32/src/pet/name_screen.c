#include "name_screen.h"

#include "app/settings.h"
#include "ui/widgets.h"

#include <string.h>

enum { KEY_COLUMNS = 5, KEY_ROWS = 4, KEY_COUNT = KEY_COLUMNS * KEY_ROWS };

typedef struct {
    const char *lower;   // Знаки клавиш по порядку, без разделителей
    const char *upper;   // Прописные знаки по порядку
    const char *caption; // Язык и номер страницы на переключателе
} NameKeys_t;

static const NameKeys_t pages[] = { // Набор клавиш по позиции страницы
    {"абвгдеёжзийклмнопрст", "АБВГДЕЁЖЗИЙКЛМНОПРСТ", "РУ 1/2"},
    {"уфхцчшщъыьэюя", "УФХЦЧШЩЪЫЬЭЮЯ", "РУ 2/2"}
};

static Label_t draft_label, page_label;
static lv_obj_t *letters[KEY_COUNT]; // Подпись клавиши по позиции в сетке
static lv_obj_t *case_button, *done_button;
static bool (*allows_input)(void);
static bool (*save_name)(const char *);
static char draft[PET_NAME_BYTES]; // Черновик UTF-8 по индексу байта
static unsigned chars, page;
static bool uppercase;

/* Убирает пробелы в конце черновика перед проверкой и сохранением. */
static bool NormalizedDraft(char *name)
{
    size_t bytes = strlen(draft);
    while (bytes && draft[bytes - 1] == ' ')
        --bytes;
    memcpy(name, draft, bytes);
    name[bytes] = '\0';
    return Settings_PetNameEditValid(name);
}

/* Состояние кнопки показывает, готово ли имя к сохранению. */
static void RefreshDraft(void)
{
    /* Длинные имена остаются в пределах верхней хорды. */
    const lv_font_t *font = lv_obj_get_style_text_font(draft_label.object, LV_PART_MAIN);
    lv_coord_t width = lv_txt_get_width(draft, strlen(draft), font, 0, LV_TEXT_FLAG_NONE);
    lv_obj_set_style_text_letter_space(draft_label.object, width > 240 ? -2 : 0, 0);
    Ui_Text(&draft_label, "%s", draft);
    char name[PET_NAME_BYTES]; // Нормализованное имя для проверки доступности
    if (NormalizedDraft(name))
        lv_obj_clear_state(done_button, LV_STATE_DISABLED);
    else
        lv_obj_add_state(done_button, LV_STATE_DISABLED);
}

static void RefreshKeys(void)
{
    const NameKeys_t *keys = &pages[page];
    const char *next = uppercase ? keys->upper : keys->lower;
    for (unsigned index = 0; index < KEY_COUNT; ++index) {
        lv_obj_t *label = letters[index];
        lv_obj_t *button = lv_obj_get_parent(label);
        if (!*next) {
            lv_obj_add_flag(button, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        /* Буквы двух русских страниц занимают два байта UTF-8. */
        char glyph[3] = {next[0], next[1], 0}; // Один знак UTF-8 по индексу байта
        next += 2;
        lv_label_set_text(label, glyph);
        lv_obj_clear_flag(button, LV_OBJ_FLAG_HIDDEN);
    }
    if (uppercase)
        lv_obj_add_state(case_button, LV_STATE_CHECKED);
    else
        lv_obj_clear_state(case_button, LV_STATE_CHECKED);
    Ui_Text(&page_label, "%s", keys->caption);
}

static void Append(const char *glyph)
{
    size_t bytes = strlen(draft);
    if (chars >= PET_NAME_CHARS || (*glyph == ' ' && (!bytes || draft[bytes - 1] == ' ')))
        return;
    strcpy(draft + bytes, glyph);
    ++chars;
    RefreshDraft();
}

static void Letter(lv_event_t *event)
{
    lv_obj_t *button = lv_event_get_target(event);
    if (allows_input && allows_input() && !lv_obj_has_flag(button, LV_OBJ_FLAG_HIDDEN))
        Append(lv_label_get_text(lv_event_get_user_data(event)));
}

static void Space(lv_event_t *event)
{
    (void)event;
    if (allows_input && allows_input())
        Append(" ");
}

static void Erase(lv_event_t *event)
{
    (void)event;
    if (!allows_input || !allows_input() || !chars)
        return;
    /* Стирание идет назад до начала последнего знака UTF-8. */
    size_t last = strlen(draft) - 1;
    while (((unsigned char)draft[last] & 0xc0) == 0x80)
        --last;
    draft[last] = '\0';
    --chars;
    RefreshDraft();
}

static void ChangeCase(lv_event_t *event)
{
    (void)event;
    if (!allows_input || !allows_input())
        return;
    uppercase = !uppercase;
    RefreshKeys();
}

static void ChangePage(lv_event_t *event)
{
    (void)event;
    if (!allows_input || !allows_input())
        return;
    page = (page + 1) % (sizeof(pages) / sizeof(*pages));
    RefreshKeys();
}

static void Done(lv_event_t *event)
{
    (void)event;
    char name[PET_NAME_BYTES]; // Копия без случайного пробела в конце
    if (allows_input && allows_input() && save_name && NormalizedDraft(name))
        save_name(name);
}

static lv_obj_t *Button(lv_obj_t *root, int x, int y, int width, const char *text, lv_event_cb_t action)
{
    lv_obj_t *label = Ui_Button(root, x, y, width, text);
    lv_obj_add_event_cb(lv_obj_get_parent(label), action, LV_EVENT_CLICKED, label);
    return label;
}

void PetNameScreen_Build(lv_obj_t *root, bool (*input_allowed)(void), bool (*save)(const char *name))
{
    allows_input = input_allowed;
    save_name = save;
    Ui_Label(root, 31, 170, "Имя");
    draft_label = (Label_t){.object = Ui_Label(root, 63, 246, "")};
    for (unsigned index = 0; index < KEY_COUNT; ++index)
        letters[index] = Button(root, 84 + 48 * (index % KEY_COLUMNS), 100 + 44 * (index / KEY_COLUMNS),
            43, "", Letter);
    case_button = lv_obj_get_parent(Button(root, 84, 276, 43, "Аа", ChangeCase));
    page_label = (Label_t){.object = Button(root, 158, 276, 86, "", ChangePage)};
    Button(root, 251, 276, 88, "Пробел", Space);
    lv_obj_t *erase = Button(root, 126, 321, 55, LV_SYMBOL_BACKSPACE, Erase);
    lv_obj_set_style_text_font(erase, LV_FONT_DEFAULT, LV_PART_MAIN);
    done_button = lv_obj_get_parent(Button(root, 210, 321, 96, "Готово", Done));
    Ui_ThemeStyle(done_button, UI_TONE_ACCENT, LV_PART_MAIN);
    lv_obj_set_style_opa(done_button, LV_OPA_50, LV_STATE_DISABLED);
    PetNameScreen_Open("");
}

void PetNameScreen_Open(const char *current)
{
    if (!draft_label.object)
        return;
    draft[0] = '\0';
    chars = 0;
    if (Settings_PetNameEditValid(current)) {
        strcpy(draft, current);
        for (const unsigned char *byte = (const unsigned char *)draft; *byte; ++byte) {
            if ((*byte & 0xc0) != 0x80)
                ++chars;
        }
    }
    uppercase = false;
    page = 0;
    RefreshKeys();
    RefreshDraft();
}
