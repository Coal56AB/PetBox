#pragma once

#include "app/app.h"

/* Готовит страницы и выводит персонажа */
bool Ui_Init(App_t *app);
/* Начальный экран открыт и неподвижен */
bool Ui_FaceVisible(void);
/* Домашний экран свободен для автоматической установки. */
bool Ui_FirmwareIdle(void);
/* Перед часами сна и во время их показа подсветка опускается до минимума. */
bool Ui_SleepClockDimming(void);
/* Яркость для дисплея учитывает текущее положение ползунка до сохранения. */
unsigned Ui_BacklightLevel(void);
/* Принимает отсчеты сенсора в задаче LVGL */
void Ui_Touch(bool down, int x, int y);
/* Применяет отложенную навигацию и обновляет измененные значения */
void Ui_Update(void);

#ifdef PETBOX_AUDIO_DIAG
typedef struct {
    const char *page;       // Имя страницы из постоянной таблицы
    const char *carousel;   // Последняя страница карусели из той же таблицы
    int64_t sampled_ms;     // Время снимка от запуска, мс
    unsigned lvgl_free;     // Свободный объем пула LVGL, байты
    unsigned lvgl_largest;  // Крупнейший свободный блок LVGL, байты
    unsigned audio;         // Текущее значение AudioMode_t
    unsigned speech;        // Состояние захвата или диалога
    unsigned pair;          // Состояние пары сообщений
    unsigned message_status; // Результат аудиооперации по AudioMessageStatus_t
    unsigned message_attempt; // Номер последнего запроса воспроизведения сообщения
    unsigned message_count;   // Занятые позиции окна входящих сообщений
    unsigned message_current; // Позиция сообщения, которое приложение считает активным
    unsigned history_play_clicks; // Число событий кнопки воспроизведения истории
    bool history_voice;       // Открыто прослушивание сообщения из истории
    unsigned source;        // Источник плеера по MusicOrigin_t
    unsigned recordings;    // Число записей в архиве диктофона
    char name[PET_NAME_BYTES]; // Имя из снимка настроек, байты UTF-8
    unsigned timer;         // 0: пауза, 1: отсчет, 2: завершение
    bool stopwatch;         // Секундомер отсчитывает время
    bool ringing;           // Будильник подает сигнал
    unsigned mood;          // Состояние питомца по PetMood_t
    unsigned volume;        // Сохранённая громкость, 0–100
    bool sleep;             // Видны часы сна
    bool card;              // Приложение видит microSD
    unsigned welcome_stage; // Этап знакомства либо 255 вне сценария
    unsigned welcome_symbols; // Число видимых символов реплики
} UiProbeStatus_t;

/* USB читает готовый снимок без обращения к LVGL. */
void Ui_ProbeStatus(UiProbeStatus_t *snapshot);
#endif
