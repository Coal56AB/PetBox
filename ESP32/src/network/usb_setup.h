#ifndef PETBOX_USB_SETUP_H
#define PETBOX_USB_SETUP_H

#include "esp_netif.h"

#define USB_SETUP_IP "192.168.9.1"

#ifdef PETBOX_AUDIO_DIAG
#define USB_SETUP_AVAILABLE 0
#else
#define USB_SETUP_AVAILABLE 1
#endif

/* Сетевой поток владеет сеансом USB и останавливает портал до транспорта. */
esp_netif_t *UsbSetup_Start(void);
void UsbSetup_Stop(void);

#endif
