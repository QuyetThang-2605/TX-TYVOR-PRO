#pragma once

#include <stdint.h>

typedef enum {
    TYVOR_USB_MODE_NONE = 0,
    TYVOR_USB_MODE_PROMPT,
    TYVOR_USB_MODE_SIM,
    TYVOR_USB_MODE_CHARGE
} tyvor_usb_mode_t;

/* Initialize ESP32-S3 native USB-OTG TinyUSB HID Joystick ("TYVOR TX15 Simulator") */
int tyvor_usb_hid_init(void);

/* Returns 1 if connected & mounted to a PC USB host on the native USB-OTG port */
int tyvor_usb_hid_is_connected(void);

/* Returns 1 once on rising edge when USB host connects (triggers USB Mode popup) */
int tyvor_usb_hid_take_connect_event(void);

/* Returns 1 once on falling edge when USB host disconnects */
int tyvor_usb_hid_take_disconnect_event(void);

/* Send 6 signed axes (-1000..+1000) + 8-bit button mask over USB-HID */
void tyvor_usb_hid_send(int16_t ch1_roll, int16_t ch2_pitch, int16_t ch3_thr,
                        int16_t ch4_yaw, int16_t ch5_arm, int16_t ch6_pot,
                        uint8_t buttons);
