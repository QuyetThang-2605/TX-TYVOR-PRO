#include "tyvor_flash_store.h"
#include "stm32f4xx_hal.h"
#include <string.h>

static uint32_t nv_crc32(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFUL;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            if (crc & 1u) crc = (crc >> 1) ^ 0xEDB88320UL;
            else crc >>= 1;
        }
    }
    return ~crc;
}

int tyvor_flash_store_load(tyvor_stm32_nv_t *out) {
    if (!out) return -1;
    const tyvor_stm32_nv_t *flash_ptr = (const tyvor_stm32_nv_t *)TYVOR_NV_FLASH_ADDR;
    tyvor_stm32_nv_t tmp;
    memcpy(&tmp, flash_ptr, sizeof(tmp));

    if (tmp.magic != TYVOR_NV_MAGIC || tmp.version != TYVOR_NV_VERSION) {
        return -1;
    }
    uint32_t expected = nv_crc32((const uint8_t *)&tmp, sizeof(tmp) - sizeof(uint32_t));
    if (tmp.crc != expected) {
        return -1;
    }
    /* Sanity-check calibration bounds */
    for (int i = 0; i < 4; ++i) {
        if (tmp.min_cal[i] < 0 || tmp.max_cal[i] > 4095 ||
            tmp.max_cal[i] - tmp.min_cal[i] < 200 ||
            tmp.center_cal[i] < tmp.min_cal[i] || tmp.center_cal[i] > tmp.max_cal[i]) {
            return -1;
        }
        if (tmp.trims[i] < -100) tmp.trims[i] = -100;
        if (tmp.trims[i] > 100)  tmp.trims[i] = 100;
    }
    *out = tmp;
    return 0;
}

int tyvor_flash_store_save(const tyvor_stm32_nv_t *nv) {
    if (!nv) return -1;
    tyvor_stm32_nv_t copy = *nv;
    copy.magic = TYVOR_NV_MAGIC;
    copy.version = TYVOR_NV_VERSION;
    copy.reserved = 0u;
    copy.crc = nv_crc32((const uint8_t *)&copy, sizeof(copy) - sizeof(uint32_t));

    /* Skip erase/write if Flash already holds identical contents */
    const tyvor_stm32_nv_t *flash_ptr = (const tyvor_stm32_nv_t *)TYVOR_NV_FLASH_ADDR;
    if (memcmp(flash_ptr, &copy, sizeof(copy)) == 0) {
        return 0;
    }

    if (HAL_FLASH_Unlock() != HAL_OK) return -1;

    FLASH_EraseInitTypeDef erase = {0};
    erase.TypeErase    = FLASH_TYPEERASE_SECTORS;
    erase.VoltageRange = FLASH_VOLTAGE_RANGE_3;
    erase.Sector       = TYVOR_NV_FLASH_SECTOR;
    erase.NbSectors    = 1u;
    uint32_t sector_err = 0u;

    if (HAL_FLASHEx_Erase(&erase, &sector_err) != HAL_OK) {
        HAL_FLASH_Lock();
        return -2;
    }

    const uint32_t *words = (const uint32_t *)&copy;
    size_t word_count = (sizeof(copy) + 3u) / 4u;
    for (size_t i = 0; i < word_count; ++i) {
        uint32_t addr = (uint32_t)TYVOR_NV_FLASH_ADDR + (uint32_t)(i * 4u);
        if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, addr, words[i]) != HAL_OK) {
            HAL_FLASH_Lock();
            return -3;
        }
    }

    HAL_FLASH_Lock();
    return (memcmp(flash_ptr, &copy, sizeof(copy)) == 0) ? 0 : -4;
}
