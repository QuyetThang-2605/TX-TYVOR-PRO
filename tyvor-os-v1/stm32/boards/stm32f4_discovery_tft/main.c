#include "stm32f4xx_hal.h"
#include "discovery_demo.h"
#include "tyvor_core_bridge.h"
#include "tyvor_ui_endpoint.h"
#include "tyvor_bench_transport.h"
#include "tyvor_async_tx.h"
#include "tyvor_crsf.h"
#include "tyvor_sd_spi.h"
#include "tyvor_ext_wire.h"
#include "tyvor_flash_store.h"
#include "tyvor_v2_hw.h"
#include "ui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * PIN MAPPING — TYVOR PRO V2 / MAIN MCU (STM32F407VETx, 12MHz HSE)
 * Verified against saolalink v2.kicad_sch (Rev V2-WIP, 9 sheets)
 * ============================================================================
 *  - HSE Crystal:   PH0/PH1 = 12 MHz (PLL: M=6, N=168, P=2 -> 168 MHz, Q=7 -> 48 MHz)
 *  - POWER_HOLD:    PD0 (Output HIGH immediately on boot), BTN_POWER = PD1 (Active-LOW)
 *  - HEARTBEAT LED: PE1 (Output PP, D13)
 *  - Gimbals ADC1:  PA0=R_V(IN0), PA1=R_H(IN1), PA2=L_V(IN2), PA3=L_H(IN3)
 *  - Pots & Bat:    PA5=POT_S1(IN5), PB0=POT_S2(IN8), PC0=MAIN_BAT_SENSE(IN10, 100k/47k)
 *  - Switches:      SA=PC13, SB=PE15(L)/PA6(H), SC=PE0(L)/PD11(H), SD=PE8, EXIT=PC5
 *  - Trims T1-T4:   T1=PE3(DEC)/PE4(INC), T2=PD15(DEC)/PD14(INC),
 *                   T3=PC3(DEC)/PC1(INC), T4=PE5(DEC)/PE6(INC)
 *  - HMI UART Link: USART2 PD5(HMI_UART_TX)/PD6(HMI_UART_RX) @ 460800 8N1 (Protocol v2)
 *                   PD4=HMI_RST_ASSERT(LOW=run), PD3=HMI_BOOT_ASSERT(LOW=run)
 *  - INT RF (ELRS): USART1 PB6(TX)/PB7(RX) @ 400kbps CRSFv2, PB1=BOOT(H), PC4=PWR_EN(H)
 *  - EXT RF (res):  USART6 PC6(TX)/PC7(RX), PD8=EXT_RF_EN
 *  - 6-Axis IMU:    I2C2 PB10(SCL)/PB11(SDA), PE2(INT1), LSM6DS3TR-C @ 0x6A
 *  - SD Card SPI2:  PB12(CS), PB13(SCK), PB14(MISO), PB15(MOSI), PD9(SD_DETECT_N)
 *  - Audio & RGB:   PA4=AUDIO_ANALOG, PE12=AUDIO_AMP_MUTE(LOW), PA7=LED_STRIP_DATA(LOW)
 *  - USB / Charger: PA9=USB_VBUS_SENSE, PB5=USB_CHARGE_STATUS, PB9=USB_AUTO_CHG_OK
 * ========================================================================== */

#define HEARTBEAT_PORT  GPIOE
#define HEARTBEAT_PIN   GPIO_PIN_1
#define PWR_HOLD_PORT   GPIOD
#define PWR_HOLD_PIN    GPIO_PIN_0
#define HMI_BOOT_PORT   GPIOD
#define HMI_BOOT_PIN    GPIO_PIN_3
#define HMI_RST_PORT    GPIOD
#define HMI_RST_PIN     GPIO_PIN_4
#define INT_RF_EN_PORT  GPIOC
#define INT_RF_EN_PIN   GPIO_PIN_4
#define EXT_RF_EN_PORT  GPIOD
#define EXT_RF_EN_PIN   GPIO_PIN_8
#define AUDIO_MUTE_PORT GPIOE
#define AUDIO_MUTE_PIN  GPIO_PIN_12

void _init(void) {}
void _fini(void) {}

static discovery_demo_t tyvor_discovery_demo_inst;
#define tyvor_discovery_demo tyvor_discovery_demo_inst
static ADC_HandleTypeDef hadc1;
static UART_HandleTypeDef huart1;
static UART_HandleTypeDef huart2;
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

static void service_core_and_uart(void);

/* ============================================================================
 * USART2 (PD5 HMI_UART_TX / PD6 HMI_UART_RX) PROTOCOL V2 BRIDGE (TYVOR PRO V2)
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
    __HAL_UART_CLEAR_FLAG(&huart2, UART_FLAG_TC);
    __DMB();
    __HAL_UART_ENABLE_IT(&huart2, UART_IT_TXE);
    __set_PRIMASK(mask);
    return 0;
}

static int uart_tx_state(void *ctx) { (void)ctx; return tx_busy ? 0 : 1; }

static void uart_tx_abort(void *ctx) {
    (void)ctx;
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    __HAL_UART_DISABLE_IT(&huart2, UART_IT_TXE);
    __HAL_UART_DISABLE_IT(&huart2, UART_IT_TC);
    tx_busy = 0;
    tx_bytes = NULL;
    __DMB();
    __set_PRIMASK(mask);
}

static int uart_write_cb(void *ctx, const uint8_t *bytes, uint16_t n) {
    (void)ctx;
    if (!bytes || !n || n > TYVOR_FRAME_MAX) return -1;
    /* Transmit Protocol v2 frame directly to ESP32-S3 over physical USART2 TX (PD5 HMI_UART_TX) */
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

void USART2_IRQHandler(void) {
    uint32_t sr = USART2->SR;
    if (sr & (USART_SR_RXNE | USART_SR_ORE | USART_SR_FE | USART_SR_NE | USART_SR_PE)) {
        uint8_t b = (uint8_t)USART2->DR;
        if (!(sr & (USART_SR_FE | USART_SR_NE | USART_SR_PE))) {
            uint16_t next = (uint16_t)((rx_head + 1u) & 255u);
            if (next != rx_tail) {
                rx_ring[rx_head] = b;
                __DMB();
                rx_head = next;
            }
        }
    }
    if ((USART2->SR & USART_SR_TXE) && (USART2->CR1 & USART_CR1_TXEIE)) {
        if (tx_busy && tx_index < tx_length) USART2->DR = tx_bytes[tx_index++];
        if (tx_index >= tx_length) {
            __HAL_UART_DISABLE_IT(&huart2, UART_IT_TXE);
            __HAL_UART_ENABLE_IT(&huart2, UART_IT_TC);
        }
    }
    if ((USART2->SR & USART_SR_TC) && (USART2->CR1 & USART_CR1_TCIE)) {
        __HAL_UART_DISABLE_IT(&huart2, UART_IT_TC);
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
 * CRSFv2 NON-BLOCKING INTERRUPT TX/RX — USART1 (INT RF) & USART6 (EXT RF)
 * ========================================================================== */
static tyvor_crsf_t crsf_link;
static volatile uint8_t crsf_rx_ring[256];
static volatile uint16_t crsf_rx_head = 0;
static volatile uint16_t crsf_rx_tail = 0;
static uint64_t crsf_last_rc_ms = 0;
static const uint16_t crsf_rate_period_ms[4] = {20u, 7u, 4u, 2u}; /* 50/150/250/500 Hz */

static volatile uint32_t crsf_raw_rx_bytes = 0;
static uint8_t crsf_tx_buf[64];
static volatile uint16_t crsf_tx_idx = 0;
static volatile uint16_t crsf_tx_len = 0;
static volatile uint8_t crsf_tx_busy = 0;
static uint8_t stm32_qs_ext_tx = 0; /* 0 = INT RF (USART1), 1 = EXT RF (USART6) */

static void crsf_apply_rf_power_pins(void) {
    /* Strictly isolate INT RF (PC4) vs EXT RF (PD8) power rails */
    HAL_GPIO_WritePin(INT_RF_EN_PORT, INT_RF_EN_PIN, stm32_qs_ext_tx ? GPIO_PIN_RESET : GPIO_PIN_SET);
    HAL_GPIO_WritePin(EXT_RF_EN_PORT, EXT_RF_EN_PIN, stm32_qs_ext_tx ? GPIO_PIN_SET : GPIO_PIN_RESET);
}

void USART1_IRQHandler(void) {
    uint32_t sr = USART1->SR;
    if (sr & (USART_SR_RXNE | USART_SR_ORE | USART_SR_FE | USART_SR_NE | USART_SR_PE)) {
        uint8_t b = (uint8_t)USART1->DR;
        if (!stm32_qs_ext_tx) {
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
    if ((USART1->SR & USART_SR_TXE) && (USART1->CR1 & USART_CR1_TXEIE)) {
        if (crsf_tx_busy && crsf_tx_idx < crsf_tx_len) {
            USART1->DR = crsf_tx_buf[crsf_tx_idx++];
        }
        if (crsf_tx_idx >= crsf_tx_len) {
            __HAL_UART_DISABLE_IT(&huart1, UART_IT_TXE);
            __HAL_UART_ENABLE_IT(&huart1, UART_IT_TC);
        }
    }
    if ((USART1->SR & USART_SR_TC) && (USART1->CR1 & USART_CR1_TCIE)) {
        __HAL_UART_DISABLE_IT(&huart1, UART_IT_TC);
        __DMB();
        crsf_tx_busy = 0;
    }
}

void USART6_IRQHandler(void) {
    uint32_t sr = USART6->SR;
    if (sr & (USART_SR_RXNE | USART_SR_ORE | USART_SR_FE | USART_SR_NE | USART_SR_PE)) {
        uint8_t b = (uint8_t)USART6->DR;
        if (stm32_qs_ext_tx) {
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
    if ((USART6->SR & USART_SR_TXE) && (USART6->CR1 & USART_CR1_TXEIE)) {
        if (crsf_tx_busy && crsf_tx_idx < crsf_tx_len) {
            USART6->DR = crsf_tx_buf[crsf_tx_idx++];
        }
        if (crsf_tx_idx >= crsf_tx_len) {
            __HAL_UART_DISABLE_IT(&huart6, UART_IT_TXE);
            __HAL_UART_ENABLE_IT(&huart6, UART_IT_TC);
        }
    }
    if ((USART6->SR & USART_SR_TC) && (USART6->CR1 & USART_CR1_TCIE)) {
        __HAL_UART_DISABLE_IT(&huart6, UART_IT_TC);
        __DMB();
        crsf_tx_busy = 0;
    }
}

static int crsf_uart_tx(void *ctx, const uint8_t *bytes, size_t len) {
    (void)ctx;
    if (!bytes || !len || len > sizeof(crsf_tx_buf)) return -1;
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    if (crsf_tx_busy) {
        __set_PRIMASK(mask);
        return -1;
    }
    memcpy(crsf_tx_buf, bytes, len);
    crsf_tx_idx = 0;
    crsf_tx_len = (uint16_t)len;
    crsf_tx_busy = 1;
    UART_HandleTypeDef *active_huart = stm32_qs_ext_tx ? &huart6 : &huart1;
    __HAL_UART_CLEAR_FLAG(active_huart, UART_FLAG_TC);
    __DMB();
    __HAL_UART_ENABLE_IT(active_huart, UART_IT_TXE);
    __set_PRIMASK(mask);
    return 0;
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

    /* Immediately latch POWER_HOLD (PD0 = HIGH) and release ESP32-S3 HMI_RST/BOOT (PD4/PD3 = LOW) */
    __HAL_RCC_GPIOD_CLK_ENABLE();
    __HAL_RCC_GPIOE_CLK_ENABLE();
    GPIO_InitTypeDef g = {0};
    g.Pin = PWR_HOLD_PIN | HMI_BOOT_PIN | HMI_RST_PIN;
    g.Mode = GPIO_MODE_OUTPUT_PP;
    g.Pull = GPIO_NOPULL;
    g.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(GPIOD, &g);
    HAL_GPIO_WritePin(PWR_HOLD_PORT, PWR_HOLD_PIN, GPIO_PIN_SET);
    HAL_GPIO_WritePin(HMI_BOOT_PORT, HMI_BOOT_PIN, GPIO_PIN_RESET);
    HAL_GPIO_WritePin(HMI_RST_PORT, HMI_RST_PIN, GPIO_PIN_RESET);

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
    __HAL_RCC_USART2_CLK_ENABLE();
    __HAL_RCC_USART6_CLK_ENABLE();

    /* SD Card SPI2 (PB12=CS, PB13=SCK, PB14=MISO, PB15=MOSI, PD9=SD_DETECT_N) */
    tyvor_sd_init_gpio_spi();

    /* Safe Control Outputs (TYVOR PRO V2):
     * - PA7  = LED_STRIP_DATA (LOW at startup per WS2812B-V5 hardware note)
     * - PB1  = INT_RF_BOOT (HIGH = normal ELRS boot)
     * - PC4  = INT_RF_POWER_EN (HIGH = power internal ELRS TX via Q7/Q8)
     * - PD8  = RESERVED_EXT_RF_EN (LOW at boot; enabled only when EXT TX selected)
     * - PE12 = AUDIO_AMP_MUTE (LOW) */
    g.Mode = GPIO_MODE_OUTPUT_PP;
    g.Pull = GPIO_NOPULL;
    g.Speed = GPIO_SPEED_FREQ_LOW;

    g.Pin = GPIO_PIN_7;
    HAL_GPIO_Init(GPIOA, &g);
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_7, GPIO_PIN_RESET);

    g.Pin = GPIO_PIN_1;
    HAL_GPIO_Init(GPIOB, &g);
    HAL_GPIO_WritePin(GPIOB, GPIO_PIN_1, GPIO_PIN_SET);

    g.Pin = GPIO_PIN_4;
    HAL_GPIO_Init(GPIOC, &g);
    HAL_GPIO_WritePin(GPIOC, GPIO_PIN_4, GPIO_PIN_SET);

    g.Pin = GPIO_PIN_8;
    HAL_GPIO_Init(GPIOD, &g);
    HAL_GPIO_WritePin(GPIOD, GPIO_PIN_8, GPIO_PIN_RESET);

    g.Pin = GPIO_PIN_12;
    HAL_GPIO_Init(GPIOE, &g);
    HAL_GPIO_WritePin(GPIOE, GPIO_PIN_12, GPIO_PIN_RESET);

    /* Switches, Buttons, Trims & Charger Status (TYVOR PRO V2, Active-LOW with external 10k Pull-Up):
     * - GPIOA: PA6 (SW_SB_H)
     * - GPIOB: PB5 (USB_CHARGE_STATUS), PB9 (USB_AUTO_CHG_OK — GPIO input only, never I2C!)
     * - GPIOC: PC1 (TRIM_T3_INC), PC3 (TRIM_T3_DEC), PC5 (BTN_EXIT), PC13 (SW_SA)
     * - GPIOD: PD1 (BTN_POWER), PD11 (SW_SC_H), PD14 (TRIM_T2_INC), PD15 (TRIM_T2_DEC)
     * - GPIOE: PE0 (SW_SC_L), PE2 (IMU_INT1), PE3 (TRIM_T1_DEC), PE4 (TRIM_T1_INC),
     *          PE5 (TRIM_T4_DEC), PE6 (TRIM_T4_INC), PE8 (SW_SD), PE15 (SW_SB_L) */
    g.Mode = GPIO_MODE_INPUT;
    g.Pull = GPIO_PULLUP;

    g.Pin = GPIO_PIN_6;
    HAL_GPIO_Init(GPIOA, &g);

    g.Pin = GPIO_PIN_5 | GPIO_PIN_9;
    HAL_GPIO_Init(GPIOB, &g);

    g.Pin = GPIO_PIN_1 | GPIO_PIN_3 | GPIO_PIN_5 | GPIO_PIN_13;
    HAL_GPIO_Init(GPIOC, &g);

    g.Pin = GPIO_PIN_1 | GPIO_PIN_11 | GPIO_PIN_14 | GPIO_PIN_15;
    HAL_GPIO_Init(GPIOD, &g);

    g.Pin = GPIO_PIN_0 | GPIO_PIN_2 | GPIO_PIN_3 | GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_6 |
            GPIO_PIN_8 | GPIO_PIN_15;
    HAL_GPIO_Init(GPIOE, &g);

    /* USB_VBUS_SENSE (PA9): Floating input (10k/10k external divider) */
    g.Pin = GPIO_PIN_9;
    g.Pull = GPIO_NOPULL;
    HAL_GPIO_Init(GPIOA, &g);

    /* Analog Inputs (ADC1 — TYVOR PRO V2):
     * - PA0=GIMBAL_R_V(IN0), PA1=GIMBAL_R_H(IN1), PA2=GIMBAL_L_V(IN2), PA3=GIMBAL_L_H(IN3)
     * - PA4=AUDIO_ANALOG, PA5=POT_S1(IN5)
     * - PB0=POT_S2(IN8)
     * - PC0=MAIN_BAT_SENSE(IN10) */
    g.Mode = GPIO_MODE_ANALOG;
    g.Pull = GPIO_NOPULL;

    g.Pin = GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_3 | GPIO_PIN_4 | GPIO_PIN_5;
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

    /* USART2: PD5 (HMI_UART_TX -> ESP32 GPIO44), PD6 (HMI_UART_RX <- ESP32 GPIO43) @ 460800 8N1
     * Leaves PB10/PB11 completely free for I2C2 6-Axis IMU (LSM6DS3TR-C @ 0x6A)! */
    g.Pin = GPIO_PIN_5 | GPIO_PIN_6;
    g.Mode = GPIO_MODE_AF_PP;
    g.Pull = GPIO_PULLUP;
    g.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    g.Alternate = GPIO_AF7_USART2;
    HAL_GPIO_Init(GPIOD, &g);

    huart2.Instance = USART2;
    huart2.Init.BaudRate = 460800;
    huart2.Init.WordLength = UART_WORDLENGTH_8B;
    huart2.Init.StopBits = UART_STOPBITS_1;
    huart2.Init.Parity = UART_PARITY_NONE;
    huart2.Init.Mode = UART_MODE_TX_RX;
    huart2.Init.HwFlowCtl = UART_HWCONTROL_NONE;
    huart2.Init.OverSampling = UART_OVERSAMPLING_16;
    if (HAL_UART_Init(&huart2) == HAL_OK) {
        tyvor_async_tx_init(&tx_queue, uart_tx_start, uart_tx_state, uart_tx_abort, NULL);
        HAL_NVIC_SetPriority(USART2_IRQn, 5, 0);
        HAL_NVIC_EnableIRQ(USART2_IRQn);
        __HAL_UART_ENABLE_IT(&huart2, UART_IT_RXNE);
        __HAL_UART_ENABLE_IT(&huart2, UART_IT_ERR);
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
static uint8_t stm32_qs_thr_lock = 1;
static uint8_t stm32_qs_stick_mode = 2;
static uint8_t stm32_ch_rev_mask = 0u; /* bit0=CH1, bit1=CH2, bit2=CH3, bit3=CH4, bit4=CH5 */
static uint8_t stm32_active_model_idx = 0;  /* 0..15 (full 16-model ID for ELRS Model Match) */
static uint8_t stm32_active_mixer_type = 0; /* 0=CRU, 1=QUAD, 2=FIXED, 3=VTAIL */
static uint8_t stm32_pending_elrs_mask = 0; /* bit0=pwr, bit1=rate, bit2=tlm, bit3=mm */
static uint8_t stm32_cal_cmd = 0; /* 0=none, 1=start, 2=save, 3=reset */

typedef struct {
    uint8_t rev;      /* 0=NOR, 1=REV */
    int8_t  subtrim;  /* -50..+50 (%) */
    uint8_t min_pct;  /* 50..100 (%) */
    uint8_t max_pct;  /* 50..100 (%) */
} stm32_ch_cfg_t;

static stm32_ch_cfg_t stm32_ch_cfg[10] = {
    {0, 0, 100, 100}, {0, 0, 100, 100}, {0, 0, 100, 100}, {0, 0, 100, 100}, {0, 0, 100, 100},
    {0, 0, 100, 100}, {0, 0, 100, 100}, {0, 0, 100, 100}, {0, 0, 100, 100}, {0, 0, 100, 100}
};

/* Persistent gimbal calibration arrays (loaded from STM32 Flash Sector 7 at boot) */
static int32_t g_cal_center[4] = {2048, 2048, 2048, 2048};
static int32_t g_cal_min[4]    = {1500, 1500, 1500, 1500};
static int32_t g_cal_max[4]    = {2600, 2600, 2600, 2600};
static uint8_t g_cal_loaded_from_flash = 0u;
static uint8_t g_nv_save_pending = 0u;
static uint64_t g_nv_save_after_ms = 0u;
static uint16_t g_tx_bat_mv = 0u;
static uint8_t stm32_off_charging_mode = 0u; /* 1 = Transmitter OFF & USB-C Charging screen active */

static int16_t stm32_clamp_ch(int32_t v) {
    if (v < -1000) return -1000;
    if (v > 1000) return 1000;
    return (int16_t)v;
}

static int16_t stm32_apply_ch_cfg(int ch, int16_t raw) {
    if (ch < 0 || ch >= 10) return raw;
    const stm32_ch_cfg_t *c = &stm32_ch_cfg[ch];
    int32_t v = raw;
    if (c->rev) v = -v;
    /* Scale negative side by min_pct and positive side by max_pct */
    if (v < 0) v = (v * (int32_t)c->min_pct) / 100;
    else       v = (v * (int32_t)c->max_pct) / 100;
    /* Apply subtrim (-50..+50% -> -500..+500) */
    v += (int32_t)c->subtrim * 10;
    return stm32_clamp_ch(v);
}

static void on_remote_ext_cfg(void *ctx, const uint8_t *pl, uint8_t len, uint64_t now) {
    (void)ctx;
    (void)now;
    if (!pl || len < 5u || pl[0] != TYVOR_EXT_MAGIC0 || pl[1] != TYVOR_EXT_CFG_MAGIC1) return;
    if (pl[2] == TYVOR_EXT_CFG_CH && len >= 8u) {
        uint8_t ch = pl[3];
        if (ch < 10u) {
            uint8_t rev = (pl[4] & 0x01u) ? 1u : 0u;
            int8_t  sub = (int8_t)pl[5];
            uint8_t mn  = pl[6];
            uint8_t mx  = pl[7];
            if (sub < -50) sub = -50;
            if (sub > 50)  sub = 50;
            if (mn < 50u)  mn = 50u;
            if (mn > 100u) mn = 100u;
            if (mx < 50u)  mx = 50u;
            if (mx > 100u) mx = 100u;
            stm32_ch_cfg[ch].rev     = rev;
            stm32_ch_cfg[ch].subtrim = sub;
            stm32_ch_cfg[ch].min_pct = mn;
            stm32_ch_cfg[ch].max_pct = mx;
            if (ch < 5u) {
                if (rev) stm32_ch_rev_mask |= (uint8_t)(1u << ch);
                else     stm32_ch_rev_mask &= (uint8_t)~(1u << ch);
            }
        }
    } else if (pl[2] == TYVOR_EXT_CFG_MODEL && len >= 5u) {
        stm32_active_model_idx  = (uint8_t)(pl[3] & 0x0Fu);
        stm32_active_mixer_type = (uint8_t)(pl[4] & 0x03u);
        if (stm32_qs_model_match) {
            (void)tyvor_crsf_send_model_id(&crsf_link, stm32_active_model_idx);
        }
    }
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
        else if (group == 0x70u) {
            uint8_t next_ext = (val != 0u) ? 1u : 0u;
            if (stm32_qs_ext_tx != next_ext) {
                stm32_qs_ext_tx = next_ext;
                crsf_apply_rf_power_pins();
                /* Reset CRSF discovery state for the newly selected RF module */
                tyvor_crsf_init(&crsf_link, crsf_uart_tx, NULL);
                crsf_rx_head = 0;
                crsf_rx_tail = 0;
                crsf_tx_busy = 0;
            }
        }
        else if (group == 0x80u) {
            stm32_qs_thr_lock = (val != 0u);
            tyvor_discovery_demo.mode = stm32_qs_thr_lock ? DISCOVERY_SAFE : DISCOVERY_MIXER;
        } else if (group == 0x90u) {
            stm32_qs_stick_mode = (val != 0u) ? 2u : 1u;
        } else if (group == 0xA0u && val < 4u) {
            stm32_active_model_idx = val;
            stm32_active_mixer_type = val;
            if (stm32_qs_model_match) {
                (void)tyvor_crsf_send_model_id(&crsf_link, stm32_active_model_idx);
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
            for (int c = 0; c < 4; ++c) stm32_ch_cfg[c].rev = (stm32_ch_rev_mask >> c) & 1u;
        } else if (group == 0xE0u) {
            stm32_ch_rev_mask = (uint8_t)((stm32_ch_rev_mask & 0x0Fu) | ((val & 0x01u) << 4));
            stm32_ch_cfg[4].rev = (stm32_ch_rev_mask >> 4) & 1u;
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
        tyvor_v2_audio_beep(1600u, 40u, now);
    } else if (stm32_cal_cmd == 2u) {
        stm32_cal_cmd = 0u;
        cal_active = 0u;
        for (int i = 0; i < 4; ++i) {
            if (cal_live_max[i] - cal_live_min[i] > 200) {
                g_cal_min[i] = cal_live_min[i];
                g_cal_max[i] = cal_live_max[i];
                if (i == 2) {
                    g_cal_center[i] = (g_cal_min[i] + g_cal_max[i]) / 2;
                } else {
                    g_cal_center[i] = filt[i];
                }
            }
        }
        g_cal_loaded_from_flash = 1u;
        g_nv_save_pending = 1u;
        g_nv_save_after_ms = now; /* Persist immediately when disarmed */
        tyvor_v2_audio_beep(2200u, 80u, now);
    } else if (stm32_cal_cmd == 3u) {
        stm32_cal_cmd = 0u;
        cal_active = 0u;
        g_cal_loaded_from_flash = 0u;
        for (int i = 0; i < 4; ++i) {
            g_cal_min[i] = 1500;
            g_cal_center[i] = 2048;
            g_cal_max[i] = 2600;
            inited[i] = 0u;
        }
        g_nv_save_pending = 1u;
        g_nv_save_after_ms = now;
        tyvor_v2_audio_beep(1000u, 60u, now);
    }

    static uint8_t hw_present[4] = {0, 0, 0, 0};
    static uint64_t next_probe_ms[4] = {0, 0, 0, 0};
    static const uint8_t hw_inv[4] = {1u, 0u, 0u, 1u};
    int16_t axes[4] = {0, 0, -1000, 0};
    for (int i = 0; i < 4; ++i) {
        int is_thr = (i == 2);
        uint16_t raw = 2048u;
        if (!hw_present[i]) {
            if (now >= next_probe_ms[i]) {
                next_probe_ms[i] = now + 2000u;
                if (stm32_probe_adc_pin_connected(GPIOA, pin_pa[i], adc_pa[i], &raw)) {
                    hw_present[i] = 1u;
                }
            }
            if (!hw_present[i]) {
                axes[i] = is_thr ? -1000 : 0;
                continue;
            }
        } else {
            /* Clean analog-only read: no GPIO pull switching glitches on Hall gimbals */
            raw = stm32_read_adc1_ch(adc_pa[i]);
        }
        if (!inited[i]) {
            inited[i] = 1;
            filt[i] = (int32_t)raw;
            if (!g_cal_loaded_from_flash && !is_thr && raw >= 1500u && raw <= 2600u) {
                g_cal_center[i] = (int32_t)raw;
                g_cal_min[i] = g_cal_center[i] - 550;
                g_cal_max[i] = g_cal_center[i] + 550;
            }
        } else {
            filt[i] = (filt[i] * 3 + (int32_t)raw * 5) / 8;
        }

        int32_t f = filt[i];
        if (cal_active) {
            if (f < cal_live_min[i]) cal_live_min[i] = f;
            if (f > cal_live_max[i]) cal_live_max[i] = f;
        }
        if (f < g_cal_min[i]) g_cal_min[i] = (f < 20) ? 20 : f;
        if (f > g_cal_max[i]) g_cal_max[i] = (f > 4075) ? 4075 : f;

        int32_t c = g_cal_center[i];
        int32_t db = is_thr ? 0 : 22;
        int32_t v = 0;
        if (f < c - db) {
            int32_t span = (c - db) - g_cal_min[i];
            if (span < 120) span = 120;
            v = -(((c - db) - f) * 1000) / span;
        } else if (f > c + db) {
            int32_t span = g_cal_max[i] - (c + db);
            if (span < 120) span = 120;
            v = ((f - (c + db)) * 1000) / span;
        }
        if (v <= -985) v = -1000;
        if (v >= 985) v = 1000;
        if (hw_inv[i]) v = -v;
        /* Add physical Trim T1..T4 authority (+/-100 -> +/-300 out of 1000) */
        v = stm32_clamp_ch(v + (int32_t)g_tyvor_v2_hw.trims[i] * 3);
        axes[i] = (int16_t)v;
    }

    /* Read Main TX Battery Voltage on PC0 (ADC1_IN10, 100k / 47k divider) at 10 Hz */
    static uint64_t next_bat_ms = 0u;
    static uint32_t bat_mv_filt = 0u;
    if (now >= next_bat_ms) {
        next_bat_ms = now + 100u;
        uint16_t bat_raw = stm32_read_adc1_ch(ADC_CHANNEL_10);
        /* V_bat_mv = bat_raw * 3300 * (100 + 47) / (4095 * 47) */
        uint32_t mv = ((uint32_t)bat_raw * 3300u * 147u) / (4095u * 47u);
        if (bat_mv_filt == 0u) bat_mv_filt = mv;
        else bat_mv_filt = (bat_mv_filt * 7u + mv) / 8u;
        g_tx_bat_mv = (uint16_t)bat_mv_filt;
    }

    /* TYVOR PRO V2 Switches (Active-LOW with external 10k Pull-Up):
     * SA: PC13 (2-pos), SB: PE15(L)/PA6(H) (3-pos), SC: PE0(L)/PD11(H) (3-pos), SD: PE8 (2-pos) */
    int sa_low = (HAL_GPIO_ReadPin(GPIOC, GPIO_PIN_13) == GPIO_PIN_RESET);
    int sb_l   = (HAL_GPIO_ReadPin(GPIOE, GPIO_PIN_15) == GPIO_PIN_RESET);
    int sb_h   = (HAL_GPIO_ReadPin(GPIOA, GPIO_PIN_6)  == GPIO_PIN_RESET);
    int sc_l   = (HAL_GPIO_ReadPin(GPIOE, GPIO_PIN_0)  == GPIO_PIN_RESET);
    int sc_h   = (HAL_GPIO_ReadPin(GPIOD, GPIO_PIN_11) == GPIO_PIN_RESET);
    int sd_low = (HAL_GPIO_ReadPin(GPIOE, GPIO_PIN_8)  == GPIO_PIN_RESET);
    int se_low = 0;
    int sf_low = 0;

    /* Flight-Safe Soft Power-Off & Off-Mode USB-C Charging State Machine:
     * - Normal mode + hold PD1 2.5s (5.0s if armed w/ throttle):
     *     * If USB-C VBUS (PA9) is plugged in -> enter Off-Mode Charging (cut RF, show charging anim)
     *     * Else -> cut RF/audio and release PD0 (POWER_HOLD) to power off completely
     * - Off-Mode Charging:
     *     * If USB-C unplugged for 300ms -> release PD0 to power off
     *     * If PD1 held 1.5s -> wake up into Normal Radio mode! */
    static uint8_t pwr_btn_seen_released = 0u;
    static uint64_t pwr_btn_press_ms = 0u;
    static uint64_t vbus_lost_ms = 0u;
    int pwr_btn_pressed = (HAL_GPIO_ReadPin(GPIOD, GPIO_PIN_1) == GPIO_PIN_RESET);
    int vbus_present    = (HAL_GPIO_ReadPin(GPIOA, GPIO_PIN_9) == GPIO_PIN_SET);

    if (stm32_off_charging_mode) {
        if (!vbus_present) {
            if (vbus_lost_ms == 0u) vbus_lost_ms = now;
            else if ((now - vbus_lost_ms) >= 300u) {
                HAL_GPIO_WritePin(INT_RF_EN_PORT, INT_RF_EN_PIN, GPIO_PIN_RESET);
                HAL_GPIO_WritePin(EXT_RF_EN_PORT, EXT_RF_EN_PIN, GPIO_PIN_RESET);
                HAL_GPIO_WritePin(AUDIO_MUTE_PORT, AUDIO_MUTE_PIN, GPIO_PIN_RESET);
                HAL_GPIO_WritePin(PWR_HOLD_PORT, PWR_HOLD_PIN, GPIO_PIN_RESET);
                for (;;) __NOP();
            }
        } else {
            vbus_lost_ms = 0u;
        }
        if (!pwr_btn_pressed) {
            pwr_btn_seen_released = 1u;
            pwr_btn_press_ms = 0u;
        } else if (pwr_btn_seen_released) {
            if (pwr_btn_press_ms == 0u) pwr_btn_press_ms = now;
            else if ((now - pwr_btn_press_ms) >= 1500u) {
                /* User held power button -> wake into normal Radio mode */
                stm32_off_charging_mode = 0u;
                pwr_btn_seen_released = 0u;
                pwr_btn_press_ms = 0u;
                crsf_apply_rf_power_pins();
                tyvor_v2_audio_beep(1800u, 60u, now);
            }
        }
    } else {
        vbus_lost_ms = 0u;
        if (!pwr_btn_pressed) {
            pwr_btn_seen_released = 1u;
            pwr_btn_press_ms = 0u;
        } else if (pwr_btn_seen_released) {
            if (pwr_btn_press_ms == 0u) pwr_btn_press_ms = now;
            else {
                int in_flight_guard = (g_stm32_ch5_val > -300 && g_stm32_crsf_ch[2] > -850);
                uint64_t hold_req_ms = in_flight_guard ? 5000u : 2500u;
                if ((now - pwr_btn_press_ms) >= hold_req_ms) {
                    /* Clean shutdown: cut RF power & mute audio */
                    HAL_GPIO_WritePin(INT_RF_EN_PORT, INT_RF_EN_PIN, GPIO_PIN_RESET);
                    HAL_GPIO_WritePin(EXT_RF_EN_PORT, EXT_RF_EN_PIN, GPIO_PIN_RESET);
                    HAL_GPIO_WritePin(AUDIO_MUTE_PORT, AUDIO_MUTE_PIN, GPIO_PIN_RESET);
                    if (vbus_present) {
                        /* USB-C still plugged -> transition smoothly to Off-Mode Charging */
                        stm32_off_charging_mode = 1u;
                        pwr_btn_seen_released = 0u;
                        pwr_btn_press_ms = 0u;
                    } else {
                        HAL_GPIO_WritePin(PWR_HOLD_PORT, PWR_HOLD_PIN, GPIO_PIN_RESET);
                        for (;;) __NOP();
                    }
                }
            }
        }
    }

    int8_t sw[2] = { sa_low ? 1 : 0, sc_h ? 1 : 0 };
    tyvor_input_sample_t sample = tyvor_bench_input(&tyvor_discovery_demo.core.models.active,
                                                    axes, sw, ++seq, now);
    (void)tyvor_core_input(&tyvor_discovery_demo.core, &sample, now);
    (void)tyvor_core_poll(&tyvor_discovery_demo.core, now);

    int16_t sw_sa = sa_low ? 1000 : -1000;
    int16_t sw_sb = sb_l ? -1000 : (sb_h ? 1000 : 0);
    int16_t sw_sc = sc_l ? -1000 : (sc_h ? 1000 : 0);
    int16_t sw_sd = sd_low ? 1000 : -1000;
    int16_t sw_se = se_low ? 1000 : -1000;
    int16_t sw_sf = sf_low ? 1000 : -1000;

    /* CH6: POT_S1 on PA5 (ADC1_IN5 — TYVOR PRO V2, one-shot probe then clean analog) */
    static int32_t pot1_filt = 2048;
    static uint8_t pot1_inited = 0;
    static uint8_t pot1_present = 0;
    static uint64_t pot1_next_probe_ms = 0;
    uint16_t pot1_raw = 2048u;
    int32_t ch6_v = 0;
    if (!pot1_present && now >= pot1_next_probe_ms) {
        pot1_next_probe_ms = now + 2000u;
        if (stm32_probe_adc_pin_connected(GPIOA, 5u, ADC_CHANNEL_5, &pot1_raw)) pot1_present = 1u;
    } else if (pot1_present) {
        pot1_raw = stm32_read_adc1_ch(ADC_CHANNEL_5);
    }
    if (pot1_present) {
        if (!pot1_inited) { pot1_inited = 1; pot1_filt = (int32_t)pot1_raw; }
        else { pot1_filt = (pot1_filt * 3 + (int32_t)pot1_raw * 5) / 8; }
        ch6_v = stm32_clamp_ch(((pot1_filt - 2048) * 1000) / 1980);
    }

    /* CH9: POT_S2 on PB0 (ADC1_IN8 — TYVOR PRO V2, one-shot probe then clean analog) */
    static int32_t pot2_filt = 2048;
    static uint8_t pot2_inited = 0;
    static uint8_t pot2_present = 0;
    static uint64_t pot2_next_probe_ms = 0;
    uint16_t pot2_raw = 2048u;
    int16_t pot_s2 = 0;
    if (!pot2_present && now >= pot2_next_probe_ms) {
        pot2_next_probe_ms = now + 2000u;
        if (stm32_probe_adc_pin_connected(GPIOB, 0u, ADC_CHANNEL_8, &pot2_raw)) pot2_present = 1u;
    } else if (pot2_present) {
        pot2_raw = stm32_read_adc1_ch(ADC_CHANNEL_8);
    }
    if (pot2_present) {
        if (!pot2_inited) { pot2_inited = 1; pot2_filt = (int32_t)pot2_raw; }
        else { pot2_filt = (pot2_filt * 3 + (int32_t)pot2_raw * 5) / 8; }
        pot_s2 = stm32_clamp_ch(((pot2_filt - 2048) * 1000) / 1980);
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
    if (stm32_active_mixer_type == 0u) {
        int rate = (sa > 300) ? 100 : 85;
        out0 = stm32_clamp_ch(((int32_t)stm32_apply_expo(rol, 25) * rate) / 100);
        out1 = stm32_clamp_ch(((int32_t)stm32_apply_expo(pit, 25) * rate) / 100);
        out3 = stm32_clamp_ch(((int32_t)stm32_apply_expo(yaw, 20) * rate) / 100);
    } else if (stm32_active_mixer_type == 1u) {
        int rate = 80 + ((int)sb * 20) / 1000;
        out0 = stm32_clamp_ch(((int32_t)stm32_apply_expo(rol, 35) * rate) / 100);
        out1 = stm32_clamp_ch(((int32_t)stm32_apply_expo(pit, 35) * rate) / 100);
        out3 = stm32_clamp_ch(((int32_t)stm32_apply_expo(yaw, 25) * rate) / 100);
    } else if (stm32_active_mixer_type == 2u) {
        int rate = (sa < -300) ? 70 : ((sa > 300) ? 100 : 85);
        int32_t r_e = ((int32_t)stm32_apply_expo(rol, 20) * rate) / 100;
        int32_t p_e = ((int32_t)stm32_apply_expo(pit, 20) * rate) / 100;
        int32_t flap = ((int32_t)sb * 200) / 1000;
        out0 = stm32_clamp_ch((r_e * 75 + p_e * 75) / 100 + flap);
        out1 = stm32_clamp_ch((r_e * 75 - p_e * 75) / 100 - flap);
    } else if (stm32_active_mixer_type == 3u) {
        int32_t r_e = stm32_apply_expo(rol, 20);
        int32_t p_e = stm32_apply_expo(pit, 20);
        int32_t y_e = stm32_apply_expo(yaw, 20);
        int32_t crow = ((int32_t)sb * 250) / 1000;
        out0 = stm32_clamp_ch(r_e + crow);
        out1 = stm32_clamp_ch((p_e * 75 + y_e * 75) / 100);
        out3 = stm32_clamp_ch((p_e * 75 - y_e * 75) / 100);
    }

    /* Apply real per-channel Reverse, Subtrim & Min/Max Endpoints to all 10 channels */
    out0 = stm32_apply_ch_cfg(0, out0);
    out1 = stm32_apply_ch_cfg(1, out1);
    out2 = stm32_apply_ch_cfg(2, out2);
    out3 = stm32_apply_ch_cfg(3, out3);

    int16_t out4 = stm32_apply_ch_cfg(4, sw_sa);
    int16_t out5 = stm32_apply_ch_cfg(5, (int16_t)ch6_v);
    int16_t out6 = stm32_apply_ch_cfg(6, sw_sb);
    int16_t out7 = stm32_apply_ch_cfg(7, sw_sc);
    int16_t out8 = stm32_apply_ch_cfg(8, pot_s2);
    int16_t out9 = stm32_apply_ch_cfg(9, sw_sd);

    if (stm32_qs_thr_lock && out4 < -300) {
        out2 = -1000;
    }

    g_stm32_ch5_val = out4;
    g_stm32_ch6_val = out5;
    g_stm32_ch7_val = out6;
    g_stm32_ch8_val = out7;

    /* Pack CH9 (Pot S2) and CH10 (Switch SD) into active.id so UI CH View displays all 10 channels */
    uint32_t u_ch9  = (uint32_t)(out8 + 1000) & 0xFFFu;
    uint32_t u_ch10 = (uint32_t)(out9 + 1000) & 0xFFFu;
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
    g_stm32_crsf_ch[4]  = out4;           /* CH5: Switch SA (ARM) */
    g_stm32_crsf_ch[5]  = out5;           /* CH6: Pot S1 */
    g_stm32_crsf_ch[6]  = out6;           /* CH7: Switch SB */
    g_stm32_crsf_ch[7]  = out7;           /* CH8: Switch SC */
    g_stm32_crsf_ch[8]  = out8;           /* CH9: Pot S2 */
    g_stm32_crsf_ch[9]  = out9;           /* CH10: Switch SD */
    g_stm32_crsf_ch[10] = sw_se;          /* CH11: Switch SE */
    g_stm32_crsf_ch[11] = sw_sf;          /* CH12: Switch SF */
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
    if (!stm32_off_charging_mode && !crsf_cmd_sent && crsf_link.wifi_seq_step == 0u && !crsf_link.wifi_active &&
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

    /* Poll SD Card hot-plug & mount state ONLY when disarmed & throttle idle (never block RF in flight!) */
    int sd_allow_mount = (g_stm32_ch5_val < -300 && g_stm32_crsf_ch[2] <= -900);
    tyvor_sd_poll(target, sd_allow_mount);

    /* Poll TYVOR PRO V2 peripherals (Trims T1-T4, IMU, Audio, WS2812B RGB, USB/Charger) */
    int is_armed = (!stm32_off_charging_mode && g_stm32_ch5_val > 300);
    int is_binding = (!stm32_off_charging_mode && (crsf_link.binding_active || stm32_qs_bind_on));
    int is_failsafe = (!stm32_off_charging_mode && tyvor_discovery_demo.core.safety.state == TYVOR_FAILSAFE);
    tyvor_v2_hw_poll(target, is_armed, is_binding, is_failsafe, stm32_off_charging_mode);

    /* Persist calibration / trims to STM32 Flash Sector 7 ONLY when safely disarmed */
    if (g_tyvor_v2_hw.trims_dirty) {
        g_tyvor_v2_hw.trims_dirty = 0u;
        g_nv_save_pending = 1u;
        g_nv_save_after_ms = target + 3000u; /* Batch rapid trim clicks into a single Flash write */
    }
    if (g_nv_save_pending && sd_allow_mount && target >= g_nv_save_after_ms) {
        g_nv_save_pending = 0u;
        tyvor_stm32_nv_t nv = {0};
        for (int i = 0; i < 4; ++i) {
            nv.min_cal[i]    = g_cal_min[i];
            nv.center_cal[i] = g_cal_center[i];
            nv.max_cal[i]    = g_cal_max[i];
            nv.trims[i]      = g_tyvor_v2_hw.trims[i];
        }
        (void)HAL_IWDG_Refresh(&hiwdg);
        (void)tyvor_flash_store_save(&nv);
        (void)HAL_IWDG_Refresh(&hiwdg);
    }

    /* Stream extended TYVOR PRO V2 hardware telemetry ("TH" packet) to ESP32-S3 at 5 Hz */
    static uint64_t next_ext_hw_ms = 0u;
    if (uart_bridge.transport.link.ready && !uart_bridge.response_active && target >= next_ext_hw_ms) {
        next_ext_hw_ms = target + 200u;
        tyvor_ext_hw_t hw = {0};
        hw.tx_bat_mv = g_tx_bat_mv;
        hw.hw_flags  = (uint8_t)(
            (g_tyvor_v2_hw.usb_vbus ? TYVOR_HW_FLAG_USB_VBUS : 0u) |
            (g_tyvor_v2_hw.charging ? TYVOR_HW_FLAG_CHARGING : 0u) |
            (g_tyvor_v2_hw.chg_ok   ? TYVOR_HW_FLAG_CHG_OK   : 0u) |
            (g_tyvor_sd_info.detected ? TYVOR_HW_FLAG_SD_DET : 0u) |
            ((g_tyvor_sd_info.state == TYVOR_SD_STATE_READY) ? TYVOR_HW_FLAG_SD_READY : 0u) |
            (g_tyvor_v2_hw.imu_ok   ? TYVOR_HW_FLAG_IMU_OK   : 0u) |
            (g_tyvor_v2_hw.btn_exit ? TYVOR_HW_FLAG_BTN_EXIT : 0u) |
            (stm32_off_charging_mode ? TYVOR_HW_FLAG_OFF_CHARGE : 0u));
        hw.gps_alt_m = crsf_link.gps_alt_m;
        for (int i = 0; i < 4; ++i) hw.trims[i] = g_tyvor_v2_hw.trims[i];
        hw.imu_pitch_deg = g_tyvor_v2_hw.imu_pitch_deg;
        hw.imu_roll_deg  = g_tyvor_v2_hw.imu_roll_deg;
        uint8_t hw_pkt[TYVOR_EXT_HW_LEN];
        size_t hw_len = tyvor_ext_encode_hw(&hw, hw_pkt);
        if (hw_len) {
            (void)tyvor_link_send(&uart_bridge.transport.link, TYVOR_DIAGNOSTIC, hw_pkt, (uint8_t)hw_len);
        }
    }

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
    (void)select_next_model;

    if (hardware_init() != 0) {
        __HAL_RCC_GPIOE_CLK_ENABLE();
        for (;;) {
            HAL_GPIO_TogglePin(HEARTBEAT_PORT, HEARTBEAT_PIN);
            for (volatile uint32_t d = 0; d < 200000u; ++d) __NOP();
        }
    }

    /* Load persisted Stick Calibration & Trims from STM32 Flash Sector 7 (if valid) */
    tyvor_stm32_nv_t saved_nv;
    int8_t boot_trims[4] = {0, 0, 0, 0};
    if (tyvor_flash_store_load(&saved_nv) == 0) {
        g_cal_loaded_from_flash = 1u;
        for (int i = 0; i < 4; ++i) {
            g_cal_min[i]    = saved_nv.min_cal[i];
            g_cal_center[i] = saved_nv.center_cal[i];
            g_cal_max[i]    = saved_nv.max_cal[i];
            boot_trims[i]   = saved_nv.trims[i];
        }
    }
    tyvor_v2_hw_init(boot_trims);
    /* Auto-detect Off-Mode USB-C Charging at boot:
     * If USB_VBUS_SENSE (PA9) is HIGH while BTN_POWER (PD1) is NOT pressed -> boot straight into Charging mode! */
    if (HAL_GPIO_ReadPin(GPIOA, GPIO_PIN_9) == GPIO_PIN_SET &&
        HAL_GPIO_ReadPin(GPIOD, GPIO_PIN_1) == GPIO_PIN_SET) {
        stm32_off_charging_mode = 1u;
        HAL_GPIO_WritePin(INT_RF_EN_PORT, INT_RF_EN_PIN, GPIO_PIN_RESET);
        HAL_GPIO_WritePin(EXT_RF_EN_PORT, EXT_RF_EN_PIN, GPIO_PIN_RESET);
        HAL_GPIO_WritePin(AUDIO_MUTE_PORT, AUDIO_MUTE_PIN, GPIO_PIN_RESET);
    } else {
        tyvor_v2_audio_beep(1800u, 60u, board_millis());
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
    tyvor_core_bridge_set_ext_rx(&uart_bridge, on_remote_ext_cfg, NULL);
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
