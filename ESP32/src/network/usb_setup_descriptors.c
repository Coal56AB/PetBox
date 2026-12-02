#include "usb_setup_descriptors.h"

enum {
    WINDOWS_DESCRIPTOR_REQUEST = 1, WINDOWS_DESCRIPTOR_INDEX = 7,
    WINDOWS_SET_HEADER_BYTES = 10, WINDOWS_SUBSET_HEADER_BYTES = 8, WINDOWS_ID_BYTES = 20,
    WINDOWS_FUNCTION_BYTES = WINDOWS_SUBSET_HEADER_BYTES + WINDOWS_ID_BYTES,
    WINDOWS_CONFIG_BYTES = WINDOWS_SUBSET_HEADER_BYTES + WINDOWS_FUNCTION_BYTES,
    WINDOWS_SET_BYTES = WINDOWS_SET_HEADER_BYTES + WINDOWS_CONFIG_BYTES
};

extern const tusb_desc_device_t descriptor_dev_default;
static tusb_desc_device_t device;

/* WINNCM выбирает штатный драйвер для первого интерфейса NCM. */
static const uint8_t windows_descriptor[] = {
    U16_TO_U8S_LE(WINDOWS_SET_HEADER_BYTES), U16_TO_U8S_LE(MS_OS_20_SET_HEADER_DESCRIPTOR),
    U32_TO_U8S_LE(0x06030000), U16_TO_U8S_LE(WINDOWS_SET_BYTES),
    U16_TO_U8S_LE(WINDOWS_SUBSET_HEADER_BYTES), U16_TO_U8S_LE(MS_OS_20_SUBSET_HEADER_CONFIGURATION),
    0, 0, U16_TO_U8S_LE(WINDOWS_CONFIG_BYTES),
    U16_TO_U8S_LE(WINDOWS_SUBSET_HEADER_BYTES), U16_TO_U8S_LE(MS_OS_20_SUBSET_HEADER_FUNCTION),
    0, 0, U16_TO_U8S_LE(WINDOWS_FUNCTION_BYTES),
    U16_TO_U8S_LE(WINDOWS_ID_BYTES), U16_TO_U8S_LE(MS_OS_20_FEATURE_COMPATBLE_ID),
    'W', 'I', 'N', 'N', 'C', 'M', 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0
};

_Static_assert(sizeof(windows_descriptor) == WINDOWS_SET_BYTES, "Invalid descriptor length");

static const uint8_t bos_descriptor[] = {
    TUD_BOS_DESCRIPTOR(TUD_BOS_DESC_LEN + TUD_BOS_MICROSOFT_OS_DESC_LEN, 1),
    TUD_BOS_MS_OS_20_DESCRIPTOR(WINDOWS_SET_BYTES, WINDOWS_DESCRIPTOR_REQUEST)
};

void UsbSetup_Descriptors(tinyusb_config_t *config)
{
    device = descriptor_dev_default;
    device.bcdUSB = 0x0210;
    device.bDeviceClass = TUSB_CLASS_MISC;
    device.bDeviceSubClass = MISC_SUBCLASS_COMMON;
    device.bDeviceProtocol = MISC_PROTOCOL_IAD;
    config->descriptor.device = &device;
}

const uint8_t *tud_descriptor_bos_cb(void)
{
    return bos_descriptor;
}

bool tud_vendor_control_xfer_cb(uint8_t port, uint8_t stage, const tusb_control_request_t *request)
{
    if (stage != CONTROL_STAGE_SETUP)
        return true;
    if (request->bmRequestType != 0xc0 || request->bRequest != WINDOWS_DESCRIPTOR_REQUEST ||
        request->wValue != 0 || request->wIndex != WINDOWS_DESCRIPTOR_INDEX)
        return false;
    return tud_control_xfer(port, request, (void *)windows_descriptor, sizeof(windows_descriptor));
}
