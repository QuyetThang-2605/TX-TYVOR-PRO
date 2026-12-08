#include "stm32f4xx_hal.h"
#include "discovery_demo.h"
#include "tyvor_core_bridge.h"
#include "tyvor_ui_endpoint.h"
#include "tyvor_bench_transport.h"
#include "tyvor_async_tx.h"
#include "tyvor_crsf.h"
#include "tyvor_sd_spi.h"
#include "ui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * PIN MAPPING — saolalink v1 / MAIN MCU (STM32F407VETx, 12MHz HSE, No SD)
 * ============================================================================
 *  - HSE Crystal:   PH0/PH1 = 12 MHz (PLL: M=6, N=168, P=2 -> 168 MHz, Q=7 -> 48 MHz)
 *  - POWER_HOLD:    PD0 (Output HIGH immediately on boot), BTN_POWER = PD1
 *  - HEARTBEAT LED: PE1 (Output PP, 1 Hz blink)
 *  - Gimbals ADC1:  PA0=R_V(Pitch), PA1=R_H(Roll), PA2=L_V(Thr), PA3=L_H(Yaw)
 *  - Pots & Bat:    PB0=POT_S1(IN8), PA6=POT_S2(IN6), PC0=MAIN_BAT_SENSE(IN10)
 *  - Switches:      SA=PC13, SB=PE15(L)/PA5(H), SC=PE0(L)/PD11(H),
 *                   SD=PE8, SE=PE7, SF=PA10
 *  - INT RF (ELRS): USART1 PB6(TX)/PB7(RX) @ 420kbps, PB1=BOOT(H), PC4=PWR_EN(H)
 *  - EXT RF:        USART6 PC6(TX)/PC7(RX) @ 420kbps, PD8=EXT_RF_EN(H)
 *  - AUX/HMI UART:  USART3 PB10(AUX_TX)/PB11(AUX_RX) @ 460800 8N1 (Protocol v2)
 *  - Haptic/Audio:  PB3=HAPTIC_MOTOR_CTRL(LOW), PE12=AUDIO_AMP_MUTE(LOW)
 *  - SD Card:       Not populated (PB12..PB15, PD9 left High-Z)
 * ========================================================================== */

#define HEARTBEAT_PORT  GPIOE
#define HEARTBEAT_PIN   GPIO_PIN_1
#define PWR_HOLD_PORT   GPIOD
#define PWR_HOLD_PIN    GPIO_PIN_0

#define TFT_CS_PORT     GPIOA
#define TFT_CS_PIN      GPIO_PIN_15
#define TFT_RST_PORT    GPIOD
#define TFT_RST_PIN     GPIO_PIN_12
#define TFT_DC_PORT     GPIOC
#define TFT_DC_PIN      GPIO_PIN_11
#define TFT_LED_PORT    GPIOD
#define TFT_LED_PIN     GPIO_PIN_10

#define TOUCH_CLK_PORT  GPIOB
#define TOUCH_CLK_PIN   GPIO_PIN_10
#define TOUCH_CS_PORT   GPIOE
#define TOUCH_CS_PIN    GPIO_PIN_15
#define TOUCH_DIN_PORT  GPIOE
#define TOUCH_DIN_PIN   GPIO_PIN_14
#define TOUCH_DO_PORT   GPIOB
#define TOUCH_DO_PIN    GPIO_PIN_13
#define TOUCH_IRQ_PORT  GPIOE
#define TOUCH_IRQ_PIN   GPIO_PIN_12

void _init(void) {}
void _fini(void) {}

/* Place the 20 KiB LVGL partial draw buffer in CCMRAM (64 KiB available) */
static discovery_demo_t tyvor_discovery_demo_inst;
#define tyvor_discovery_demo tyvor_discovery_demo_inst
volatile uint32_t tyvor_tft_diag[32];
static SPI_HandleTypeDef hspi2;
static ADC_HandleTypeDef hadc1;
static UART_HandleTypeDef huart1;
static UART_HandleTypeDef huart3;
static UART_HandleTypeDef huart6;
static IWDG_HandleTypeDef hiwdg;

/* UART2 + Local Protocol v2 Dual-MCU Bridge State */
static tyvor_core_bridge_t uart_bridge;
static tyvor_ui_endpoint_t ui_endpoint;
static tyvor_bench_transport_t uart_transport;
static tyvor_async_tx_t tx_queue;
static uint8_t rx_ring[256];
static volatile uint16_t rx_head, rx_tail;
static volatile int rx_loss;
static const uint8_t *tx_bytes;
static volatile uint16_t tx_index, tx_length;
static volatile int tx_busy;

void SysTick_Handler(void) {
    HAL_IncTick();
}

static uint64_t board_millis(void) {
    static uint32_t prev;
    static uint64_t high;
    uint32_t now = HAL_GetTick();
    if (now < prev) high += UINT64_C(1) << 32;
    prev = now;
    return high + now;
}

static uint32_t lvgl_tick_cb(void) {
    return HAL_GetTick();
}

static uint64_t ui_micros_cb(void *ctx) {
    (void)ctx;
    uint32_t ms = HAL_GetTick();
    uint32_t cyc = DWT->CYCCNT;
    uint32_t mhz = SystemCoreClock / 1000000u;
    if (!mhz) mhz = 168u;
    return (uint64_t)ms * 1000u + (cyc / mhz) % 1000u;
}

/* ============================================================================
 * DETERMINISTIC GPIO BIT-BANG SPI ILI9341 DISPLAY DRIVER (320x240 Landscape)
 * Note: Auto-scanner detected TFT SCK is soldered to PE13 and T_DO to PB13.
 * ========================================================================== */
#define TFT_SCK_PORT    GPIOE
#define TFT_SCK_PIN     GPIO_PIN_13
#define TFT_MISO_PORT   GPIOB
#define TFT_MISO_PIN    GPIO_PIN_14
#define TFT_MOSI_PORT   GPIOB
#define TFT_MOSI_PIN    GPIO_PIN_15

static void service_core_and_uart(void);

static inline void tft_pin_delay(void) {
    for (volatile unsigned i = 0; i < 8; ++i) __NOP();
}

static inline void spi_bb_write_byte(uint8_t b) {
    for (int i = 7; i >= 0; --i) {
        if (b & (1u << i)) {
            TFT_MOSI_PORT->BSRR = TFT_MOSI_PIN;
        } else {
            TFT_MOSI_PORT->BSRR = (uint32_t)TFT_MOSI_PIN << 16;
        }
        TFT_SCK_PORT->BSRR = (uint32_t)TFT_SCK_PIN << 16;
        __NOP(); __NOP();
        TFT_SCK_PORT->BSRR = TFT_SCK_PIN;
        __NOP(); __NOP();
    }
    TFT_SCK_PORT->BSRR = (uint32_t)TFT_SCK_PIN << 16;
}

static void ili9341_cmd(uint8_t cmd) {
    TFT_DC_PORT->BSRR = (uint32_t)TFT_DC_PIN << 16; /* DC = 0 */
    TFT_CS_PORT->BSRR = (uint32_t)TFT_CS_PIN << 16; /* CS = 0 */
    tft_pin_delay();
    spi_bb_write_byte(cmd);
    tft_pin_delay();
    TFT_CS_PORT->BSRR = TFT_CS_PIN;                 /* CS = 1 */
    tft_pin_delay();
}

static void ili9341_data(const uint8_t *data, size_t len) {
    if (!len) return;
    TFT_DC_PORT->BSRR = TFT_DC_PIN;                 /* DC = 1 */
    TFT_CS_PORT->BSRR = (uint32_t)TFT_CS_PIN << 16; /* CS = 0 */
    tft_pin_delay();
    for (size_t i = 0; i < len; ++i) {
        spi_bb_write_byte(data[i]);
    }
    tft_pin_delay();
    TFT_CS_PORT->BSRR = TFT_CS_PIN;                 /* CS = 1 */
    tft_pin_delay();
}

/* Read register testing both MISO (PB14) and bidirectional SDA (PB15) */
static void ili9341_read_reg_dual(uint8_t reg, unsigned bits, uint32_t pull,
                                  uint32_t *out_miso, uint32_t *out_sda) {
    GPIO_InitTypeDef g = {0};
    g.Pin = TFT_MISO_PIN;
    g.Mode = GPIO_MODE_INPUT;
    g.Pull = pull;
    g.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    HAL_GPIO_Init(TFT_MISO_PORT, &g);

    TFT_DC_PORT->BSRR = (uint32_t)TFT_DC_PIN << 16; /* DC = 0 */
    TFT_CS_PORT->BSRR = (uint32_t)TFT_CS_PIN << 16; /* CS = 0 */
    tft_pin_delay();
    spi_bb_write_byte(reg);
    TFT_DC_PORT->BSRR = TFT_DC_PIN;                 /* DC = 1 */

    /* Switch MOSI (PB15) to input as well in case panel uses bidirectional SDA */
    g.Pin = TFT_MOSI_PIN;
    HAL_GPIO_Init(TFT_MOSI_PORT, &g);
    tft_pin_delay();

    uint32_t v_miso = 0, v_sda = 0;
    for (unsigned i = 0; i < bits; ++i) {
        TFT_SCK_PORT->BSRR = (uint32_t)TFT_SCK_PIN << 16;
        tft_pin_delay();
        TFT_SCK_PORT->BSRR = TFT_SCK_PIN;
        tft_pin_delay();
        v_miso = (v_miso << 1) | ((TFT_MISO_PORT->IDR & TFT_MISO_PIN) ? 1u : 0u);
        v_sda  = (v_sda  << 1) | ((TFT_MOSI_PORT->IDR & TFT_MOSI_PIN) ? 1u : 0u);
    }
    TFT_SCK_PORT->BSRR = (uint32_t)TFT_SCK_PIN << 16;
    TFT_CS_PORT->BSRR = TFT_CS_PIN;                 /* CS = 1 */

    /* Restore MOSI (PB15) to output */
    g.Pin = TFT_MOSI_PIN;
    g.Mode = GPIO_MODE_OUTPUT_PP;
    g.Pull = GPIO_NOPULL;
    HAL_GPIO_Init(TFT_MOSI_PORT, &g);
    *out_miso = v_miso;
    *out_sda  = v_sda;
}

static uint16_t xpt2046_xfer(uint8_t cmd);

static void ili9341_read_diag(void) {
    uint32_t m0, s0, m1, s1;
    ili9341_read_reg_dual(0x09, 32, GPIO_PULLDOWN, &m0, &s0);
    ili9341_read_reg_dual(0x09, 32, GPIO_PULLUP,   &m1, &s1);
    tyvor_tft_diag[0] = m0; /* MISO with PULLDOWN (if >0, MISO is driven HIGH!) */
    tyvor_tft_diag[1] = s0; /* SDA  with PULLDOWN (if >0, SDA  is driven HIGH!) */
    tyvor_tft_diag[2] = m1; /* MISO with PULLUP   (if <0xFFFFFFFF, MISO is driven LOW!) */
    tyvor_tft_diag[3] = s1; /* SDA  with PULLUP   (if <0xFFFFFFFF, SDA  is driven LOW!) */

    ili9341_read_reg_dual(0x0A, 16, GPIO_PULLDOWN, &m0, &s0);
    ili9341_read_reg_dual(0x0A, 16, GPIO_PULLUP,   &m1, &s1);
    tyvor_tft_diag[4] = (m0 << 16) | (s0 & 0xFFFFu);
    tyvor_tft_diag[5] = (m1 << 16) | (s1 & 0xFFFFu);

    /* Probe XPT2046 on remapped TOUCH_DO (PB13) with PULLDOWN then PULLUP */
    GPIO_InitTypeDef g = {0};
    g.Pin = TOUCH_DO_PIN;
    g.Mode = GPIO_MODE_INPUT;
    g.Speed = GPIO_SPEED_FREQ_HIGH;
    g.Pull = GPIO_PULLDOWN;
    HAL_GPIO_Init(TOUCH_DO_PORT, &g);
    TOUCH_CS_PORT->BSRR = (uint32_t)TOUCH_CS_PIN << 16;
    for (volatile unsigned i = 0; i < 48; ++i) __NOP();
    uint16_t t0_pd = xpt2046_xfer(0x84);
    uint16_t t1_pd = xpt2046_xfer(0xF4);
    TOUCH_CS_PORT->BSRR = TOUCH_CS_PIN;
    tyvor_tft_diag[6] = ((uint32_t)t0_pd << 16) | t1_pd;

    g.Pull = GPIO_PULLUP;
    HAL_GPIO_Init(TOUCH_DO_PORT, &g);
    TOUCH_CS_PORT->BSRR = (uint32_t)TOUCH_CS_PIN << 16;
    for (volatile unsigned i = 0; i < 48; ++i) __NOP();
    uint16_t t0_pu = xpt2046_xfer(0x84);
    uint16_t t1_pu = xpt2046_xfer(0xF4);
    TOUCH_CS_PORT->BSRR = TOUCH_CS_PIN;
    tyvor_tft_diag[7] = ((uint32_t)t0_pu << 16) | t1_pu;
}

static void scan_all_pinouts(void) {
    static const struct { GPIO_TypeDef *port; uint16_t pin; } cand[10] = {
        {GPIOB, GPIO_PIN_12}, /* 0: PB12 (expected CS)    */
        {GPIOD, GPIO_PIN_8 }, /* 1: PD8  (expected RESET) */
        {GPIOD, GPIO_PIN_9 }, /* 2: PD9  (expected DC)    */
        {GPIOB, GPIO_PIN_15}, /* 3: PB15 (expected MOSI)  */
        {GPIOB, GPIO_PIN_13}, /* 4: PB13 (expected SCK)   */
        {GPIOB, GPIO_PIN_14}, /* 5: PB14 (expected MISO)  */
        {GPIOB, GPIO_PIN_10}, /* 6: PB10 (expected T_CLK) */
        {GPIOE, GPIO_PIN_15}, /* 7: PE15 (expected T_CS)  */
        {GPIOE, GPIO_PIN_14}, /* 8: PE14 (expected T_DIN) */
        {GPIOE, GPIO_PIN_13}, /* 9: PE13 (expected T_DO)  */
    };
    GPIO_InitTypeDef g = {0};
    g.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    uint32_t hits = 0;

    for (unsigned cs = 0; cs < 10; ++cs) {
        for (unsigned dc = 0; dc < 10; ++dc) {
            if (dc == cs) continue;
            for (unsigned sck = 0; sck < 10; ++sck) {
                if (sck == cs || sck == dc) continue;
                for (unsigned mosi = 0; mosi < 10; ++mosi) {
                    if (mosi == cs || mosi == dc || mosi == sck) continue;

                    /* Set all 10 candidate pins to INPUT_PULLUP so RESET=1 and MISO=pulled high */
                    g.Mode = GPIO_MODE_INPUT;
                    g.Pull = GPIO_PULLUP;
                    g.Pin = GPIO_PIN_10 | GPIO_PIN_12 | GPIO_PIN_13 | GPIO_PIN_14 | GPIO_PIN_15;
                    HAL_GPIO_Init(GPIOB, &g);
                    g.Pin = GPIO_PIN_8 | GPIO_PIN_9;
                    HAL_GPIO_Init(GPIOD, &g);
                    g.Pin = GPIO_PIN_13 | GPIO_PIN_14 | GPIO_PIN_15;
                    HAL_GPIO_Init(GPIOE, &g);

                    /* Configure CS, DC, SCK, MOSI as OUTPUT_PP */
                    g.Mode = GPIO_MODE_OUTPUT_PP;
                    g.Pull = GPIO_NOPULL;
                    g.Pin = cand[cs].pin;   HAL_GPIO_Init(cand[cs].port, &g);
                    g.Pin = cand[dc].pin;   HAL_GPIO_Init(cand[dc].port, &g);
                    g.Pin = cand[sck].pin;  HAL_GPIO_Init(cand[sck].port, &g);
                    g.Pin = cand[mosi].pin; HAL_GPIO_Init(cand[mosi].port, &g);

                    cand[cs].port->BSRR  = cand[cs].pin;                 /* CS = 1 */
                    cand[sck].port->BSRR = (uint32_t)cand[sck].pin << 16; /* SCK = 0 */
                    for (volatile unsigned d = 0; d < 80; ++d) __NOP();

                    /* Send command 0x09 (RDDST) with CS=0, DC=0 */
                    cand[dc].port->BSRR = (uint32_t)cand[dc].pin << 16;  /* DC = 0 */
                    cand[cs].port->BSRR = (uint32_t)cand[cs].pin << 16;  /* CS = 0 */
                    uint8_t cmd = 0x09;
                    for (int b = 7; b >= 0; --b) {
                        if (cmd & (1u << b)) cand[mosi].port->BSRR = cand[mosi].pin;
                        else cand[mosi].port->BSRR = (uint32_t)cand[mosi].pin << 16;
                        cand[sck].port->BSRR = (uint32_t)cand[sck].pin << 16;
                        __NOP(); __NOP(); __NOP(); __NOP();
                        cand[sck].port->BSRR = cand[sck].pin;
                        __NOP(); __NOP(); __NOP(); __NOP();
                    }
                    cand[sck].port->BSRR = (uint32_t)cand[sck].pin << 16;
                    cand[dc].port->BSRR  = cand[dc].pin; /* DC = 1 */

                    /* Clock 24 read bits and watch all other 6 pins for BOTH 0 and 1 transitions */
                    uint32_t rx_bits[10] = {0};
                    for (int b = 0; b < 24; ++b) {
                        cand[sck].port->BSRR = (uint32_t)cand[sck].pin << 16;
                        __NOP(); __NOP(); __NOP(); __NOP();
                        cand[sck].port->BSRR = cand[sck].pin;
                        __NOP(); __NOP(); __NOP(); __NOP();
                        for (unsigned m = 0; m < 10; ++m) {
                            if (m == cs || m == dc || m == sck || m == mosi) continue;
                            uint32_t bit = (cand[m].port->IDR & cand[m].pin) ? 1u : 0u;
                            rx_bits[m] = (rx_bits[m] << 1) | bit;
                        }
                    }
                    cand[cs].port->BSRR = cand[cs].pin; /* CS = 1 */

                    for (unsigned m = 0; m < 10; ++m) {
                        if (m == cs || m == dc || m == sck || m == mosi) continue;
                        if (rx_bits[m] != 0x00FFFFFFu && rx_bits[m] != 0u) {
                            if (!hits) {
                                tyvor_tft_diag[14] = (cs << 24) | (dc << 16) | (sck << 8) | mosi;
                                tyvor_tft_diag[15] = (m << 24) | (rx_bits[m] & 0x00FFFFFFu);
                            }
                            ++hits;
                        }
                    }
                }
            }
        }
    }
    tyvor_tft_diag[6] = hits;
}

static void ili9341_init(void) {
    /* Pulse backlight OFF briefly then ON so we know init ran */
    TFT_LED_PORT->BSRR = (uint32_t)TFT_LED_PIN << 16;
    TFT_CS_PORT->BSRR = TFT_CS_PIN;
    TFT_SCK_PORT->BSRR = (uint32_t)TFT_SCK_PIN << 16;
    TFT_RST_PORT->BSRR = TFT_RST_PIN;
    HAL_Delay(50);
    TFT_RST_PORT->BSRR = (uint32_t)TFT_RST_PIN << 16;
    HAL_Delay(50);
    TFT_RST_PORT->BSRR = TFT_RST_PIN;
    TFT_LED_PORT->BSRR = TFT_LED_PIN; /* Backlight ON */
    HAL_Delay(150);

    ili9341_cmd(0x01); /* Software Reset */
    HAL_Delay(150);

    { const uint8_t d[] = {0x39, 0x2C, 0x00, 0x34, 0x02}; ili9341_cmd(0xCB); ili9341_data(d, sizeof(d)); }
    { const uint8_t d[] = {0x00, 0xC1, 0x30};             ili9341_cmd(0xCF); ili9341_data(d, sizeof(d)); }
    { const uint8_t d[] = {0x85, 0x00, 0x78};             ili9341_cmd(0xE8); ili9341_data(d, sizeof(d)); }
    { const uint8_t d[] = {0x00, 0x00};                   ili9341_cmd(0xEA); ili9341_data(d, sizeof(d)); }
    { const uint8_t d[] = {0x64, 0x03, 0x12, 0x81};       ili9341_cmd(0xED); ili9341_data(d, sizeof(d)); }
    { const uint8_t d[] = {0x20};                         ili9341_cmd(0xF7); ili9341_data(d, sizeof(d)); }
    { const uint8_t d[] = {0x23};                         ili9341_cmd(0xC0); ili9341_data(d, sizeof(d)); }
    { const uint8_t d[] = {0x10};                         ili9341_cmd(0xC1); ili9341_data(d, sizeof(d)); }
    { const uint8_t d[] = {0x3E, 0x28};                   ili9341_cmd(0xC5); ili9341_data(d, sizeof(d)); }
    { const uint8_t d[] = {0x86};                         ili9341_cmd(0xC7); ili9341_data(d, sizeof(d)); }
    /* MADCTL = 0x28 (MV=1, BGR=1) -> 320x240 Landscape */
    { const uint8_t d[] = {0x28};                         ili9341_cmd(0x36); ili9341_data(d, sizeof(d)); }
    /* COLMOD = 0x55 (16-bit RGB565) */
    { const uint8_t d[] = {0x55};                         ili9341_cmd(0x3A); ili9341_data(d, sizeof(d)); }
    { const uint8_t d[] = {0x00, 0x18};                   ili9341_cmd(0xB1); ili9341_data(d, sizeof(d)); }
    { const uint8_t d[] = {0x08, 0x82, 0x27};             ili9341_cmd(0xB6); ili9341_data(d, sizeof(d)); }
    { const uint8_t d[] = {0x00};                         ili9341_cmd(0xF2); ili9341_data(d, sizeof(d)); }
    { const uint8_t d[] = {0x01};                         ili9341_cmd(0x26); ili9341_data(d, sizeof(d)); }

    ili9341_cmd(0x11); /* Sleep Out */
    HAL_Delay(150);
    ili9341_cmd(0x29); /* Display ON */
    HAL_Delay(50);
    ili9341_read_diag();
}

static int tft_write_region(void *ctx, const tyvor_display_region_t *r, const uint8_t *bytes, size_t n) {
    (void)ctx;
    if (!r || !bytes || !n || r->x2 <= r->x1 || r->y2 <= r->y1) return -1;
    uint16_t x0 = (uint16_t)r->x1, x1 = (uint16_t)(r->x2 - 1);
    uint16_t y0 = (uint16_t)r->y1, y1 = (uint16_t)(r->y2 - 1);
    uint8_t col[4] = {(uint8_t)(x0 >> 8), (uint8_t)x0, (uint8_t)(x1 >> 8), (uint8_t)x1};
    uint8_t row[4] = {(uint8_t)(y0 >> 8), (uint8_t)y0, (uint8_t)(y1 >> 8), (uint8_t)y1};

    ili9341_cmd(0x2A);
    ili9341_data(col, 4);
    ili9341_cmd(0x2B);
    ili9341_data(row, 4);

    TFT_DC_PORT->BSRR = (uint32_t)TFT_DC_PIN << 16; /* DC = 0 */
    TFT_CS_PORT->BSRR = (uint32_t)TFT_CS_PIN << 16; /* CS = 0 */
    tft_pin_delay();
    spi_bb_write_byte(0x2C);                        /* RAMWR */
    tft_pin_delay();

    TFT_DC_PORT->BSRR = TFT_DC_PIN;                 /* DC = 1 */
    tft_pin_delay();
    for (size_t i = 0; i < n; ++i) {
        spi_bb_write_byte(bytes[i]);
        if ((i & 2047u) == 2047u) {
            service_core_and_uart();
        }
    }
    tft_pin_delay();
    TFT_CS_PORT->BSRR = TFT_CS_PIN;                 /* CS = 1 */
    tft_pin_delay();
    service_core_and_uart();
    return 0;
}

/* ============================================================================
 * XPT2046 TOUCH CONTROLLER DRIVER (PB10/PE15/PE14/PE13/PE12)
 * ========================================================================== */
static void touch_delay(void) {
    for (volatile unsigned i = 0; i < 24; ++i) __NOP();
}

static uint16_t xpt2046_xfer(uint8_t cmd) {
    for (int i = 7; i >= 0; --i) {
        if (cmd & (1u << i)) TOUCH_DIN_PORT->BSRR = TOUCH_DIN_PIN;
        else TOUCH_DIN_PORT->BSRR = (uint32_t)TOUCH_DIN_PIN << 16;
        touch_delay();
        TOUCH_CLK_PORT->BSRR = TOUCH_CLK_PIN;
        touch_delay();
        TOUCH_CLK_PORT->BSRR = (uint32_t)TOUCH_CLK_PIN << 16;
    }
    touch_delay();
    uint16_t val = 0;
    for (int i = 15; i >= 0; --i) {
        TOUCH_CLK_PORT->BSRR = TOUCH_CLK_PIN;
        touch_delay();
        if (TOUCH_DO_PORT->IDR & TOUCH_DO_PIN) val |= (uint16_t)(1u << i);
        TOUCH_CLK_PORT->BSRR = (uint32_t)TOUCH_CLK_PIN << 16;
        touch_delay();
    }
    return (uint16_t)((val >> 3) & 0x0FFFu);
}

static uint16_t median3(uint16_t a, uint16_t b, uint16_t c) {
    if (a > b) { uint16_t t = a; a = b; b = t; }
    if (b > c) { b = c; }
    return a > b ? a : b;
}

static int touch_last_x = 160, touch_last_y = 120;
static int touch_down, touch_start_x, touch_start_y;

static int xpt2046_sample(int *out_x, int *out_y) {
    /* Active-low T_IRQ (pulled up when idle or unplugged) */
    if ((TOUCH_IRQ_PORT->IDR & TOUCH_IRQ_PIN) != 0) return 0;

    TOUCH_CS_PORT->BSRR = (uint32_t)TOUCH_CS_PIN << 16; /* CS = 0 */
    touch_delay();
    uint16_t z1 = xpt2046_xfer(0xB0);
    uint16_t z2 = xpt2046_xfer(0xC0);
    /* Reject if unplugged (all 1s = 4095 or all 0s) or insufficient pressure */
    if (z1 < 60 || z1 > 4000 || z2 > 4090) {
        TOUCH_CS_PORT->BSRR = TOUCH_CS_PIN;
        return 0;
    }
    uint16_t rx[3], ry[3];
    for (int i = 0; i < 3; ++i) {
        rx[i] = xpt2046_xfer(0xD0);
        ry[i] = xpt2046_xfer(0x90);
    }
    TOUCH_CS_PORT->BSRR = TOUCH_CS_PIN;                 /* CS = 1 */

    uint16_t raw_x = median3(rx[0], rx[1], rx[2]);
    uint16_t raw_y = median3(ry[0], ry[1], ry[2]);
    if (raw_x < 150 || raw_x > 3950 || raw_y < 150 || raw_y > 3950) return 0;

    /* Map calibrated XPT2046 range (240..3850) to 320x240 landscape */
    int x = ((int)raw_y - 240) * 320 / (3850 - 240);
    int y = (3850 - (int)raw_x) * 240 / (3850 - 240);
    if (x < 0) x = 0;
    if (x > 319) x = 319;
    if (y < 0) y = 0;
    if (y > 239) y = 239;
    *out_x = x;
    *out_y = y;
    return 1;
}

static void lvgl_touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data) {
    (void)indev;
    int x, y;
    if (xpt2046_sample(&x, &y)) {
        touch_last_x = x;
        touch_last_y = y;
        if (!touch_down) {
            touch_down = 1;
            touch_start_x = x;
            touch_start_y = y;
        }
        data->point.x = x;
        data->point.y = y;
        data->state = LV_INDEV_STATE_PRESSED;
    } else {
        if (touch_down) {
            touch_down = 0;
            int dx = touch_last_x - touch_start_x;
            int dy = touch_last_y - touch_start_y;
            (void)dx;
            (void)dy;
        }
        data->point.x = touch_last_x;
        data->point.y = touch_last_y;
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

/* ============================================================================
 * USART3 (PB10 AUX_TX / PB11 AUX_RX) PROTOCOL V2 BRIDGE
 * ========================================================================== */
static int uart_tx_start(void *ctx, const uint8_t *bytes, uint16_t n) {
    (void)ctx;
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    if (tx_busy) { __set_PRIMASK(mask); return -1; }
    tx_bytes = bytes;
    tx_index = 0;
    tx_length = n;
    tx_busy = 1;
    __HAL_UART_CLEAR_FLAG(&huart3, UART_FLAG_TC);
    __DMB();
    __HAL_UART_ENABLE_IT(&huart3, UART_IT_TXE);
    __set_PRIMASK(mask);
    return 0;
}

static int uart_tx_state(void *ctx) { (void)ctx; return tx_busy ? 0 : 1; }

static void uart_tx_abort(void *ctx) {
    (void)ctx;
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    __HAL_UART_DISABLE_IT(&huart3, UART_IT_TXE);
    __HAL_UART_DISABLE_IT(&huart3, UART_IT_TC);
    tx_busy = 0;
    tx_bytes = NULL;
    __DMB();
    __set_PRIMASK(mask);
}

static int uart_write_cb(void *ctx, const uint8_t *bytes, uint16_t n) {
    (void)ctx;
    if (!bytes || !n || n > TYVOR_FRAME_MAX) return -1;
    /* Transmit Protocol v2 frame directly to ESP32-S3 over physical USART3 TX (PB10 AUX_TX) */
    (void)tyvor_async_tx_write(&tx_queue, bytes, n, board_millis());
    return (int)n;
}

static volatile int external_uart_peer = 1;

static int ui_endpoint_write_cb(void *ctx, const uint8_t *bytes, uint16_t n) {
    (void)ctx; (void)bytes; (void)n;
    return 0;
}

static size_t uart_read_bytes_local(uint8_t *bytes, size_t cap, int *err) {
    *err = 0;
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    size_t used = 0;
    if (rx_loss) {
        *err = rx_loss;
        rx_loss = 0;
        rx_tail = rx_head;
    } else {
        while (used < cap && used < 64 && rx_tail != rx_head) {
            bytes[used++] = rx_ring[rx_tail];
            rx_tail = (uint16_t)((rx_tail + 1u) & 255u);
        }
    }
    __set_PRIMASK(mask);
    return used;
}

void USART3_IRQHandler(void) {
    uint32_t sr = USART3->SR;
    if (sr & (USART_SR_RXNE | USART_SR_ORE | USART_SR_FE | USART_SR_NE | USART_SR_PE)) {
        uint8_t b = (uint8_t)USART3->DR;
        if (!(sr & (USART_SR_FE | USART_SR_NE | USART_SR_PE))) {
            uint16_t next = (uint16_t)((rx_head + 1u) & 255u);
            if (next != rx_tail) {
                rx_ring[rx_head] = b;
                __DMB();
                rx_head = next;
            }
        }
    }
    if ((USART3->SR & USART_SR_TXE) && (USART3->CR1 & USART_CR1_TXEIE)) {
        if (tx_busy && tx_index < tx_length) USART3->DR = tx_bytes[tx_index++];
        if (tx_index >= tx_length) {
            __HAL_UART_DISABLE_IT(&huart3, UART_IT_TXE);
            __HAL_UART_ENABLE_IT(&huart3, UART_IT_TC);
        }
    }
    if ((USART3->SR & USART_SR_TC) && (USART3->CR1 & USART_CR1_TCIE)) {
        __HAL_UART_DISABLE_IT(&huart3, UART_IT_TC);
        __DMB();
        tx_busy = 0;
    }
}

static int16_t g_stm32_ch5_val = 0;
static int16_t g_stm32_ch6_val = 0;
static int16_t g_stm32_ch7_val = 0;
static int16_t g_stm32_ch8_val = 0;
static int16_t g_stm32_crsf_ch[16];

static int receive_core_cb(void *ctx, const uint8_t *b, size_t n, uint64_t now) {
    tyvor_discovery_demo.core.channels[4] = g_stm32_ch5_val;
    tyvor_discovery_demo.core.channels[5] = g_stm32_ch6_val;
    tyvor_discovery_demo.core.channels[6] = g_stm32_ch7_val;
    tyvor_discovery_demo.core.channels[7] = g_stm32_ch8_val;
    return tyvor_core_bridge_feed(ctx, b, n, now);
}

/* ============================================================================
 * CRSFv2 UART6 (PC6 TX -> ELRS RX, PC7 RX -> ELRS TX, 420000 bps)
 * ========================================================================== */
static tyvor_crsf_t crsf_link;
static volatile uint8_t crsf_rx_ring[256];
static volatile uint16_t crsf_rx_head = 0;
static volatile uint16_t crsf_rx_tail = 0;
static uint64_t crsf_last_rc_ms = 0;
static const uint16_t crsf_rate_period_ms[4] = {20u, 7u, 4u, 2u}; /* 50/150/250/500 Hz */

static volatile uint32_t crsf_raw_rx_bytes = 0;

void USART1_IRQHandler(void) {
    uint32_t sr = USART1->SR;
    if (sr & (USART_SR_RXNE | USART_SR_ORE | USART_SR_FE | USART_SR_NE | USART_SR_PE)) {
        uint8_t b = (uint8_t)USART1->DR;
        crsf_raw_rx_bytes++;
        if (!(sr & (USART_SR_ORE | USART_SR_FE | USART_SR_NE | USART_SR_PE))) {
            uint16_t next = (uint16_t)((crsf_rx_head + 1u) & 255u);
            if (next != crsf_rx_tail) {
                crsf_rx_ring[crsf_rx_head] = b;
                __DMB();
                crsf_rx_head = next;
            }
        }
    }
}

void USART6_IRQHandler(void) {
    uint32_t sr = USART6->SR;
    if (sr & (USART_SR_RXNE | USART_SR_ORE | USART_SR_FE | USART_SR_NE | USART_SR_PE)) {
        uint8_t b = (uint8_t)USART6->DR;
        crsf_raw_rx_bytes++;
        if (!(sr & (USART_SR_ORE | USART_SR_FE | USART_SR_NE | USART_SR_PE))) {
            uint16_t next = (uint16_t)((crsf_rx_head + 1u) & 255u);
            if (next != crsf_rx_tail) {
                crsf_rx_ring[crsf_rx_head] = b;
                __DMB();
                crsf_rx_head = next;
            }
        }
    }
}

static int crsf_uart_tx(void *ctx, const uint8_t *bytes, size_t len) {
    (void)ctx;
    if (!bytes || !len) return -1;
    int ok1 = (HAL_UART_Transmit(&huart1, (uint8_t *)bytes, (uint16_t)len, 5) == HAL_OK) ? 0 : -1;
    int ok6 = (HAL_UART_Transmit(&huart6, (uint8_t *)bytes, (uint16_t)len, 5) == HAL_OK) ? 0 : -1;
    return (ok1 == 0 || ok6 == 0) ? 0 : -1;
}

/* ============================================================================
 * CLOCK (12 MHz HSE -> 168 MHz) + GPIO + ADC1 + USART1/3/6 INITIALIZATION
 * ========================================================================== */
static int try_clock_hse(uint32_t hse_state) {
    RCC_OscInitTypeDef osc = {0};
    osc.OscillatorType = RCC_OSCILLATORTYPE_HSE;
    osc.HSEState = hse_state;
    osc.PLL.PLLState = RCC_PLL_ON;
    osc.PLL.PLLSource = RCC_PLLSOURCE_HSE;
    /* 12 MHz HSE / 6 = 2 MHz -> * 168 = 336 MHz VCO -> / 2 = 168 MHz SYSCLK, / 7 = 48 MHz USB */
    osc.PLL.PLLM = 6;
    osc.PLL.PLLN = 168;
    osc.PLL.PLLP = RCC_PLLP_DIV2;
    osc.PLL.PLLQ = 7;
    return HAL_RCC_OscConfig(&osc) == HAL_OK ? 0 : -1;
}

static int hardware_init(void) {
    if (HAL_Init() != HAL_OK) return -1;
    HAL_NVIC_SetPriority(SysTick_IRQn, 0, 0);

    /* Immediately latch POWER_HOLD (PD0 = HIGH) so soft-power board stays ON */
    __HAL_RCC_GPIOD_CLK_ENABLE();
    __HAL_RCC_GPIOE_CLK_ENABLE();
    GPIO_InitTypeDef g = {0};
    g.Pin = PWR_HOLD_PIN;
    g.Mode = GPIO_MODE_OUTPUT_PP;
    g.Pull = GPIO_NOPULL;
    g.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(PWR_HOLD_PORT, &g);
    HAL_GPIO_WritePin(PWR_HOLD_PORT, PWR_HOLD_PIN, GPIO_PIN_SET);

    /* Configure HEARTBEAT LED (PE1) early so boot/fault status is always visible */
    g.Pin = HEARTBEAT_PIN;
    HAL_GPIO_Init(HEARTBEAT_PORT, &g);
    HAL_GPIO_WritePin(HEARTBEAT_PORT, HEARTBEAT_PIN, GPIO_PIN_SET);

    __HAL_RCC_PWR_CLK_ENABLE();
    __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

    /* Try 12 MHz Crystal (Y1 on PH0/PH1), then bypass, then 16 MHz HSI PLL fallback */
    if (try_clock_hse(RCC_HSE_ON) != 0 && try_clock_hse(RCC_HSE_BYPASS) != 0) {
        RCC_OscInitTypeDef osc = {0};
        osc.OscillatorType = RCC_OSCILLATORTYPE_HSI;
        osc.HSIState = RCC_HSI_ON;
        osc.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
        osc.PLL.PLLState = RCC_PLL_ON;
        osc.PLL.PLLSource = RCC_PLLSOURCE_HSI;
        osc.PLL.PLLM = 8;
        osc.PLL.PLLN = 168;
        osc.PLL.PLLP = RCC_PLLP_DIV2;
        osc.PLL.PLLQ = 7;
        if (HAL_RCC_OscConfig(&osc) != HAL_OK) return -2;
    }

    RCC_ClkInitTypeDef clk = {0};
    clk.ClockType = RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
    clk.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
    clk.AHBCLKDivider = RCC_SYSCLK_DIV1;
    clk.APB1CLKDivider = RCC_HCLK_DIV4;
    clk.APB2CLKDivider = RCC_HCLK_DIV2;
    if (HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_5) != HAL_OK) return -3;
    SystemCoreClockUpdate();

    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;

    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_GPIOC_CLK_ENABLE();
    __HAL_RCC_GPIOD_CLK_ENABLE();
    __HAL_RCC_GPIOE_CLK_ENABLE();
    __HAL_RCC_ADC1_CLK_ENABLE();
    __HAL_RCC_USART1_CLK_ENABLE();
    __HAL_RCC_USART3_CLK_ENABLE();
    __HAL_RCC_USART6_CLK_ENABLE();

    (void)scan_all_pinouts;
    (void)hspi2;

    /* SD Card SPI2 (PB12=CS, PB13=SCK, PB14=MISO, PB15=MOSI, PD9=SD_DETECT_N) */
    tyvor_sd_init_gpio_spi();

    /* Safe Control Outputs:
     * - PB1  = INT_RF_BOOT (HIGH = normal ELRS boot)
     * - PB3  = HAPTIC_MOTOR_CTRL (LOW = motor OFF)
     * - PC4  = INT_RF_POWER_EN (HIGH = power internal ELRS TX)
     * - PD8  = RESERVED_EXT_RF_EN (HIGH)
     * - PE12 = AUDIO_AMP_MUTE (LOW) */
    g.Mode = GPIO_MODE_OUTPUT_PP;
    g.Pull = GPIO_NOPULL;
    g.Speed = GPIO_SPEED_FREQ_LOW;

    g.Pin = GPIO_PIN_1 | GPIO_PIN_3;
    HAL_GPIO_Init(GPIOB, &g);
    HAL_GPIO_WritePin(GPIOB, GPIO_PIN_1, GPIO_PIN_SET);
    HAL_GPIO_WritePin(GPIOB, GPIO_PIN_3, GPIO_PIN_RESET);

    g.Pin = GPIO_PIN_4;
    HAL_GPIO_Init(GPIOC, &g);
    HAL_GPIO_WritePin(GPIOC, GPIO_PIN_4, GPIO_PIN_SET);

    g.Pin = GPIO_PIN_8;
    HAL_GPIO_Init(GPIOD, &g);
    HAL_GPIO_WritePin(GPIOD, GPIO_PIN_8, GPIO_PIN_SET);

    g.Pin = GPIO_PIN_12;
    HAL_GPIO_Init(GPIOE, &g);
    HAL_GPIO_WritePin(GPIOE, GPIO_PIN_12, GPIO_PIN_RESET);

    /* Switches, Buttons, Trims & Encoder (Active-LOW with Internal Pull-Up):
     * - GPIOA: PA5 (SW_SB_H), PA10 (SW_SF)
     * - GPIOB: PB5 (USB_CHARGE_STATUS)
     * - GPIOC: PC1 (TRIM_T1_INC), PC2 (TRIM_T3_INC), PC3 (TRIM_T3_DEC), PC5 (BTN_EXIT), PC13 (SW_SA)
     * - GPIOD: PD1 (BTN_POWER), PD2 (BTN_TELE), PD3 (BTN_PAGE_LEFT), PD7 (BTN_PAGE_RIGHT),
     *          PD11 (SW_SC_H), PD14 (BTN_ENTER), PD15 (TRIM_T1_DEC)
     * - GPIOE: PE0 (SW_SC_L), PE2..PE5 (TRIM_T4/T2), PE7 (SW_SE), PE8 (SW_SD),
     *          PE9 (ENCODER_A), PE10 (BTN_SYS), PE11 (BTN_MODEL), PE14 (ENCODER_B), PE15 (SW_SB_L) */
    g.Mode = GPIO_MODE_INPUT;
    g.Pull = GPIO_PULLUP;

    g.Pin = GPIO_PIN_5 | GPIO_PIN_10;
    HAL_GPIO_Init(GPIOA, &g);

    g.Pin = GPIO_PIN_5;
    HAL_GPIO_Init(GPIOB, &g);

    g.Pin = GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_3 | GPIO_PIN_5 | GPIO_PIN_13;
    HAL_GPIO_Init(GPIOC, &g);

    g.Pin = GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_3 | GPIO_PIN_7 | GPIO_PIN_11 | GPIO_PIN_14 | GPIO_PIN_15;
    HAL_GPIO_Init(GPIOD, &g);

    g.Pin = GPIO_PIN_0 | GPIO_PIN_2 | GPIO_PIN_3 | GPIO_PIN_4 | GPIO_PIN_5 |
            GPIO_PIN_7 | GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10 | GPIO_PIN_11 |
            GPIO_PIN_14 | GPIO_PIN_15;
    HAL_GPIO_Init(GPIOE, &g);

    /* USB_VBUS_SENSE (PA9): Floating input */
    g.Pin = GPIO_PIN_9;
    g.Pull = GPIO_NOPULL;
    HAL_GPIO_Init(GPIOA, &g);

    /* Analog Inputs (ADC1):
     * - PA0=GIMBAL_R_V(IN0), PA1=GIMBAL_R_H(IN1), PA2=GIMBAL_L_V(IN2), PA3=GIMBAL_L_H(IN3)
     * - PA4=AUDIO_ANALOG, PA6=POT_S2(IN6)
     * - PB0=POT_S1(IN8)
     * - PC0=MAIN_BAT_SENSE(IN10) */
    g.Mode = GPIO_MODE_ANALOG;
    g.Pull = GPIO_NOPULL;

    g.Pin = GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_3 | GPIO_PIN_4 | GPIO_PIN_6;
    HAL_GPIO_Init(GPIOA, &g);

    g.Pin = GPIO_PIN_0;
    HAL_GPIO_Init(GPIOB, &g);

    g.Pin = GPIO_PIN_0;
    HAL_GPIO_Init(GPIOC, &g);

    hadc1.Instance = ADC1;
    hadc1.Init.ClockPrescaler = ADC_CLOCK_SYNC_PCLK_DIV4;
    hadc1.Init.Resolution = ADC_RESOLUTION_12B;
    hadc1.Init.ScanConvMode = DISABLE;
    hadc1.Init.ContinuousConvMode = DISABLE;
    hadc1.Init.DiscontinuousConvMode = DISABLE;
    hadc1.Init.ExternalTrigConvEdge = ADC_EXTERNALTRIGCONVEDGE_NONE;
    hadc1.Init.ExternalTrigConv = ADC_SOFTWARE_START;
    hadc1.Init.DataAlign = ADC_DATAALIGN_RIGHT;
    hadc1.Init.NbrOfConversion = 1;
    hadc1.Init.DMAContinuousRequests = DISABLE;
    hadc1.Init.EOCSelection = ADC_EOC_SINGLE_CONV;
    (void)HAL_ADC_Init(&hadc1);

    /* USART3: PB10 (AUX_TX), PB11 (AUX_RX) @ 460800 8N1 (Protocol v2 HMI Link) */
    g.Pin = GPIO_PIN_10 | GPIO_PIN_11;
    g.Mode = GPIO_MODE_AF_PP;
    g.Pull = GPIO_PULLUP;
    g.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    g.Alternate = GPIO_AF7_USART3;
    HAL_GPIO_Init(GPIOB, &g);

    huart3.Instance = USART3;
    huart3.Init.BaudRate = 460800;
    huart3.Init.WordLength = UART_WORDLENGTH_8B;
    huart3.Init.StopBits = UART_STOPBITS_1;
    huart3.Init.Parity = UART_PARITY_NONE;
    huart3.Init.Mode = UART_MODE_TX_RX;
    huart3.Init.HwFlowCtl = UART_HWCONTROL_NONE;
    huart3.Init.OverSampling = UART_OVERSAMPLING_16;
    if (HAL_UART_Init(&huart3) == HAL_OK) {
        tyvor_async_tx_init(&tx_queue, uart_tx_start, uart_tx_state, uart_tx_abort, NULL);
        HAL_NVIC_SetPriority(USART3_IRQn, 5, 0);
        HAL_NVIC_EnableIRQ(USART3_IRQn);
        __HAL_UART_ENABLE_IT(&huart3, UART_IT_RXNE);
        __HAL_UART_ENABLE_IT(&huart3, UART_IT_ERR);
    }

    /* USART1: PB6 (INT_RF_TX -> ELRS RX), PB7 (INT_RF_RX -> ELRS TX) @ 420000 bps CRSFv2 */
    g.Pin = GPIO_PIN_6 | GPIO_PIN_7;
    g.Mode = GPIO_MODE_AF_PP;
    g.Pull = GPIO_PULLUP;
    g.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    g.Alternate = GPIO_AF7_USART1;
    HAL_GPIO_Init(GPIOB, &g);

    huart1.Instance = USART1;
    huart1.Init.BaudRate = TYVOR_CRSF_BAUDRATE;
    huart1.Init.WordLength = UART_WORDLENGTH_8B;
    huart1.Init.StopBits = UART_STOPBITS_1;
    huart1.Init.Parity = UART_PARITY_NONE;
    huart1.Init.Mode = UART_MODE_TX_RX;
    huart1.Init.HwFlowCtl = UART_HWCONTROL_NONE;
    huart1.Init.OverSampling = UART_OVERSAMPLING_16;
    if (HAL_UART_Init(&huart1) == HAL_OK) {
        HAL_NVIC_SetPriority(USART1_IRQn, 6, 0);
        HAL_NVIC_EnableIRQ(USART1_IRQn);
        __HAL_UART_ENABLE_IT(&huart1, UART_IT_RXNE);
    }

    /* USART6: PC6 (RESERVED_EXT_RF_TX), PC7 (RESERVED_EXT_RF_RX) @ 420000 bps CRSFv2 */
    g.Pin = GPIO_PIN_6 | GPIO_PIN_7;
    g.Mode = GPIO_MODE_AF_PP;
    g.Pull = GPIO_PULLUP;
    g.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    g.Alternate = GPIO_AF8_USART6;
    HAL_GPIO_Init(GPIOC, &g);

    huart6.Instance = USART6;
    huart6.Init.BaudRate = TYVOR_CRSF_BAUDRATE;
    huart6.Init.WordLength = UART_WORDLENGTH_8B;
    huart6.Init.StopBits = UART_STOPBITS_1;
    huart6.Init.Parity = UART_PARITY_NONE;
    huart6.Init.Mode = UART_MODE_TX_RX;
    huart6.Init.HwFlowCtl = UART_HWCONTROL_NONE;
    huart6.Init.OverSampling = UART_OVERSAMPLING_16;
    if (HAL_UART_Init(&huart6) == HAL_OK) {
        tyvor_crsf_init(&crsf_link, crsf_uart_tx, NULL);
        HAL_NVIC_SetPriority(USART6_IRQn, 6, 0);
        HAL_NVIC_EnableIRQ(USART6_IRQn);
        __HAL_UART_ENABLE_IT(&huart6, UART_IT_RXNE);
    }

    hiwdg.Instance = IWDG;
    hiwdg.Init.Prescaler = IWDG_PRESCALER_64;
    hiwdg.Init.Reload = 1999; /* ~4 s timeout */
    (void)HAL_IWDG_Init(&hiwdg);
    return 0;
}

static unsigned active_model_slot = 0;

static void select_next_model(void) {
    uint64_t now = board_millis();
    unsigned next_slot = (active_model_slot + 1u) % 2u;
    /* Ensure Core is in DISARMED SAFE state with fresh input so model change is permitted */
    tyvor_discovery_demo.mode = DISCOVERY_SAFE;
    service_core_and_uart();
    now = board_millis();
    if (tyvor_core_load_model(&tyvor_discovery_demo.core, next_slot, now) == 0) {
        active_model_slot = next_slot;
        tyvor_discovery_demo.core.models.active.revision = (uint32_t)(UI321_MODEL + 1u);
        tyvor_discovery_demo.next_input_ms = now;
        /* Trigger immediate Protocol v2 read lease cycle for the new model */
        uart_bridge.last_read_ms = 0;
        ui_endpoint.read_active = 0;
        ui_endpoint.next_read_ms = now;
        service_core_and_uart();
    }
}

static uint8_t stm32_qs_power_idx = 2;
static uint8_t stm32_qs_rate_idx = 2;
static uint8_t stm32_qs_finder_on = 0;
static uint8_t stm32_qs_rf_on = 1;
static uint8_t stm32_qs_bind_on = 0;
static uint8_t stm32_qs_telem_idx = 2;
static uint8_t stm32_qs_model_match = 0;
static uint8_t stm32_qs_ext_tx = 0;
static uint8_t stm32_qs_thr_lock = 1;
static uint8_t stm32_qs_stick_mode = 2;
static uint8_t stm32_ch_rev_mask = 0u; /* bit0=CH1, bit1=CH2, bit2=CH3, bit3=CH4, bit4=CH5 */
static uint8_t stm32_active_model_idx = 0;
static uint8_t stm32_pending_elrs_mask = 0; /* bit0=pwr, bit1=rate, bit2=tlm, bit3=mm */
static uint8_t stm32_cal_cmd = 0; /* 0=none, 1=start, 2=save, 3=reset */

static int16_t stm32_clamp_ch(int32_t v) {
    if (v < -1000) return -1000;
    if (v > 1000) return 1000;
    return (int16_t)v;
}

static int16_t stm32_apply_expo(int16_t x, int expo_pct) {
    int32_t v = x;
    int32_t x3 = ((v * v) / 1000) * v / 1000;
    return stm32_clamp_ch((x3 * expo_pct + v * (100 - expo_pct)) / 100);
}

static uint8_t on_remote_ui_request(void *ctx, uint8_t opcode, uint8_t page) {
    (void)ctx;
    ++uart_bridge.read_requests;
    if (opcode == TYVOR_REQ_PAGE) {
        if (page == 1) {
            select_next_model();
        }
    } else if (opcode == TYVOR_REQ_QUICKSET) {
        uint8_t group = page & 0xF0u;
        uint8_t val   = page & 0x0Fu;
        if (group == 0x00u && val < 5u) {
            static const uint16_t k_mw[5] = {50u, 100u, 200u, 400u, 500u};
            stm32_qs_power_idx = val;
            if (crsf_link.power_param_id > 0u) {
                (void)tyvor_crsf_set_power_mw(&crsf_link, k_mw[val]);
            } else {
                stm32_pending_elrs_mask |= 0x01u;
            }
        }
        else if (group == 0x10u && val < 4u) {
            static const uint16_t k_hz[4] = {50u, 150u, 250u, 500u};
            stm32_qs_rate_idx = val;
            if (crsf_link.rate_param_id > 0u) {
                (void)tyvor_crsf_set_rate_hz(&crsf_link, k_hz[val]);
            } else {
                stm32_pending_elrs_mask |= 0x02u;
            }
        }
        else if (group == 0x20u) stm32_qs_finder_on = (val != 0u);
        else if (group == 0x30u) stm32_qs_rf_on = (val != 0u);
        else if (group == 0x40u) {
            stm32_qs_bind_on = (val != 0u);
            if (val != 0u) {
                stm32_qs_rf_on = 1u; /* Ensure RF CRSF stream is active when Binding */
                (void)tyvor_crsf_send_bind(&crsf_link, board_millis());
            } else {
                (void)tyvor_crsf_cancel_bind(&crsf_link);
            }
        }
        else if (group == 0x50u && val < 4u) {
            static const uint16_t k_tlm[4] = {2u, 16u, 64u, 128u};
            stm32_qs_telem_idx = val;
            if (crsf_link.tlm_param_id > 0u) {
                (void)tyvor_crsf_set_tlm_ratio(&crsf_link, k_tlm[val]);
            } else {
                stm32_pending_elrs_mask |= 0x04u;
            }
        }
        else if (group == 0x60u) {
            stm32_qs_model_match = (val != 0u);
            if (crsf_link.model_match_param_id > 0u) {
                (void)tyvor_crsf_send_param(&crsf_link, crsf_link.model_match_param_id, val ? 1u : 0u);
            } else {
                stm32_pending_elrs_mask |= 0x08u;
            }
        }
        else if (group == 0x70u) stm32_qs_ext_tx = (val != 0u);
        else if (group == 0x80u) {
            stm32_qs_thr_lock = (val != 0u);
            tyvor_discovery_demo.mode = stm32_qs_thr_lock ? DISCOVERY_SAFE : DISCOVERY_MIXER;
        } else if (group == 0x90u) {
            stm32_qs_stick_mode = (val != 0u) ? 2u : 1u;
        } else if (group == 0xA0u && val < 4u) {
            stm32_active_model_idx = val;
            if (stm32_qs_model_match) {
                (void)tyvor_crsf_send_param(&crsf_link, 5u, val);
            }
        } else if (group == 0xB0u) {
            stm32_qs_bind_on = 0u;
            (void)tyvor_crsf_set_wifi(&crsf_link, val != 0u, board_millis());
        } else if (group == 0xC0u) {
            if (val == 1u) stm32_cal_cmd = 1u;      /* Start Cal */
            else if (val == 2u) stm32_cal_cmd = 2u; /* Save Cal */
            else stm32_cal_cmd = 3u;                /* Reset Default Cal */
        } else if (group == 0xD0u) {
            stm32_ch_rev_mask = (uint8_t)((stm32_ch_rev_mask & 0xF0u) | (val & 0x0Fu));
        } else if (group == 0xE0u) {
            stm32_ch_rev_mask = (uint8_t)((stm32_ch_rev_mask & 0x0Fu) | ((val & 0x01u) << 4));
        }
        uart_bridge.last_read_ms = 0;
    }
    return 0;
}

static uint16_t stm32_read_adc1_ch(uint32_t ch) {
    ADC_ChannelConfTypeDef sConfig = {0};
    sConfig.Channel = ch;
    sConfig.Rank = 1;
    sConfig.SamplingTime = ADC_SAMPLETIME_84CYCLES;
    if (HAL_ADC_ConfigChannel(&hadc1, &sConfig) != HAL_OK) return 2048u;
    uint32_t sum = 0;
    for (int s = 0; s < 2; ++s) {
        if (HAL_ADC_Start(&hadc1) != HAL_OK) return 2048u;
        if (HAL_ADC_PollForConversion(&hadc1, 2) != HAL_OK) {
            (void)HAL_ADC_Stop(&hadc1);
            return 2048u;
        }
        sum += (uint16_t)HAL_ADC_GetValue(&hadc1);
        (void)HAL_ADC_Stop(&hadc1);
    }
    return (uint16_t)(sum / 2u);
}

/* Probe if an analog pin has a real potentiometer (<10k) connected vs floating */
static int stm32_probe_adc_pin_connected(GPIO_TypeDef *port, uint16_t pin_idx, uint32_t adc_ch, uint16_t *out_raw) {
    uint32_t sh = (uint32_t)pin_idx * 2u;
    port->MODER &= ~(3u << sh);                        /* Digital Input */
    port->PUPDR = (port->PUPDR & ~(3u << sh)) | (1u << sh); /* Pull-Up */
    for (volatile int d = 0; d < 40; ++d) __NOP();
    port->MODER |= (3u << sh);                         /* Analog */
    port->PUPDR &= ~(3u << sh);
    uint16_t v_pu = stm32_read_adc1_ch(adc_ch);

    port->MODER &= ~(3u << sh);                        /* Digital Input */
    port->PUPDR = (port->PUPDR & ~(3u << sh)) | (2u << sh); /* Pull-Down */
    for (volatile int d = 0; d < 40; ++d) __NOP();
    port->MODER |= (3u << sh);                         /* Analog */
    port->PUPDR &= ~(3u << sh);
    uint16_t v_pd = stm32_read_adc1_ch(adc_ch);

    int spread = (int)v_pu - (int)v_pd;
    if (spread < 0) spread = -spread;
    if (spread < 1300) {
        *out_raw = stm32_read_adc1_ch(adc_ch);
        return 1;
    }
    *out_raw = 2048u;
    return 0;
}

static void stm32_poll_gimbal_adc(uint64_t now) {
    /* saolalink v1 / MAIN MCU AETR Gimbal Pinout:
     * [0]=CH1 Roll     (PA1 = GIMBAL_R_H, ADC1_IN1)
     * [1]=CH2 Pitch    (PA0 = GIMBAL_R_V, ADC1_IN0)
     * [2]=CH3 Throttle (PA2 = GIMBAL_L_V, ADC1_IN2)
     * [3]=CH4 Yaw      (PA3 = GIMBAL_L_H, ADC1_IN3) */
    static const uint32_t adc_pa[4] = {ADC_CHANNEL_1, ADC_CHANNEL_0, ADC_CHANNEL_2, ADC_CHANNEL_3};
    static const uint16_t pin_pa[4] = {1u, 0u, 2u, 3u};
    static int32_t filt[4] = {2048, 2048, 2048, 2048};
    static int32_t center_cal[4] = {2048, 2048, 2048, 2048};
    static int32_t min_cal[4] = {1500, 1500, 1500, 1500};
    static int32_t max_cal[4] = {2600, 2600, 2600, 2600};
    static int32_t cal_live_min[4] = {2048, 2048, 2048, 2048};
    static int32_t cal_live_max[4] = {2048, 2048, 2048, 2048};
    static uint8_t cal_active = 0u;
    static uint8_t inited[4] = {0, 0, 0, 0};
    static uint32_t seq = 1u;
    static uint64_t next_ms = 0;

    if (now < next_ms) return;
    next_ms = now + TYVOR_CORE_PERIOD_MS;

    if (stm32_cal_cmd == 1u) {
        stm32_cal_cmd = 0u;
        cal_active = 1u;
        for (int i = 0; i < 4; ++i) {
            cal_live_min[i] = filt[i];
            cal_live_max[i] = filt[i];
        }
    } else if (stm32_cal_cmd == 2u) {
        stm32_cal_cmd = 0u;
        cal_active = 0u;
        for (int i = 0; i < 4; ++i) {
            if (cal_live_max[i] - cal_live_min[i] > 200) {
                min_cal[i] = cal_live_min[i];
                max_cal[i] = cal_live_max[i];
                if (i == 2) {
                    center_cal[i] = (min_cal[i] + max_cal[i]) / 2;
                }
            }
        }
    } else if (stm32_cal_cmd == 3u) {
        stm32_cal_cmd = 0u;
        cal_active = 0u;
        for (int i = 0; i < 4; ++i) {
            min_cal[i] = 1500;
            max_cal[i] = 2600;
            inited[i] = 0u;
        }
    }

    static const uint8_t hw_inv[4] = {1u, 0u, 0u, 1u};
    int16_t axes[4] = {0, 0, -1000, 0};
    for (int i = 0; i < 4; ++i) {
        int is_thr = (i == 2);
        uint16_t raw = 2048u;
        int has_pot = stm32_probe_adc_pin_connected(GPIOA, pin_pa[i], adc_pa[i], &raw);
        if (!has_pot) {
            axes[i] = is_thr ? -1000 : 0;
            continue;
        }
        if (!inited[i]) {
            inited[i] = 1;
            filt[i] = (int32_t)raw;
            if (!is_thr && raw >= 1500u && raw <= 2600u) {
                center_cal[i] = (int32_t)raw;
                min_cal[i] = center_cal[i] - 550;
                max_cal[i] = center_cal[i] + 550;
            }
        } else {
            filt[i] = (filt[i] * 3 + (int32_t)raw * 5) / 8;
        }

        int32_t f = filt[i];
        if (cal_active) {
            if (f < cal_live_min[i]) cal_live_min[i] = f;
            if (f > cal_live_max[i]) cal_live_max[i] = f;
        }
        if (f < min_cal[i]) min_cal[i] = (f < 20) ? 20 : f;
        if (f > max_cal[i]) max_cal[i] = (f > 4075) ? 4075 : f;

        int32_t c = center_cal[i];
        int32_t db = is_thr ? 0 : 22;
        int32_t v = 0;
        if (f < c - db) {
            int32_t span = (c - db) - min_cal[i];
            if (span < 120) span = 120;
            v = -(((c - db) - f) * 1000) / span;
        } else if (f > c + db) {
            int32_t span = max_cal[i] - (c + db);
            if (span < 120) span = 120;
            v = ((f - (c + db)) * 1000) / span;
        }
        if (v <= -985) v = -1000;
        if (v >= 985) v = 1000;
        if (hw_inv[i]) v = -v;
        if (stm32_ch_rev_mask & (1u << i)) v = -v;
        axes[i] = (int16_t)v;
    }

    /* saolalink v1 Switches (Active-LOW with Pull-Up):
     * SA: PC13 (2-pos), SB: PE15(L)/PA5(H) (3-pos), SC: PE0(L)/PD11(H) (3-pos),
     * SD: PE8 (2-pos), SE: PE7 (2-pos), SF: PA10 (2-pos) */
    int sa_low = (HAL_GPIO_ReadPin(GPIOC, GPIO_PIN_13) == GPIO_PIN_RESET);
    int sb_l   = (HAL_GPIO_ReadPin(GPIOE, GPIO_PIN_15) == GPIO_PIN_RESET);
    int sb_h   = (HAL_GPIO_ReadPin(GPIOA, GPIO_PIN_5)  == GPIO_PIN_RESET);
    int sc_l   = (HAL_GPIO_ReadPin(GPIOE, GPIO_PIN_0)  == GPIO_PIN_RESET);
    int sc_h   = (HAL_GPIO_ReadPin(GPIOD, GPIO_PIN_11) == GPIO_PIN_RESET);
    int sd_low = (HAL_GPIO_ReadPin(GPIOE, GPIO_PIN_8)  == GPIO_PIN_RESET);
    int se_low = (HAL_GPIO_ReadPin(GPIOE, GPIO_PIN_7)  == GPIO_PIN_RESET);
    int sf_low = (HAL_GPIO_ReadPin(GPIOA, GPIO_PIN_10) == GPIO_PIN_RESET);

    int8_t sw[2] = { sa_low ? 1 : 0, sc_h ? 1 : 0 };
    tyvor_input_sample_t sample = tyvor_bench_input(&tyvor_discovery_demo.core.models.active,
                                                    axes, sw, ++seq, now);
    (void)tyvor_core_input(&tyvor_discovery_demo.core, &sample, now);
    (void)tyvor_core_poll(&tyvor_discovery_demo.core, now);

    int16_t sw_sa = sa_low ? 1000 : -1000;
    if (stm32_ch_rev_mask & (1u << 4)) sw_sa = (int16_t)(-sw_sa);
    int16_t sw_sb = sb_l ? -1000 : (sb_h ? 1000 : 0);
    int16_t sw_sc = sc_l ? -1000 : (sc_h ? 1000 : 0);
    int16_t sw_sd = sd_low ? 1000 : -1000;
    int16_t sw_se = se_low ? 1000 : -1000;
    int16_t sw_sf = sf_low ? 1000 : -1000;

    /* CH6: POT_S1 on PB0 (ADC1_IN8) */
    static int32_t pot1_filt = 2048;
    static uint8_t pot1_inited = 0;
    uint16_t pot1_raw = 2048u;
    int32_t ch6_v = 0;
    if (stm32_probe_adc_pin_connected(GPIOB, 0u, ADC_CHANNEL_8, &pot1_raw)) {
        if (!pot1_inited) { pot1_inited = 1; pot1_filt = (int32_t)pot1_raw; }
        else { pot1_filt = (pot1_filt * 3 + (int32_t)pot1_raw * 5) / 8; }
        ch6_v = stm32_clamp_ch(((pot1_filt - 2048) * 1000) / 1980);
    } else {
        pot1_inited = 0;
    }

    /* CH9: POT_S2 on PA6 (ADC1_IN6) */
    static int32_t pot2_filt = 2048;
    static uint8_t pot2_inited = 0;
    uint16_t pot2_raw = 2048u;
    int16_t pot_s2 = 0;
    if (stm32_probe_adc_pin_connected(GPIOA, 6u, ADC_CHANNEL_6, &pot2_raw)) {
        if (!pot2_inited) { pot2_inited = 1; pot2_filt = (int32_t)pot2_raw; }
        else { pot2_filt = (pot2_filt * 3 + (int32_t)pot2_raw * 5) / 8; }
        pot_s2 = stm32_clamp_ch(((pot2_filt - 2048) * 1000) / 1980);
    } else {
        pot2_inited = 0;
    }

    g_stm32_ch5_val = sw_sa;
    g_stm32_ch6_val = (int16_t)ch6_v;

    /* Compute full 8-channel Transmitter Output (CRU / QUAD / FIXED / VTAIL) for CRSFv2 TX */
    int16_t rol = axes[0];
    int16_t pit = (stm32_qs_stick_mode == 1u) ? axes[2] : axes[1];
    int16_t thr = (stm32_qs_stick_mode == 1u) ? axes[1] : axes[2];
    int16_t yaw = axes[3];
    int16_t sa  = g_stm32_ch5_val;
    int16_t sb  = g_stm32_ch6_val;

    int16_t out0 = rol, out1 = pit, out2 = thr, out3 = yaw;
    if (stm32_active_model_idx == 0u) {
        int rate = (sa > 300) ? 100 : 85;
        out0 = stm32_clamp_ch(((int32_t)stm32_apply_expo(rol, 25) * rate) / 100);
        out1 = stm32_clamp_ch(((int32_t)stm32_apply_expo(pit, 25) * rate) / 100);
        out3 = stm32_clamp_ch(((int32_t)stm32_apply_expo(yaw, 20) * rate) / 100);
    } else if (stm32_active_model_idx == 1u) {
        int rate = 80 + ((int)sb * 20) / 1000;
        out0 = stm32_clamp_ch(((int32_t)stm32_apply_expo(rol, 35) * rate) / 100);
        out1 = stm32_clamp_ch(((int32_t)stm32_apply_expo(pit, 35) * rate) / 100);
        out3 = stm32_clamp_ch(((int32_t)stm32_apply_expo(yaw, 25) * rate) / 100);
    } else if (stm32_active_model_idx == 2u) {
        int rate = (sa < -300) ? 70 : ((sa > 300) ? 100 : 85);
        int32_t r_e = ((int32_t)stm32_apply_expo(rol, 20) * rate) / 100;
        int32_t p_e = ((int32_t)stm32_apply_expo(pit, 20) * rate) / 100;
        int32_t flap = ((int32_t)sb * 200) / 1000;
        out0 = stm32_clamp_ch((r_e * 75 + p_e * 75) / 100 + flap);
        out1 = stm32_clamp_ch((r_e * 75 - p_e * 75) / 100 - flap);
    } else if (stm32_active_model_idx == 3u) {
        int32_t r_e = stm32_apply_expo(rol, 20);
        int32_t p_e = stm32_apply_expo(pit, 20);
        int32_t y_e = stm32_apply_expo(yaw, 20);
        int32_t crow = ((int32_t)sb * 250) / 1000;
        out0 = stm32_clamp_ch(r_e + crow);
        out1 = stm32_clamp_ch((p_e * 75 + y_e * 75) / 100);
        out3 = stm32_clamp_ch((p_e * 75 - y_e * 75) / 100);
    }

    if (stm32_qs_thr_lock && g_stm32_ch5_val < -300) {
        out2 = -1000;
    }

    g_stm32_ch5_val = sw_sa;
    g_stm32_ch6_val = (int16_t)ch6_v;
    /* Pure independent transmitter channels: CH7 = Switch SB, CH8 = Switch SC (functions set on Drone FC) */
    g_stm32_ch7_val = sw_sb;
    g_stm32_ch8_val = sw_sc;

    /* Pack CH9 (Pot S2) and CH10 (Switch SD) into active.id so UI CH View displays all 10 channels */
    uint32_t u_ch9  = (uint32_t)(pot_s2 + 1000) & 0xFFFu;
    uint32_t u_ch10 = (uint32_t)(sw_sd  + 1000) & 0xFFFu;
    tyvor_discovery_demo.core.models.active.id = (1u << 30) | (u_ch10 << 12) | u_ch9;

    /* If Drone FC or ELRS TX module is replying on PC7, forward status in model_name.
     * Continuous Bind stays active indefinitely until RX links up or user presses Cancel! */
    if (!crsf_link.binding_active && stm32_qs_bind_on) {
        /* RX just bound & linked inside tyvor_crsf_poll -> sync stm32_qs_bind_on */
        stm32_qs_bind_on = 0u;
    }
    memset(tyvor_discovery_demo.core.models.active.name, 0, TYVOR_MODEL_NAME_CAP);
    if (crsf_link.wifi_active) {
        memcpy(tyvor_discovery_demo.core.models.active.name, "FM:WIFI ON", 10);
    } else if (crsf_link.binding_active || stm32_qs_bind_on) {
        if (crsf_link.bind_ack_count > 0u) {
            memcpy(tyvor_discovery_demo.core.models.active.name, "FM:BIND ACK", 11);
        } else {
            memcpy(tyvor_discovery_demo.core.models.active.name, "FM:BINDING..", 12);
        }
    } else if (tyvor_crsf_telem_live(&crsf_link, now)) {
        if (crsf_link.flight_mode[0] != '\0') {
            snprintf(tyvor_discovery_demo.core.models.active.name, TYVOR_MODEL_NAME_CAP,
                     "FM:%.11s", crsf_link.flight_mode);
        } else if (crsf_link.elrs_flags & 0x01u) {
            memcpy(tyvor_discovery_demo.core.models.active.name, "FM:RX BOUND", 11);
        } else {
            snprintf(tyvor_discovery_demo.core.models.active.name, TYVOR_MODEL_NAME_CAP,
                     "FM:B%uW%uQ%u",
                     (unsigned)(crsf_link.bind_param_id % 100u),
                     (unsigned)(crsf_link.wifi_param_id % 100u),
                     (unsigned)(uart_bridge.read_requests % 100u));
        }
    } else if (crsf_raw_rx_bytes > 0u) {
        snprintf(tyvor_discovery_demo.core.models.active.name, TYVOR_MODEL_NAME_CAP,
                 "ELRS:%lu/%lu",
                 (unsigned long)(crsf_link.rx_frames % 1000u),
                 (unsigned long)(crsf_raw_rx_bytes % 10000u));
    } else {
        memcpy(tyvor_discovery_demo.core.models.active.name, "BENCH MODEL A", 13);
    }

    tyvor_discovery_demo.core.desired[0]  = out0;
    tyvor_discovery_demo.core.desired[1]  = out1;
    tyvor_discovery_demo.core.desired[2]  = out2;
    tyvor_discovery_demo.core.desired[3]  = out3;
    tyvor_discovery_demo.core.channels[4] = g_stm32_ch5_val;
    tyvor_discovery_demo.core.desired[4]  = g_stm32_ch5_val;
    tyvor_discovery_demo.core.channels[5] = g_stm32_ch6_val;
    tyvor_discovery_demo.core.desired[5]  = g_stm32_ch6_val;
    tyvor_discovery_demo.core.channels[6] = g_stm32_ch7_val;
    tyvor_discovery_demo.core.desired[6]  = g_stm32_ch7_val;
    tyvor_discovery_demo.core.channels[7] = g_stm32_ch8_val;
    tyvor_discovery_demo.core.desired[7]  = g_stm32_ch8_val;

    /* Pack full 12-Channel (4 Gimbal + 2 Pots + 6 Switches) + CH13..CH16 into CRSFv2 TX array */
    g_stm32_crsf_ch[0]  = out0;           /* CH1: Roll / Elevon-L */
    g_stm32_crsf_ch[1]  = out1;           /* CH2: Pitch / Elevon-R / VTail-L */
    g_stm32_crsf_ch[2]  = out2;           /* CH3: Throttle */
    g_stm32_crsf_ch[3]  = out3;           /* CH4: Yaw / VTail-R */
    g_stm32_crsf_ch[4]  = sw_sa;          /* CH5: Switch SA */
    g_stm32_crsf_ch[5]  = (int16_t)ch6_v; /* CH6: Pot S1 */
    g_stm32_crsf_ch[6]  = g_stm32_ch7_val;/* CH7: Switch SB / Mode */
    g_stm32_crsf_ch[7]  = g_stm32_ch8_val;/* CH8: Switch SC / ARM */
    g_stm32_crsf_ch[8]  = pot_s2;         /* CH9: Pot S2 (PC3) */
    g_stm32_crsf_ch[9]  = sw_sd;          /* CH10: Switch SD (PB9/PB8) */
    g_stm32_crsf_ch[10] = sw_se;          /* CH11: Switch SE (PB7/PB6) */
    g_stm32_crsf_ch[11] = sw_sf;          /* CH12: Switch SF (PB5/PB4) */
    for (int k = 12; k < 15; ++k) g_stm32_crsf_ch[k] = 0;
    g_stm32_crsf_ch[15] = stm32_qs_finder_on ? 1000 : -1000; /* CH16 (AUX12): Finder Beeper */

    tyvor_discovery_demo.next_input_ms = now + 100u;      /* Prevent synthetic bench input overwrite */
    tyvor_discovery_demo.next_telemetry_ms = now + 1000u; /* Prevent synthetic bench telemetry overwrite; real CRSFv2 only */
}

static void service_core_and_uart(void) {
    if (!tyvor_discovery_demo.core.initialized) return;
    uint64_t target = board_millis();
    while (tyvor_discovery_demo.last_poll_ms + TYVOR_CORE_PERIOD_MS <= target) {
        uint64_t step = tyvor_discovery_demo.last_poll_ms + TYVOR_CORE_PERIOD_MS;
        (void)discovery_demo_poll(&tyvor_discovery_demo, step, 0);
        tyvor_core_bridge_poll(&uart_bridge, step);
        if (!external_uart_peer) {
            tyvor_ui_endpoint_poll(&ui_endpoint, step);
        }
    }
    if (target >= tyvor_discovery_demo.last_poll_ms) {
        (void)discovery_demo_poll(&tyvor_discovery_demo, target, 0);
    }
    stm32_poll_gimbal_adc(target);

    /* Service CRSFv2 2-way link on USART6 (RX telemetry + TX RC channels) */
    while (crsf_rx_tail != crsf_rx_head) {
        uint8_t b = crsf_rx_ring[crsf_rx_tail];
        __DMB();
        crsf_rx_tail = (uint16_t)((crsf_rx_tail + 1u) & 255u);
        int crsf_ret = tyvor_crsf_feed_byte(&crsf_link, b, target);
        if (crsf_ret == 1) {
            (void)tyvor_core_telemetry(&tyvor_discovery_demo.core, &crsf_link.telem, target);
        }
    }
    static uint8_t prev_crsf_live = 0u;
    int crsf_live_now = tyvor_crsf_telem_live(&crsf_link, target);
    if (crsf_live_now) {
        prev_crsf_live = 1u;
    } else if (prev_crsf_live) {
        prev_crsf_live = 0u;
        tyvor_telemetry_sample_t clr = {0};
        clr.present = (uint8_t)(TYVOR_T_RSSI | TYVOR_T_LQ);
        clr.values.valid = 0u;
        clr.sampled_ms = target;
        (void)tyvor_core_telemetry(&tyvor_discovery_demo.core, &clr, target);
    }
    int crsf_cmd_sent = tyvor_crsf_poll(&crsf_link, target);
    if (!crsf_cmd_sent && stm32_pending_elrs_mask != 0u) {
        if ((stm32_pending_elrs_mask & 0x01u) && crsf_link.power_param_id > 0u) {
            static const uint16_t k_mw[5] = {50u, 100u, 200u, 400u, 500u};
            stm32_pending_elrs_mask &= (uint8_t)~0x01u;
            (void)tyvor_crsf_set_power_mw(&crsf_link, k_mw[stm32_qs_power_idx % 5u]);
            crsf_cmd_sent = 1;
        } else if ((stm32_pending_elrs_mask & 0x02u) && crsf_link.rate_param_id > 0u) {
            static const uint16_t k_hz[4] = {50u, 150u, 250u, 500u};
            stm32_pending_elrs_mask &= (uint8_t)~0x02u;
            (void)tyvor_crsf_set_rate_hz(&crsf_link, k_hz[stm32_qs_rate_idx & 3u]);
            crsf_cmd_sent = 1;
        } else if ((stm32_pending_elrs_mask & 0x04u) && crsf_link.tlm_param_id > 0u) {
            static const uint16_t k_tlm[4] = {2u, 16u, 64u, 128u};
            stm32_pending_elrs_mask &= (uint8_t)~0x04u;
            (void)tyvor_crsf_set_tlm_ratio(&crsf_link, k_tlm[stm32_qs_telem_idx & 3u]);
            crsf_cmd_sent = 1;
        } else if ((stm32_pending_elrs_mask & 0x08u) && crsf_link.model_match_param_id > 0u) {
            stm32_pending_elrs_mask &= (uint8_t)~0x08u;
            (void)tyvor_crsf_send_param(&crsf_link, crsf_link.model_match_param_id, stm32_qs_model_match ? 1u : 0u);
            crsf_cmd_sent = 1;
        }
    }
    if (!crsf_cmd_sent && crsf_link.wifi_seq_step == 0u && !crsf_link.wifi_active &&
        (stm32_qs_rf_on || crsf_link.binding_active || crsf_link.bind_seq_step > 0u)) {
        uint16_t period = crsf_rate_period_ms[stm32_qs_rate_idx & 3u];
        if ((target - crsf_last_rc_ms) >= period) {
            crsf_last_rc_ms = target;
            /* Transmit full 16-channel CRSFv2 frame (CH1..CH12 mapped to 2 Gimbals + 2 Pots + 6 Switches) */
            (void)tyvor_crsf_send_rc(&crsf_link, g_stm32_crsf_ch, 16u);
        }
    }

    tyvor_async_tx_poll(&tx_queue, target);
    uint8_t rx_buf[64];
    int rx_err = 0;
    size_t rx_n = uart_read_bytes_local(rx_buf, sizeof(rx_buf), &rx_err);
    if (rx_err) {
        tyvor_bench_transport_error(&uart_transport, &uart_bridge.transport.link, rx_err == 2);
    } else if (rx_n) {
        external_uart_peer = 1;
        /* Allow high-rate (~60-75 Hz) snapshot reads across 460800 bps UART2 link */
        if (uart_bridge.last_read_ms && target >= uart_bridge.last_read_ms &&
            (target - uart_bridge.last_read_ms) >= 12u) {
            uart_bridge.last_read_ms = 0;
        }
        (void)tyvor_bench_transport_receive(&uart_transport, rx_buf, rx_n, target, receive_core_cb, &uart_bridge);
    }
    /* Keep USART2 locked on PD5 (TX) / PD6 (RX) so PA2/PA3 stay dedicated to Left Gimbal ADC! */

    /* Stream snapshot fragments at full 460800 bps speed (~1-2ms spacing instead of 10ms) */
    if (uart_bridge.response_active && uart_bridge.next_tx_ms > target + 2u) {
        uart_bridge.next_tx_ms = target;
    }
    tyvor_core_bridge_poll(&uart_bridge, target);
    if (uart_bridge.response_active && uart_bridge.next_tx_ms > target + 2u) {
        uart_bridge.next_tx_ms = target + 1u;
    }
    if (!external_uart_peer) {
        tyvor_ui_endpoint_poll(&ui_endpoint, target);
    }
    tyvor_async_tx_poll(&tx_queue, board_millis());

    /* Poll SD Card hot-plug & mount state (PD9 SD_DETECT_N + SPI2) */
    tyvor_sd_poll(target);

    /* HEARTBEAT LED on PE1:
     * - No SD card:      1 Hz steady blink (500ms ON / 500ms OFF)
     * - SD READY (OK):   Double-pulse heartbeat (2 quick blinks every 1s)
     * - SD ERROR:        Fast 5 Hz blink (100ms ON / 100ms OFF) */
    uint8_t hb_on = 0;
    uint32_t t_mod = (uint32_t)(target % 1000u);
    if (g_tyvor_sd_info.state == TYVOR_SD_STATE_READY) {
        hb_on = (t_mod < 100u || (t_mod >= 200u && t_mod < 300u)) ? 1u : 0u;
    } else if (g_tyvor_sd_info.state == TYVOR_SD_STATE_ERROR) {
        hb_on = ((target / 100u) & 1u) ? 1u : 0u;
    } else {
        hb_on = (t_mod < 500u) ? 1u : 0u;
    }
    HAL_GPIO_WritePin(HEARTBEAT_PORT, HEARTBEAT_PIN, hb_on ? GPIO_PIN_SET : GPIO_PIN_RESET);
    (void)HAL_IWDG_Refresh(&hiwdg);
}

int main(void) {
    (void)lvgl_tick_cb;
    (void)ui_micros_cb;
    (void)ili9341_init;
    (void)tft_write_region;
    (void)lvgl_touch_read_cb;
    (void)select_next_model;

    if (hardware_init() != 0) {
        __HAL_RCC_GPIOE_CLK_ENABLE();
        for (;;) {
            HAL_GPIO_TogglePin(HEARTBEAT_PORT, HEARTBEAT_PIN);
            for (volatile uint32_t d = 0; d < 200000u; ++d) __NOP();
        }
    }

    /* Initialize Core TX15 in stationary SAFE mode (no auto-moving sticks!) */
    uint64_t now = board_millis();
    (void)discovery_demo_init(&tyvor_discovery_demo, now, 0);
    tyvor_discovery_demo.mode = DISCOVERY_SAFE;
    tyvor_telemetry_init(&tyvor_discovery_demo.core.telemetry);
    tyvor_discovery_demo.next_telemetry_ms = now + 10000u;

    tyvor_bench_transport_init(&uart_transport, uart_write_cb, NULL, 1);
    (void)tyvor_core_bridge_init(&uart_bridge, &tyvor_discovery_demo.core,
                                 UINT64_C(0x5459564F52444953),
                                 tyvor_bench_transport_write, &uart_transport, now);
    tyvor_bridge_set_read_service(&uart_bridge.transport, on_remote_ui_request, NULL);
    (void)tyvor_ui_endpoint_init(&ui_endpoint,
                                 UINT64_C(0x5459564F52554933),
                                 ui_endpoint_write_cb, NULL, now);

    for (;;) {
        service_core_and_uart();
    }
}

void HardFault_Handler(void)  { HEARTBEAT_PORT->BSRR = HEARTBEAT_PIN; for (;;) __NOP(); }
void MemManage_Handler(void)  { HEARTBEAT_PORT->BSRR = HEARTBEAT_PIN; for (;;) __NOP(); }
void BusFault_Handler(void)   { HEARTBEAT_PORT->BSRR = HEARTBEAT_PIN; for (;;) __NOP(); }
void UsageFault_Handler(void) { HEARTBEAT_PORT->BSRR = HEARTBEAT_PIN; for (;;) __NOP(); }
void NMI_Handler(void)        { HEARTBEAT_PORT->BSRR = HEARTBEAT_PIN; for (;;) __NOP(); }
