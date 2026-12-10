/* USB descriptors: a single CDC-ACM interface named "PSX-PIO pipe". */
#include <string.h>

#include "pico/unique_id.h"
#include "tusb.h"

#define USB_VID 0x2E8A                  /* Raspberry Pi */
#define USB_PID 0x000A                  /* the SDK's CDC device ID; personal-use board */

static const tusb_desc_device_t dev = {
    .bLength = sizeof(tusb_desc_device_t), .bDescriptorType = TUSB_DESC_DEVICE, .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC, .bDeviceSubClass = MISC_SUBCLASS_COMMON, .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE, .idVendor = USB_VID, .idProduct = USB_PID, .bcdDevice = 0x0100,
    .iManufacturer = 1, .iProduct = 2, .iSerialNumber = 3, .bNumConfigurations = 1,
};

const uint8_t *tud_descriptor_device_cb(void) { return (const uint8_t *)&dev; }

enum { ITF_CDC = 0, ITF_CDC_DATA, ITF_COUNT };
#define EP_NOTIF 0x81
#define EP_OUT   0x02
#define EP_IN    0x82
#define CONFIG_LEN (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN)

static const uint8_t config[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_COUNT, 0, CONFIG_LEN, 0, 250),
    TUD_CDC_DESCRIPTOR(ITF_CDC, 4, EP_NOTIF, 8, EP_OUT, EP_IN, 64),
};

const uint8_t *tud_descriptor_configuration_cb(uint8_t index) { (void)index; return config; }

static const char *strings[] = {NULL, "psx-parallel-board", "PSX-PIO pipe", NULL, "pipe"};

const uint16_t *tud_descriptor_string_cb(uint8_t index, uint16_t langid)
{
    static uint16_t d[40];
    static char serial[2 * PICO_UNIQUE_BOARD_ID_SIZE_BYTES + 1];
    const char *s;
    uint8_t n;
    (void)langid;

    if (index == 0) {
        d[1] = 0x0409;
        n = 1;
    } else {
        if (index == 3) {
            pico_get_unique_board_id_string(serial, sizeof(serial));
            s = serial;
        } else if (index < sizeof(strings) / sizeof(strings[0])) {
            s = strings[index];
        } else {
            return NULL;
        }
        n = strlen(s) > 39 ? 39 : strlen(s);
        for (uint8_t i = 0; i < n; i++)
            d[1 + i] = s[i];
    }
    d[0] = (TUSB_DESC_STRING << 8) | (2 * n + 2);
    return d;
}
