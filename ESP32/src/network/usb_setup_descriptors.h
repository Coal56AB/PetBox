#pragma once

#include "tinyusb.h"

/* Добавляет дескриптор совместимости Windows к штатной конфигурации NCM. */
void UsbSetup_Descriptors(tinyusb_config_t *config);
