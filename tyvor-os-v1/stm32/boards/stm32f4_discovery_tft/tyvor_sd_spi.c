#include "tyvor_sd_spi.h"
#include <string.h>

volatile tyvor_sd_info_t g_tyvor_sd_info;
static SPI_HandleTypeDef sd_hspi2;
static uint8_t sd_spi_inited = 0;

static inline void sd_cs_high(void) {
    TYVOR_SD_CS_PORT->BSRR = TYVOR_SD_CS_PIN;
}

static inline void sd_cs_low(void) {
    TYVOR_SD_CS_PORT->BSRR = (uint32_t)TYVOR_SD_CS_PIN << 16;
}

static void sd_set_prescaler(uint32_t prescaler) {
    if (!sd_spi_inited) return;
    __HAL_SPI_DISABLE(&sd_hspi2);
    MODIFY_REG(sd_hspi2.Instance->CR1, SPI_CR1_BR, prescaler);
    __HAL_SPI_ENABLE(&sd_hspi2);
}

static uint8_t sd_xfer(uint8_t tx) {
    uint8_t rx = 0xFFu;
    (void)HAL_SPI_TransmitReceive(&sd_hspi2, &tx, &rx, 1u, 10u);
    return rx;
}

static void sd_deselect(void) {
    sd_cs_high();
    (void)sd_xfer(0xFFu);
}

static int sd_wait_ready(uint32_t timeout_ms) {
    uint32_t start = HAL_GetTick();
    do {
        if (sd_xfer(0xFFu) == 0xFFu) return 0;
    } while ((HAL_GetTick() - start) < timeout_ms);
    return -1;
}

static int sd_select(void) {
    sd_cs_low();
    (void)sd_xfer(0xFFu);
    if (sd_wait_ready(50u) == 0) return 0;
    sd_deselect();
    return -1;
}

static uint8_t sd_send_cmd(uint8_t cmd, uint32_t arg, uint8_t crc) {
    if (cmd != 0u) {
        sd_deselect();
        if (sd_select() != 0) return 0xFFu;
    } else {
        sd_cs_low();
    }

    uint8_t frame[6] = {
        (uint8_t)(0x40u | (cmd & 0x3Fu)),
        (uint8_t)(arg >> 24),
        (uint8_t)(arg >> 16),
        (uint8_t)(arg >> 8),
        (uint8_t)(arg),
        (uint8_t)(crc | 0x01u)
    };
    for (int i = 0; i < 6; ++i) {
        (void)sd_xfer(frame[i]);
    }

    uint8_t r1 = 0xFFu;
    for (int i = 0; i < 16; ++i) {
        r1 = sd_xfer(0xFFu);
        if ((r1 & 0x80u) == 0u) break;
    }
    return r1;
}

static int sd_recv_data_block(uint8_t *buf, uint32_t len) {
    uint32_t start = HAL_GetTick();
    uint8_t token = 0xFFu;
    do {
        token = sd_xfer(0xFFu);
        if (token != 0xFFu) break;
    } while ((HAL_GetTick() - start) < 100u);

    if (token != 0xFEu) return -1;

    for (uint32_t i = 0; i < len; ++i) {
        buf[i] = sd_xfer(0xFFu);
    }
    /* Discard 16-bit CRC */
    (void)sd_xfer(0xFFu);
    (void)sd_xfer(0xFFu);
    return 0;
}

void tyvor_sd_init_gpio_spi(void) {
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_GPIOD_CLK_ENABLE();
    __HAL_RCC_SPI2_CLK_ENABLE();

    GPIO_InitTypeDef g = {0};

    /* SD_DETECT_N (PD9): Input with Pull-Up (Active-LOW when card inserted) */
    g.Pin = TYVOR_SD_DET_PIN;
    g.Mode = GPIO_MODE_INPUT;
    g.Pull = GPIO_PULLUP;
    HAL_GPIO_Init(TYVOR_SD_DET_PORT, &g);

    /* SD_CS (PB12): Output Push-Pull, idle HIGH */
    g.Pin = TYVOR_SD_CS_PIN;
    g.Mode = GPIO_MODE_OUTPUT_PP;
    g.Pull = GPIO_NOPULL;
    g.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    HAL_GPIO_Init(TYVOR_SD_CS_PORT, &g);
    sd_cs_high();

    /* SPI2: PB13 (SCK), PB14 (MISO), PB15 (MOSI) AF5 */
    g.Pin = TYVOR_SD_SCK_PIN | TYVOR_SD_MISO_PIN | TYVOR_SD_MOSI_PIN;
    g.Mode = GPIO_MODE_AF_PP;
    g.Pull = GPIO_PULLUP;
    g.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    g.Alternate = GPIO_AF5_SPI2;
    HAL_GPIO_Init(GPIOB, &g);

    sd_hspi2.Instance = SPI2;
    sd_hspi2.Init.Mode = SPI_MODE_MASTER;
    sd_hspi2.Init.Direction = SPI_DIRECTION_2LINES;
    sd_hspi2.Init.DataSize = SPI_DATASIZE_8BIT;
    sd_hspi2.Init.CLKPolarity = SPI_POLARITY_LOW;
    sd_hspi2.Init.CLKPhase = SPI_PHASE_1EDGE;
    sd_hspi2.Init.NSS = SPI_NSS_SOFT;
    sd_hspi2.Init.BaudRatePrescaler = SPI_BAUDRATEPRESCALER_128; /* 42MHz / 128 = 328 kHz */
    sd_hspi2.Init.FirstBit = SPI_FIRSTBIT_MSB;
    sd_hspi2.Init.TIMode = SPI_TIMODE_DISABLE;
    sd_hspi2.Init.CRCCalculation = SPI_CRCCALCULATION_DISABLE;
    sd_hspi2.Init.CRCPolynomial = 7u;
    if (HAL_SPI_Init(&sd_hspi2) == HAL_OK) {
        sd_spi_inited = 1;
    }

    memset((void *)&g_tyvor_sd_info, 0, sizeof(g_tyvor_sd_info));
}

int tyvor_sd_card_inserted(void) {
    return (HAL_GPIO_ReadPin(TYVOR_SD_DET_PORT, TYVOR_SD_DET_PIN) == GPIO_PIN_RESET) ? 1 : 0;
}

static uint32_t sd_read_capacity_mb(void) {
    uint8_t csd[16];
    if (sd_send_cmd(9u, 0u, 0xFFu) != 0x00u) {
        sd_deselect();
        return 0u;
    }
    int ok = sd_recv_data_block(csd, 16u);
    sd_deselect();
    if (ok != 0) return 0u;

    uint8_t csd_ver = (uint8_t)((csd[0] >> 6) & 0x03u);
    if (csd_ver == 1u) {
        /* CSD v2.0 (SDHC/SDXC): capacity = (C_SIZE + 1) * 512 KiB */
        uint32_t c_size = ((uint32_t)(csd[7] & 0x3Fu) << 16) |
                          ((uint32_t)csd[8] << 8) |
                          (uint32_t)csd[9];
        return (c_size + 1u) / 2u; /* MB */
    } else if (csd_ver == 0u) {
        /* CSD v1.0 (SDSC) */
        uint32_t c_size = ((uint32_t)(csd[6] & 0x03u) << 10) |
                          ((uint32_t)csd[7] << 2) |
                          ((uint32_t)(csd[8] >> 6) & 0x03u);
        uint32_t c_mult = ((uint32_t)(csd[9] & 0x03u) << 1) |
                          ((uint32_t)(csd[10] >> 7) & 0x01u);
        uint32_t read_bl = (uint32_t)(csd[5] & 0x0Fu);
        uint64_t bytes = (uint64_t)(c_size + 1u) << (c_mult + 2u + read_bl);
        return (uint32_t)(bytes / (1024ULL * 1024ULL));
    }
    return 0u;
}

int tyvor_sd_read_block(uint32_t lba, uint8_t buf[512]) {
    if (!sd_spi_inited || !buf) return -1;
    uint32_t addr = g_tyvor_sd_info.sdhc ? lba : (lba * 512u);
    if (sd_send_cmd(17u, addr, 0xFFu) != 0x00u) {
        sd_deselect();
        return -1;
    }
    int ret = sd_recv_data_block(buf, 512u);
    sd_deselect();
    return ret;
}

int tyvor_sd_write_block(uint32_t lba, const uint8_t buf[512]) {
    if (!sd_spi_inited || !buf || g_tyvor_sd_info.state != TYVOR_SD_STATE_READY) return -1;
    uint32_t addr = g_tyvor_sd_info.sdhc ? lba : (lba * 512u);
    if (sd_send_cmd(24u, addr, 0xFFu) != 0x00u) {
        sd_deselect();
        return -1;
    }
    (void)sd_xfer(0xFFu);
    (void)sd_xfer(0xFEu); /* Start block token */
    for (uint32_t i = 0; i < 512u; ++i) {
        (void)sd_xfer(buf[i]);
    }
    (void)sd_xfer(0xFFu); /* Dummy CRC */
    (void)sd_xfer(0xFFu);

    uint8_t resp = sd_xfer(0xFFu);
    if ((resp & 0x1Fu) != 0x05u) {
        sd_deselect();
        return -2;
    }
    int ret = sd_wait_ready(200u);
    sd_deselect();
    return ret;
}

int tyvor_sd_mount(void) {
    if (!sd_spi_inited) return -1;

    g_tyvor_sd_info.state = TYVOR_SD_STATE_ABSENT;
    g_tyvor_sd_info.sdhc = 0;
    g_tyvor_sd_info.mbr_ok = 0;
    g_tyvor_sd_info.capacity_mb = 0;
    g_tyvor_sd_info.err_code = 0;

    /* 1. Slow init clock (328 kHz) + 80 dummy clocks with CS HIGH */
    sd_set_prescaler(SPI_BAUDRATEPRESCALER_128);
    sd_cs_high();
    for (int i = 0; i < 12; ++i) {
        (void)sd_xfer(0xFFu);
    }

    /* 2. CMD0: Enter SPI Idle State */
    uint8_t r1 = 0xFFu;
    for (int retry = 0; retry < 5; ++retry) {
        r1 = sd_send_cmd(0u, 0u, 0x95u);
        sd_deselect();
        if (r1 == 0x01u) break;
    }
    if (r1 != 0x01u) {
        g_tyvor_sd_info.state = TYVOR_SD_STATE_ERROR;
        g_tyvor_sd_info.err_code = 1u;
        return -1;
    }

    /* 3. CMD8: Check SD v2.0 voltage range (2.7-3.6V, check pattern 0xAA) */
    uint8_t is_v2 = 0;
    r1 = sd_send_cmd(8u, 0x000001AAu, 0x87u);
    if (r1 == 0x01u) {
        uint8_t ocr[4];
        for (int i = 0; i < 4; ++i) ocr[i] = sd_xfer(0xFFu);
        sd_deselect();
        if (ocr[2] == 0x01u && ocr[3] == 0xAAu) {
            is_v2 = 1;
        } else {
            g_tyvor_sd_info.state = TYVOR_SD_STATE_ERROR;
            g_tyvor_sd_info.err_code = 2u;
            return -2;
        }
    } else {
        sd_deselect();
    }

    /* 4. ACMD41: Initialize card (bounded to 300ms so IWDG never trips) */
    uint32_t start = HAL_GetTick();
    uint32_t acmd_arg = is_v2 ? 0x40000000u : 0x00000000u;
    do {
        (void)sd_send_cmd(55u, 0u, 0x65u);
        sd_deselect();
        r1 = sd_send_cmd(41u, acmd_arg, is_v2 ? 0x77u : 0xE5u);
        sd_deselect();
        if (r1 == 0x00u) break;
    } while ((HAL_GetTick() - start) < 300u);

    if (r1 != 0x00u) {
        g_tyvor_sd_info.state = TYVOR_SD_STATE_ERROR;
        g_tyvor_sd_info.err_code = 3u;
        return -3;
    }

    /* 5. CMD58: Read OCR to check CCS (SDHC/SDXC) */
    if (is_v2) {
        r1 = sd_send_cmd(58u, 0u, 0xFDu);
        if (r1 != 0x00u) {
            sd_deselect();
            g_tyvor_sd_info.state = TYVOR_SD_STATE_ERROR;
            g_tyvor_sd_info.err_code = 4u;
            return -4;
        }
        uint8_t ocr[4];
        for (int i = 0; i < 4; ++i) ocr[i] = sd_xfer(0xFFu);
        sd_deselect();
        if (ocr[0] & 0x40u) {
            g_tyvor_sd_info.sdhc = 1u;
        }
    }
    if (!g_tyvor_sd_info.sdhc) {
        /* Force 512-byte block length for SDSC */
        (void)sd_send_cmd(16u, 512u, 0xFFu);
        sd_deselect();
    }

    /* 6. Switch SPI2 to fast operating speed (42 MHz / 4 = 10.5 MHz) */
    sd_set_prescaler(SPI_BAUDRATEPRESCALER_4);

    /* 7. Read CSD capacity + verify Sector 0 read */
    g_tyvor_sd_info.capacity_mb = sd_read_capacity_mb();
    uint8_t sec0[512];
    if (tyvor_sd_read_block(0u, sec0) != 0) {
        g_tyvor_sd_info.state = TYVOR_SD_STATE_ERROR;
        g_tyvor_sd_info.err_code = 5u;
        return -5;
    }
    g_tyvor_sd_info.mbr_ok = (sec0[510] == 0x55u && sec0[511] == 0xAAu) ? 1u : 0u;
    g_tyvor_sd_info.state = TYVOR_SD_STATE_READY;
    g_tyvor_sd_info.init_count++;
    return 0;
}

void tyvor_sd_poll(uint64_t now_ms, int allow_mount) {
    static uint64_t next_poll_ms = 0;
    static uint64_t next_retry_ms = 0;
    static uint8_t  fail_streak = 0;

    if (now_ms < next_poll_ms) return;
    next_poll_ms = now_ms + 250u;

    int ins = tyvor_sd_card_inserted();
    g_tyvor_sd_info.detected = (uint8_t)ins;

    if (!ins) {
        fail_streak = 0;
        if (g_tyvor_sd_info.state != TYVOR_SD_STATE_ABSENT) {
            g_tyvor_sd_info.state = TYVOR_SD_STATE_ABSENT;
            g_tyvor_sd_info.sdhc = 0;
            g_tyvor_sd_info.mbr_ok = 0;
            g_tyvor_sd_info.capacity_mb = 0;
            g_tyvor_sd_info.err_code = 0;
        }
        return;
    }

    /* Never execute blocking SD mount/ACMD41 while aircraft is armed or throttle is active */
    if (!allow_mount) return;

    if (g_tyvor_sd_info.state == TYVOR_SD_STATE_ABSENT ||
        (g_tyvor_sd_info.state == TYVOR_SD_STATE_ERROR && now_ms >= next_retry_ms)) {
        if (tyvor_sd_mount() != 0) {
            if (fail_streak < 10u) ++fail_streak;
            uint32_t backoff = (fail_streak >= 3u) ? 5000u : 2000u;
            next_retry_ms = now_ms + backoff;
        } else {
            fail_streak = 0;
        }
    }
}
