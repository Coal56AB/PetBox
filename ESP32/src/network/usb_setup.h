#ifndef PETBOX_USB_SETUP_H
#define PETBOX_USB_SETUP_H

#include "esp_netif.h"

#ifdef PETBOX_AUDIO_DIAG
#define USB_SETUP_AVAILABLE 0
#else
#define USB_SETUP_AVAILABLE 1
#endif

/* Сетевой поток владеет сеансом USB и останавливает портал до транспорта. */
esp_netif_t *UsbSetup_Start(const esp_netif_ip_info_t *station);
/* Сверяет сегмент действующего USB с адресом и шлюзом станции. */
bool UsbSetup_Conflicts(const esp_netif_ip_info_t *station);
void UsbSetup_Stop(void);

#endif
