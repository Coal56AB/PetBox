#pragma once

#include "app.h"

void SettingsBrowser_Init(void);
void SettingsBrowser_Update(App_t *app);
bool SettingsBrowser_Snapshot(Settings_t *snapshot);
/* Ожидается исполнение команды или подтверждение записи настроек. */
bool SettingsBrowser_Busy(void);
bool SettingsBrowser_Request(Setting_t setting, unsigned value, uint32_t *serial);
bool SettingsBrowser_RequestAlarm(unsigned slot, AlarmConfig_t config, uint32_t *serial);
bool SettingsBrowser_RequestAlarmSlot(unsigned slot, bool used, AlarmConfig_t config, uint32_t date, uint32_t *serial);
bool SettingsBrowser_RequestPetName(const char *name, uint32_t *serial);
bool SettingsBrowser_RequestPalette(const uint32_t colors[PET_COLOR_COUNT], uint32_t *serial);
bool SettingsBrowser_RequestClock(int quarters, bool automatic, bool by_city, uint32_t *serial);
bool SettingsBrowser_RequestClockTime(struct tm date, uint32_t *serial);
/* Сверяет календарную минуту с учетом перехода на следующую при выдаче снимка. */
bool SettingsBrowser_ClockMatches(const struct tm *actual, const struct tm *requested);
/* Одна копия ожидает местного подтверждения в RAM. */
bool SettingsBrowser_StageBackup(const Settings_t *snapshot);
bool SettingsBrowser_TakeBackup(Settings_t *snapshot);
bool SettingsBrowser_Result(uint32_t serial, bool *saved);
