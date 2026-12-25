/* usb_descriptors.c - how the adapter introduces itself to the PC */
#include "board.h"
#include "pico/unique_id.h"
#include "tusb.h"
#include <string.h>

enum { ITF_CDC, ITF_CDC_DATA, ITF_COUNT };
enum { STR_LANG, STR_MAKER, STR_PRODUCT, STR_SERIAL, STR_COUNT };

/* 2E8A:0009 is the ID Raspberry Pi gives to USB serial programs of the RP2350 */
static const tusb_desc_device_t Device = {
    .bLength            = sizeof(tusb_desc_device_t),
    .bDescriptorType    = TUSB_DESC_DEVICE,
    .bcdUSB             = 0x0200,
    .bDeviceClass       = TUSB_CLASS_MISC,
    .bDeviceSubClass    = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol    = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0    = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor           = 0x2E8A,
    .idProduct          = 0x0009,
    .bcdDevice          = 0x0100,
    .iManufacturer      = STR_MAKER,
    .iProduct           = STR_PRODUCT,
    .iSerialNumber      = STR_SERIAL,
    .bNumConfigurations = 1,
};

static const uint8_t Configuration[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_COUNT, 0, TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN, 0, 250),
    TUD_CDC_DESCRIPTOR(ITF_CDC, STR_PRODUCT, 0x81, 8, 0x02, 0x82, 64),
};

uint8_t const *tud_descriptor_device_cb(void)                     { return (uint8_t const *)&Device; }
uint8_t const *tud_descriptor_configuration_cb(uint8_t index)     { (void)index; return Configuration; }

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid)
{
    static uint16_t d[33];
    char        serial[2 * PICO_UNIQUE_BOARD_ID_SIZE_BYTES + 1];
    const char *s;
    (void)langid;
    if (index == STR_LANG) {
        d[0] = (uint16_t)((TUSB_DESC_STRING << 8) | 4);
        d[1] = 0x0409;
        return d;
    }
    if (index == STR_MAKER) {
        s = "Raspberry Pi";
    } else if (index == STR_PRODUCT) {
        s = "LIN adapter";
    } else if (index == STR_SERIAL) {
        pico_get_unique_board_id_string(serial, sizeof(serial));
        s = serial;
    } else {
        return NULL;
    }
    size_t n = strlen(s);
    for (size_t i = 0; i < n; i++) {
        d[i + 1] = (uint8_t)s[i];
    }
    d[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * n + 2));
    return d;
}
