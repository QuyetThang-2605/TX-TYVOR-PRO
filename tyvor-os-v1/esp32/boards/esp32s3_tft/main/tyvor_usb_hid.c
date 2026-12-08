#include "tyvor_usb_hid.h"
#include "tinyusb.h"
#include "class/hid/hid_device.h"
#include "esp_log.h"
#include <string.h>

static const char *USB_TAG = "TYVOR-USB-HID";

/* Standard 6-Axis (16-bit, -1000..+1000) + 8-Button USB-HID Joystick Descriptor
 * Plug-and-play on Windows (joy.cpl), macOS, Linux, Liftoff, Velocidrone, Uncrashed. */
#define TUSB_DESC_TOTAL_LEN (TUD_CONFIG_DESC_LEN + TUD_HID_DESC_LEN)

static const uint8_t s_hid_report_desc[] = {
    0x05, 0x01,       /* Usage Page (Generic Desktop Ctrls) */
    0x09, 0x04,       /* Usage (Joystick) */
    0xA1, 0x01,       /* Collection (Application) */
    0x85, 0x01,       /*   Report ID (1) */
    /* 6 x 16-bit signed axes: X(CH1), Y(CH2), Z(CH3), Rx(CH4), Ry(CH5), Rz(CH6) */
    0x05, 0x01,       /*   Usage Page (Generic Desktop Ctrls) */
    0x09, 0x30,       /*   Usage (X) */
    0x09, 0x31,       /*   Usage (Y) */
    0x09, 0x32,       /*   Usage (Z) */
    0x09, 0x33,       /*   Usage (Rx) */
    0x09, 0x34,       /*   Usage (Ry) */
    0x09, 0x35,       /*   Usage (Rz) */
    0x16, 0x18, 0xFC, /*   Logical Minimum (-1000) */
    0x26, 0xE8, 0x03, /*   Logical Maximum (+1000) */
    0x75, 0x10,       /*   Report Size (16) */
    0x95, 0x06,       /*   Report Count (6) */
    0x81, 0x02,       /*   Input (Data,Var,Abs) */
    /* 8 x 1-bit buttons */
    0x05, 0x09,       /*   Usage Page (Button) */
    0x19, 0x01,       /*   Usage Minimum (0x01) */
    0x29, 0x08,       /*   Usage Maximum (0x08) */
    0x15, 0x00,       /*   Logical Minimum (0) */
    0x25, 0x01,       /*   Logical Maximum (1) */
    0x75, 0x01,       /*   Report Size (1) */
    0x95, 0x08,       /*   Report Count (8) */
    0x81, 0x02,       /*   Input (Data,Var,Abs) */
    0xC0              /* End Collection */
};

static const tusb_desc_device_t s_device_desc = {
    .bLength            = sizeof(tusb_desc_device_t),
    .bDescriptorType    = TUSB_DESC_DEVICE,
    .bcdUSB             = 0x0200,
    .bDeviceClass       = 0x00,
    .bDeviceSubClass    = 0x00,
    .bDeviceProtocol    = 0x00,
    .bMaxPacketSize0    = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor           = 0x1209, /* Open-source PID.codes VID */
    .idProduct          = 0x4F54, /* TYVOR TX15 Joystick */
    .bcdDevice          = 0x0100,
    .iManufacturer      = 0x01,
    .iProduct           = 0x02,
    .iSerialNumber      = 0x03,
    .bNumConfigurations = 0x01
};

static const char *s_string_desc[] = {
    (const char[]){0x09, 0x04}, /* English (US) */
    "TYVOR",
    "TYVOR TX15 Simulator",
    "TYVOR-OS-V1"
};

static const uint8_t s_cfg_desc[] = {
    TUD_CONFIG_DESCRIPTOR(1, 1, 0, TUSB_DESC_TOTAL_LEN, TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP, 100),
    TUD_HID_DESCRIPTOR(0, 0, HID_ITF_PROTOCOL_NONE, sizeof(s_hid_report_desc), 0x81, 16, 10)
};

typedef struct __attribute__((packed)) {
    int16_t axes[6];
    uint8_t buttons;
} tyvor_hid_report_t;

static volatile uint8_t s_usb_inited = 0;
static volatile uint8_t s_usb_connected = 0;
static volatile uint8_t s_evt_connect = 0;
static volatile uint8_t s_evt_disconnect = 0;

/* TinyUSB HID required callbacks */
uint8_t const *tud_hid_descriptor_report_cb(uint8_t instance) {
    (void)instance;
    return s_hid_report_desc;
}

uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id,
                               hid_report_type_t report_type, uint8_t *buffer, uint16_t reqlen) {
    (void)instance; (void)report_id; (void)report_type; (void)buffer; (void)reqlen;
    return 0;
}

void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id,
                           hid_report_type_t report_type, uint8_t const *buffer, uint16_t bufsize) {
    (void)instance; (void)report_id; (void)report_type; (void)buffer; (void)bufsize;
}

void tud_mount_cb(void) {
    if (!s_usb_connected) {
        s_usb_connected = 1;
        s_evt_connect = 1;
    }
}

void tud_umount_cb(void) {
    if (s_usb_connected) {
        s_usb_connected = 0;
        s_evt_disconnect = 1;
    }
}

void tud_suspend_cb(bool remote_wakeup_en) {
    (void)remote_wakeup_en;
    if (s_usb_connected) {
        s_usb_connected = 0;
        s_evt_disconnect = 1;
    }
}

void tud_resume_cb(void) {
    if (!s_usb_connected) {
        s_usb_connected = 1;
        s_evt_connect = 1;
    }
}

int tyvor_usb_hid_init(void) {
    if (s_usb_inited) return 0;
    const tinyusb_config_t cfg = {
        .device_descriptor = &s_device_desc,
        .string_descriptor = s_string_desc,
        .string_descriptor_count = sizeof(s_string_desc) / sizeof(s_string_desc[0]),
        .external_phy = false,
        .configuration_descriptor = s_cfg_desc,
        .self_powered = false,
        .vbus_monitor_io = -1,
    };
    esp_err_t err = tinyusb_driver_install(&cfg);
    if (err != ESP_OK) {
        ESP_LOGW(USB_TAG, "tinyusb_driver_install failed: %d", (int)err);
        return -1;
    }
    s_usb_inited = 1;
    ESP_LOGI(USB_TAG, "USB-OTG HID Joystick ready (TYVOR TX15 Simulator)");
    return 0;
}

int tyvor_usb_hid_is_connected(void) {
    return (s_usb_inited && (s_usb_connected || tud_mounted())) ? 1 : 0;
}

int tyvor_usb_hid_take_connect_event(void) {
    if (s_evt_connect) {
        s_evt_connect = 0;
        return 1;
    }
    return 0;
}

int tyvor_usb_hid_take_disconnect_event(void) {
    if (s_evt_disconnect) {
        s_evt_disconnect = 0;
        return 1;
    }
    return 0;
}

static int16_t clamp1000(int16_t v) {
    if (v < -1000) return -1000;
    if (v > 1000) return 1000;
    return v;
}

void tyvor_usb_hid_send(int16_t ch1_roll, int16_t ch2_pitch, int16_t ch3_thr,
                        int16_t ch4_yaw, int16_t ch5_arm, int16_t ch6_pot,
                        uint8_t buttons) {
    if (!s_usb_inited || !tud_mounted() || !tud_hid_ready()) return;
    tyvor_hid_report_t rep;
    rep.axes[0] = clamp1000(ch1_roll);
    rep.axes[1] = clamp1000(ch2_pitch);
    rep.axes[2] = clamp1000(ch3_thr);
    rep.axes[3] = clamp1000(ch4_yaw);
    rep.axes[4] = clamp1000(ch5_arm);
    rep.axes[5] = clamp1000(ch6_pot);
    rep.buttons = buttons;
    (void)tud_hid_report(1, &rep, sizeof(rep));
}
