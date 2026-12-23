#include "diagnostic_crash.h"

#include "esp_core_dump.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "mbedtls/base64.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

enum { CRASH_CHUNK_BYTES = 8192, CRASH_HEADER_SECTOR = 4096 };
static const esp_partition_t *partition; // Раздел аварийного дампа
static size_t dump_size, offset, pending_bytes; // Размер и позиции в байтах дампа
static uint32_t dump_crc; // Контрольное значение дампа для сборки частей на сервере
static bool summary_sent, valid_dump;
static atomic_bool clear_requested; // Сетевой владелец подтвердил все части
static unsigned char *chunk; // Один фрагмент дампа во внешней памяти

/* Проверка и чтение выполняются только после обнаружения сохранённого сбоя. */
bool DiagnosticCrash_Init(void)
{
    size_t address;
    if (esp_core_dump_image_get(&address, &dump_size) != ESP_OK)
        return false;
    partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, NULL);
    if (!partition || address != partition->address || dump_size < sizeof(dump_crc) || dump_size > partition->size)
        return false;
    return true;
}

/* Первый пакет содержит короткую сводку, последующие позволяют восстановить ELF. */
size_t DiagnosticCrash_Packet(char *out, size_t capacity)
{
    if (!summary_sent) {
        /* Чтение и проверка Flash выполняются только внутренним стеком аварийной задачи. */
        valid_dump = esp_core_dump_image_check() == ESP_OK;
        if (esp_partition_read(partition, dump_size - sizeof(dump_crc), &dump_crc, sizeof(dump_crc)) != ESP_OK)
            return 0;
        esp_core_dump_summary_t summary = {0};
        esp_err_t result = valid_dump ? esp_core_dump_get_summary(&summary) : ESP_ERR_INVALID_CRC;
        size_t used = (size_t)snprintf(out, capacity,
            "crash crc=%08" PRIx32 " bytes=%u valid=%u summary=%d task=%.15s elf=%.64s pc=%08" PRIx32
            " cause=%" PRIu32 " vaddr=%08" PRIx32 " bt_corrupt=%u bt=",
            dump_crc, (unsigned)dump_size, valid_dump, (int)result, summary.exc_task, summary.app_elf_sha256,
            summary.exc_pc, summary.ex_info.exc_cause, summary.ex_info.exc_vaddr, summary.exc_bt_info.corrupted);
        if (used >= capacity)
            return 0;
        for (unsigned index = 0; index < summary.exc_bt_info.depth && index < 16; ++index) {
            size_t count = (size_t)snprintf(out + used, capacity - used, "%08" PRIx32 "%c",
                summary.exc_bt_info.bt[index], index + 1 == summary.exc_bt_info.depth ? ' ' : ',');
            if (count >= capacity - used)
                return 0;
            used += count;
        }
        char reason[192]; // Причина от обработчика аварии, UTF-8/ASCII
        if (valid_dump && esp_core_dump_get_panic_reason(reason, sizeof(reason)) == ESP_OK) {
            size_t count = (size_t)snprintf(out + used, capacity - used, "\ncrash_reason %.191s", reason);
            if (count >= capacity - used)
                return 0;
            used += count;
        }
        if (used + 1 >= capacity)
            return 0;
        out[used++] = '\n';
        return used;
    }
    pending_bytes = dump_size - offset;
    if (!chunk)
        chunk = heap_caps_malloc(CRASH_CHUNK_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!chunk)
        return 0;
    if (pending_bytes > CRASH_CHUNK_BYTES)
        pending_bytes = CRASH_CHUNK_BYTES;
    if (!pending_bytes || esp_partition_read(partition, offset, chunk, pending_bytes) != ESP_OK)
        return 0;
    size_t prefix = (size_t)snprintf(out, capacity, "crash_dump crc=%08" PRIx32 " offset=%u total=%u base64=",
        dump_crc, (unsigned)offset, (unsigned)dump_size);
    size_t encoded = 0;
    if (prefix >= capacity || mbedtls_base64_encode((unsigned char *)out + prefix, capacity - prefix,
            &encoded, chunk, pending_bytes) != 0 || prefix + encoded >= capacity)
        return 0;
    out[prefix + encoded] = '\n';
    return prefix + encoded + 1;
}

bool DiagnosticCrash_Acknowledge(void)
{
    if (!summary_sent) {
        summary_sent = true;
        return false;
    }
    offset += pending_bytes;
    if (offset < dump_size)
        return false;
    heap_caps_free(chunk);
    chunk = NULL;
    atomic_store_explicit(&clear_requested, true, memory_order_release);
    return true;
}

/* Стирается только заголовочный сектор. Драйвер дампа стирает свои данные при следующей аварии. */
void DiagnosticCrash_Clear(void)
{
    if (!atomic_exchange_explicit(&clear_requested, false, memory_order_acq_rel))
        return;
    if (!partition || esp_partition_erase_range(partition, 0, CRASH_HEADER_SECTOR) != ESP_OK) {
        atomic_store(&clear_requested, true);
        ESP_LOGW("diagnostic", "Crash header erase failed");
    }
}
