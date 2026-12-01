#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { SPEECH_GATEWAY_URL_BYTES = 256, SPEECH_GATEWAY_TEXT_BYTES = 97 };

typedef struct {
    uint32_t request; // Номер ручной отправки фразы
    bool ok;          // Получен корректный ответ HTTPS
    char text[SPEECH_GATEWAY_TEXT_BYTES]; // UTF-8 по позиции байта с завершающим нулем
} SpeechGatewayResponse_t;

/* Работник освобождает принятый буфер. Смещение и длина фразы заданы в отсчетах PCM16. */
bool SpeechGateway_Start(const char *url, uint32_t request, int16_t *allocation, unsigned offset, unsigned samples);
/* Отмечает отмену текущей отправки, сохраняя занятый слот до закрытия клиента. */
void SpeechGateway_Cancel(uint32_t request);
/* Читает завершенный ответ без ожидания. */
bool SpeechGateway_Response(SpeechGatewayResponse_t *response);
