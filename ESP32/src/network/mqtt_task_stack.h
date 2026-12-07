#pragma once

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_private/freertos_idf_additions_priv.h"

/* ESP-MQTT завершает задачу через vTaskDelete. Динамический стек освобождает ядро FreeRTOS. */
static inline BaseType_t PetBoxMqttCreateTask(TaskFunction_t entry, const char *name,
    configSTACK_DEPTH_TYPE stack_bytes, void *context, UBaseType_t priority, TaskHandle_t *task,
    BaseType_t core)
{
    return prvTaskCreateDynamicPinnedToCoreWithCaps(entry, name, stack_bytes, context, priority,
        core, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, task);
}

#define xTaskCreatePinnedToCore PetBoxMqttCreateTask
#define xTaskCreate(entry, name, size, context, priority, task) \
    PetBoxMqttCreateTask(entry, name, size, context, priority, task, tskNO_AFFINITY)
