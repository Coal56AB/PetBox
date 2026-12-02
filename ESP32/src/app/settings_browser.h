#pragma once

#include "app.h"

void SettingsBrowser_Init(void);
void SettingsBrowser_Update(App_t *app);
bool SettingsBrowser_Snapshot(Settings_t *snapshot);
bool SettingsBrowser_Request(Setting_t setting, unsigned value, uint32_t *serial);
bool SettingsBrowser_RequestAlarm(unsigned slot, AlarmConfig_t config, uint32_t *serial);
bool SettingsBrowser_RequestPetName(const char *name, uint32_t *serial);
bool SettingsBrowser_Result(uint32_t serial, bool *saved);
