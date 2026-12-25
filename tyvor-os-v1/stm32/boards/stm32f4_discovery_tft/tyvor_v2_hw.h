#ifndef TYVOR_V2_HW_H
#define TYVOR_V2_HW_H

#include <stdint.h>

/* TYVOR PRO V2 Peripheral Drivers:
 *  - Trims T1-T4 (PE3/4, PD15/14, PC3/1, PE5/6) + BTN_EXIT (PC5)
 *  - USB VBUS (PA9) & Charger Status (PB5, PB9)
 *  - 6-Axis IMU LSM6DS3TR-C on I2C2 (PB10=SCL, PB11=SDA, addr 0x6A)
 *  - Audio Tone / Click on PA4 + PE12 (AUDIO_AMP_MUTE)
 *  - Status RGB LED WS2812B on PA7 (LED_STRIP_DATA) */

typedef struct {
    int8_t   trims[4];        /* T1(Roll), T2(Pitch), T3(Thr), T4(Yaw) in -100..+100 */
    uint8_t  trims_dirty;     /* 1 when modified and pending Flash save */
    uint8_t  btn_exit;        /* 1 when PC5 pressed */
    uint8_t  usb_vbus;        /* 1 when PA9 HIGH (USB 5V present) */
    uint8_t  charging;        /* 1 when PB5 LOW (battery charging) */
    uint8_t  chg_ok;          /* 1 when PB9 LOW (auto-charger OK / full) */
    uint8_t  imu_ok;          /* 1 when LSM6DS3TR-C detected on I2C2 */
    int16_t  imu_pitch_deg;   /* -90..+90 deg */
    int16_t  imu_roll_deg;    /* -180..+180 deg */
} tyvor_v2_hw_state_t;

extern tyvor_v2_hw_state_t g_tyvor_v2_hw;

void tyvor_v2_hw_init(const int8_t initial_trims[4]);
void tyvor_v2_hw_poll(uint64_t now_ms, int armed, int binding, int failsafe, int off_charging);
void tyvor_v2_audio_beep(uint16_t freq_hz, uint16_t duration_ms, uint64_t now_ms);
void tyvor_v2_rgb_set(uint8_t r, uint8_t g, uint8_t b);

#endif /* TYVOR_V2_HW_H */
