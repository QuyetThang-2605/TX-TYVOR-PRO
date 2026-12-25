#ifndef TYVOR_SD_SPI_H
#define TYVOR_SD_SPI_H

#include "stm32f4xx_hal.h"
#include <stdint.h>

/* saolalink v1 / MAIN MCU SD Card Pinout (SPI2) */
#define TYVOR_SD_CS_PORT      GPIOB
#define TYVOR_SD_CS_PIN       GPIO_PIN_12
#define TYVOR_SD_SCK_PORT     GPIOB
#define TYVOR_SD_SCK_PIN      GPIO_PIN_13
#define TYVOR_SD_MISO_PORT    GPIOB
#define TYVOR_SD_MISO_PIN     GPIO_PIN_14
#define TYVOR_SD_MOSI_PORT    GPIOB
#define TYVOR_SD_MOSI_PIN     GPIO_PIN_15
#define TYVOR_SD_DET_PORT     GPIOD
#define TYVOR_SD_DET_PIN      GPIO_PIN_9   /* Active-LOW: 0 = Card Inserted */

typedef enum {
    TYVOR_SD_STATE_ABSENT = 0,
    TYVOR_SD_STATE_READY  = 1,
    TYVOR_SD_STATE_ERROR  = 2
} tyvor_sd_state_t;

typedef struct {
    uint8_t  state;        /* tyvor_sd_state_t */
    uint8_t  detected;     /* 1 if PD9 == LOW */
    uint8_t  sdhc;         /* 1 if SDHC/SDXC (block addressing), 0 if SDSC */
    uint8_t  mbr_ok;       /* 1 if sector 0 ends with 0x55 0xAA */
    uint8_t  err_code;     /* 0=OK, 1=CMD0, 2=CMD8, 3=ACMD41, 4=CMD58, 5=READ0 */
    uint32_t capacity_mb;  /* Parsed from CSD (MB) */
    uint32_t init_count;   /* Number of successful mounts */
} tyvor_sd_info_t;

extern volatile tyvor_sd_info_t g_tyvor_sd_info;

void tyvor_sd_init_gpio_spi(void);
int  tyvor_sd_card_inserted(void);
int  tyvor_sd_mount(void);
int  tyvor_sd_read_block(uint32_t lba, uint8_t buf[512]);
int  tyvor_sd_write_block(uint32_t lba, const uint8_t buf[512]);
void tyvor_sd_poll(uint64_t now_ms, int allow_mount);

#endif /* TYVOR_SD_SPI_H */
