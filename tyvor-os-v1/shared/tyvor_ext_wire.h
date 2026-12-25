#ifndef TYVOR_EXT_WIRE_H
#define TYVOR_EXT_WIRE_H

#include <stdint.h>
#include <stddef.h>

/* Extended TYVOR PRO V2 sideband packets carried inside Protocol v2 TYVOR_DIAGNOSTIC frames.
 * Zero impact on legacy TYVOR_CORE_MAGIC / TYVOR_READ_MAGIC protocol contracts. */
#define TYVOR_EXT_MAGIC0        0x54u /* 'T' */
#define TYVOR_EXT_CFG_MAGIC1    0x43u /* 'C' : ESP32 -> STM32 Config */
#define TYVOR_EXT_HW_MAGIC1     0x48u /* 'H' : STM32 -> ESP32 Hardware Telemetry */

#define TYVOR_EXT_CFG_CH        1u    /* 8 bytes: [T,C,1, ch(0..9), flags(bit0=rev), (int8)subtrim, min_pct, max_pct] */
#define TYVOR_EXT_CFG_MODEL     2u    /* 5 bytes: [T,C,2, model_idx(0..15), mixer_type(0..3)] */

#define TYVOR_EXT_HW_VER        1u
#define TYVOR_EXT_HW_LEN        16u

/* Hardware status flags in TYVOR_EXT_HW packet */
#define TYVOR_HW_FLAG_USB_VBUS  (1u << 0)
#define TYVOR_HW_FLAG_CHARGING  (1u << 1)
#define TYVOR_HW_FLAG_CHG_OK    (1u << 2)
#define TYVOR_HW_FLAG_SD_DET    (1u << 3)
#define TYVOR_HW_FLAG_SD_READY  (1u << 4)
#define TYVOR_HW_FLAG_IMU_OK    (1u << 5)
#define TYVOR_HW_FLAG_BTN_EXIT  (1u << 6)
#define TYVOR_HW_FLAG_OFF_CHARGE (1u << 7) /* 1 = Transmitter is OFF & USB-C Charging Mode active */

typedef struct {
    uint16_t tx_bat_mv;       /* Main transmitter battery voltage (mV) from PC0 */
    uint8_t  hw_flags;        /* TYVOR_HW_FLAG_* bitmask */
    int16_t  gps_alt_m;       /* Drone GPS altitude (m) from CRSF 0x02 */
    int8_t   trims[4];        /* Physical trims T1..T4 (-100..+100) */
    int16_t  imu_pitch_deg;   /* LSM6DS3TR-C pitch angle (deg) */
    int16_t  imu_roll_deg;    /* LSM6DS3TR-C roll angle (deg) */
    uint8_t  valid;           /* 1 once at least one packet received */
} tyvor_ext_hw_t;

static inline size_t tyvor_ext_encode_ch_cfg(uint8_t ch, uint8_t rev, int8_t subtrim,
                                             uint8_t min_pct, uint8_t max_pct, uint8_t out[8]) {
    if (!out || ch >= 10u) return 0u;
    out[0] = TYVOR_EXT_MAGIC0;
    out[1] = TYVOR_EXT_CFG_MAGIC1;
    out[2] = TYVOR_EXT_CFG_CH;
    out[3] = ch;
    out[4] = rev ? 1u : 0u;
    out[5] = (uint8_t)subtrim;
    out[6] = min_pct;
    out[7] = max_pct;
    return 8u;
}

static inline size_t tyvor_ext_encode_model_cfg(uint8_t model_idx, uint8_t mixer_type, uint8_t out[5]) {
    if (!out) return 0u;
    out[0] = TYVOR_EXT_MAGIC0;
    out[1] = TYVOR_EXT_CFG_MAGIC1;
    out[2] = TYVOR_EXT_CFG_MODEL;
    out[3] = (uint8_t)(model_idx & 0x0Fu);
    out[4] = (uint8_t)(mixer_type & 0x03u);
    return 5u;
}

static inline size_t tyvor_ext_encode_hw(const tyvor_ext_hw_t *hw, uint8_t out[TYVOR_EXT_HW_LEN]) {
    if (!hw || !out) return 0u;
    out[0]  = TYVOR_EXT_MAGIC0;
    out[1]  = TYVOR_EXT_HW_MAGIC1;
    out[2]  = TYVOR_EXT_HW_VER;
    out[3]  = (uint8_t)(hw->tx_bat_mv & 0xFFu);
    out[4]  = (uint8_t)((hw->tx_bat_mv >> 8) & 0xFFu);
    out[5]  = hw->hw_flags;
    out[6]  = (uint8_t)((uint16_t)hw->gps_alt_m & 0xFFu);
    out[7]  = (uint8_t)(((uint16_t)hw->gps_alt_m >> 8) & 0xFFu);
    out[8]  = (uint8_t)hw->trims[0];
    out[9]  = (uint8_t)hw->trims[1];
    out[10] = (uint8_t)hw->trims[2];
    out[11] = (uint8_t)hw->trims[3];
    out[12] = (uint8_t)((uint16_t)hw->imu_pitch_deg & 0xFFu);
    out[13] = (uint8_t)(((uint16_t)hw->imu_pitch_deg >> 8) & 0xFFu);
    out[14] = (uint8_t)((uint16_t)hw->imu_roll_deg & 0xFFu);
    out[15] = (uint8_t)(((uint16_t)hw->imu_roll_deg >> 8) & 0xFFu);
    return TYVOR_EXT_HW_LEN;
}

static inline int tyvor_ext_decode_hw(const uint8_t *buf, size_t len, tyvor_ext_hw_t *out) {
    if (!buf || !out || len < TYVOR_EXT_HW_LEN) return -1;
    if (buf[0] != TYVOR_EXT_MAGIC0 || buf[1] != TYVOR_EXT_HW_MAGIC1 || buf[2] != TYVOR_EXT_HW_VER) return -1;
    out->tx_bat_mv     = (uint16_t)((uint16_t)buf[3] | ((uint16_t)buf[4] << 8));
    out->hw_flags      = buf[5];
    out->gps_alt_m     = (int16_t)((uint16_t)buf[6] | ((uint16_t)buf[7] << 8));
    out->trims[0]      = (int8_t)buf[8];
    out->trims[1]      = (int8_t)buf[9];
    out->trims[2]      = (int8_t)buf[10];
    out->trims[3]      = (int8_t)buf[11];
    out->imu_pitch_deg = (int16_t)((uint16_t)buf[12] | ((uint16_t)buf[13] << 8));
    out->imu_roll_deg  = (int16_t)((uint16_t)buf[14] | ((uint16_t)buf[15] << 8));
    out->valid         = 1u;
    return 0;
}

#endif /* TYVOR_EXT_WIRE_H */
