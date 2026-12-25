#ifndef TYVOR_FLASH_STORE_H
#define TYVOR_FLASH_STORE_H

#include <stdint.h>

/* Persistent non-volatile calibration & trim storage in STM32F407VET6 Flash Sector 7
 * (0x08060000 - 0x0807FFFF, 128 KiB, well above firmware .text). */
#define TYVOR_NV_FLASH_ADDR   0x08060000UL
#define TYVOR_NV_FLASH_SECTOR FLASH_SECTOR_7
#define TYVOR_NV_MAGIC        0x54565032UL /* "TVP2" */
#define TYVOR_NV_VERSION      1u

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t reserved;
    int32_t  min_cal[4];
    int32_t  center_cal[4];
    int32_t  max_cal[4];
    int8_t   trims[4];
    uint32_t crc;
} tyvor_stm32_nv_t;

/* Returns 0 if valid calibration/trims loaded from Flash, -1 if blank/corrupt */
int tyvor_flash_store_load(tyvor_stm32_nv_t *out);

/* Erases Sector 7 and writes nv struct with CRC32. Returns 0 on success.
 * Call ONLY when disarmed / safe (Sector 7 erase stalls Flash reads briefly). */
int tyvor_flash_store_save(const tyvor_stm32_nv_t *nv);

#endif /* TYVOR_FLASH_STORE_H */
