#define _POSIX_C_SOURCE 200809L

#include "settings_backup_files.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "settings_backup.h"

enum { BACKUP_PATH_BYTES = 256 }; // Размер пути с завершающим нулем, байты

/* Каталог и короткое имя помещаются в буфер без усечения. */
static bool BuildPath(char path[BACKUP_PATH_BYTES], const char *directory, const char *name)
{
    if (!directory || !*directory)
        return false;
    const char *separator = directory[strlen(directory) - 1] == '/' ? "" : "/";
    int bytes = snprintf(path, BACKUP_PATH_BYTES, "%s%s%s", directory, separator, name);
    return bytes > 0 && bytes < BACKUP_PATH_BYTES;
}

static SettingsBackupFileResult_t ReadFile(const char *path, Settings_t *settings)
{
    struct stat status;
    if (stat(path, &status) != 0)
        return errno == ENOENT ? BACKUP_FILE_MISSING : BACKUP_FILE_IO;
    if (!S_ISREG(status.st_mode))
        return BACKUP_FILE_IO;

    FILE *file = fopen(path, "rb");
    if (!file)
        return errno == ENOENT ? BACKUP_FILE_MISSING : BACKUP_FILE_IO;

    /* Лишний байт отличается от точного конца файла. */
    uint8_t bytes[SETTINGS_BACKUP_BYTES + 1]; // Содержимое файла по смещению
    size_t count = fread(bytes, 1, sizeof(bytes), file);
    bool input_error = ferror(file) != 0;
    if (fclose(file) != 0 || input_error)
        return BACKUP_FILE_IO;
    return SettingsBackup_Decode(settings, bytes, count) ? BACKUP_FILE_OK : BACKUP_FILE_INVALID;
}

static bool WriteTemp(const char *path, const uint8_t bytes[SETTINGS_BACKUP_BYTES])
{
    FILE *file = fopen(path, "wb");
    if (!file)
        return false;
    bool flushed = fwrite(bytes, 1, SETTINGS_BACKUP_BYTES, file) == SETTINGS_BACKUP_BYTES &&
        fflush(file) == 0 && fsync(fileno(file)) == 0;
    return fclose(file) == 0 && flushed;
}

/* FAT допускает удаление пустого каталога через unlink; здесь удаляются только файлы. */
static bool RemoveFile(const char *path)
{
    struct stat status;
    if (stat(path, &status) != 0)
        return errno == ENOENT;
    return S_ISREG(status.st_mode) && unlink(path) == 0;
}

SettingsBackupFileResult_t SettingsBackupFiles_Write(const char *directory, const Settings_t *settings)
{
    char current[BACKUP_PATH_BYTES], previous[BACKUP_PATH_BYTES], temporary[BACKUP_PATH_BYTES]; // Пути по байтам
    if (!BuildPath(current, directory, "SETTINGS.BAK") || !BuildPath(previous, directory, "SETTINGS.OLD") ||
        !BuildPath(temporary, directory, "SETTINGS.TMP"))
        return BACKUP_FILE_IO;

    uint8_t bytes[SETTINGS_BACKUP_BYTES]; // Снимок перед публикацией по смещению
    if (!SettingsBackup_Encode(settings, bytes))
        return BACKUP_FILE_INVALID;
    if (mkdir(directory, 0777) != 0 && errno != EEXIST)
        return BACKUP_FILE_IO;

    Settings_t existing;
    SettingsBackupFileResult_t active = ReadFile(current, &existing);
    if (active == BACKUP_FILE_IO || !RemoveFile(temporary))
        return BACKUP_FILE_IO;

    /* Основное имя меняется только после полной синхронизации временного файла. */
    if (WriteTemp(temporary, bytes)) {
        bool prepared = true;
        if (active == BACKUP_FILE_OK)
            prepared = RemoveFile(previous) && rename(current, previous) == 0;
        else if (active == BACKUP_FILE_INVALID)
            prepared = RemoveFile(current);

        /* При отказе публикации исправная прежняя копия читается как BAK или OLD. */
        if (prepared && rename(temporary, current) == 0)
            return BACKUP_FILE_OK;
    }

    RemoveFile(temporary);
    return BACKUP_FILE_IO;
}

SettingsBackupFileResult_t SettingsBackupFiles_Read(const char *directory, Settings_t *settings)
{
    char current[BACKUP_PATH_BYTES], previous[BACKUP_PATH_BYTES]; // Пути по байтам
    if (!settings || !BuildPath(current, directory, "SETTINGS.BAK") || !BuildPath(previous, directory, "SETTINGS.OLD"))
        return BACKUP_FILE_IO;

    SettingsBackupFileResult_t active = ReadFile(current, settings);
    if (active == BACKUP_FILE_OK)
        return active;

    SettingsBackupFileResult_t fallback = ReadFile(previous, settings);
    if (fallback == BACKUP_FILE_OK)
        return fallback;
    if (active == BACKUP_FILE_IO || fallback == BACKUP_FILE_IO)
        return BACKUP_FILE_IO;
    if (active == BACKUP_FILE_INVALID || fallback == BACKUP_FILE_INVALID)
        return BACKUP_FILE_INVALID;
    return BACKUP_FILE_MISSING;
}
