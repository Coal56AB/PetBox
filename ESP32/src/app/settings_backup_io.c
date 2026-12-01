#include "settings_backup_io.h"

#include "settings_backup_files.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

typedef struct {
    bool load;            // Чтение существующей копии
    Settings_t settings;  // Снимок для записи на карту
} BackupIoRequest_t;

static QueueHandle_t requests, results;
static const char directory[] = "/sd/PETBOX"; // Каталог резервных настроек владельца

void BackupIo_Init(void)
{
    requests = xQueueCreate(1, sizeof(BackupIoRequest_t));
    results = xQueueCreate(1, sizeof(BackupIoResult_t));
    if (requests && results)
        return;
    if (requests)
        vQueueDelete(requests);
    if (results)
        vQueueDelete(results);
    requests = results = NULL;
}

bool BackupIo_Request(bool load, const Settings_t *settings)
{
    if (!requests || (!load && !settings))
        return false;
    BackupIoRequest_t request = { .load = load };
    if (!load)
        request.settings = *settings;
    return xQueueSend(requests, &request, 0) == pdTRUE;
}

bool BackupIo_Result(BackupIoResult_t *result)
{
    return results && xQueueReceive(results, result, 0) == pdTRUE;
}

bool BackupIo_Poll(bool card, bool idle)
{
    BackupIoRequest_t request;
    if (!requests || xQueueReceive(requests, &request, 0) != pdTRUE)
        return false;
    BackupIoResult_t result = { .status = card ? BACKUP_IO_BUSY : BACKUP_IO_NO_CARD };
    bool access = card && idle;
    if (access) {
        SettingsBackupFileResult_t file = request.load ? SettingsBackupFiles_Read(directory, &result.settings) :
            SettingsBackupFiles_Write(directory, &request.settings);
        switch (file) {
        case BACKUP_FILE_OK: result.status = request.load ? BACKUP_IO_LOADED : BACKUP_IO_SAVED; break;
        case BACKUP_FILE_MISSING: result.status = BACKUP_IO_MISSING; break;
        case BACKUP_FILE_INVALID: result.status = BACKUP_IO_INVALID; break;
        default: result.status = BACKUP_IO_ERROR; break;
        }
    }
    xQueueOverwrite(results, &result);
    return access;
}
