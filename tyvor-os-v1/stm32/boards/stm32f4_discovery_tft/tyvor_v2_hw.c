#include "tyvor_v2_hw.h"
#include "stm32f4xx_hal.h"
#include <string.h>

tyvor_v2_hw_state_t g_tyvor_v2_hw;

/* ============================================================================
 * 1. I2C2 6-Axis IMU (LSM6DS3TR-C @ 0x6A, PB10=SCL, PB11=SDA)
 * ========================================================================== */
#define LSM6_ADDR_8B     (0x6Au << 1)
#define LSM6_REG_WHOAMI  0x0Fu
#define LSM6_REG_CTRL1XL 0x10u
#define LSM6_REG_CTRL2G  0x11u
#define LSM6_REG_OUTX_LA 0x28u

static I2C_HandleTypeDef hi2c2;
static uint8_t i2c2_ready = 0u;

static int16_t fast_atan2_deg(int32_t y, int32_t x) {
    /* Compact integer atan2 approximation returning -180..+180 degrees */
    if (x == 0 && y == 0) return 0;
    int32_t ax = (x < 0) ? -x : x;
    int32_t ay = (y < 0) ? -y : y;
    int32_t deg;
    if (ax >= ay) {
        deg = (ay * 45) / (ax ? ax : 1);
    } else {
        deg = 90 - (ax * 45) / (ay ? ay : 1);
    }
    if (x < 0) deg = 180 - deg;
    if (y < 0) deg = -deg;
    return (int16_t)deg;
}

static void imu_init(void) {
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_I2C2_CLK_ENABLE();

    GPIO_InitTypeDef g = {0};
    g.Pin = GPIO_PIN_10 | GPIO_PIN_11;
    g.Mode = GPIO_MODE_AF_OD;
    g.Pull = GPIO_PULLUP;
    g.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    g.Alternate = GPIO_AF4_I2C2;
    HAL_GPIO_Init(GPIOB, &g);

    hi2c2.Instance = I2C2;
    hi2c2.Init.ClockSpeed = 100000u;
    hi2c2.Init.DutyCycle = I2C_DUTYCYCLE_2;
    hi2c2.Init.OwnAddress1 = 0u;
    hi2c2.Init.AddressingMode = I2C_ADDRESSINGMODE_7BIT;
    hi2c2.Init.DualAddressMode = I2C_DUALADDRESS_DISABLE;
    hi2c2.Init.OwnAddress2 = 0u;
    hi2c2.Init.GeneralCallMode = I2C_GENERALCALL_DISABLE;
    hi2c2.Init.NoStretchMode = I2C_NOSTRETCH_DISABLE;
    if (HAL_I2C_Init(&hi2c2) != HAL_OK) {
        i2c2_ready = 0u;
        g_tyvor_v2_hw.imu_ok = 0u;
        return;
    }
    i2c2_ready = 1u;

    uint8_t who = 0u;
    if (HAL_I2C_Mem_Read(&hi2c2, LSM6_ADDR_8B, LSM6_REG_WHOAMI,
                         I2C_MEMADD_SIZE_8BIT, &who, 1u, 3u) == HAL_OK &&
        (who == 0x6Au || who == 0x69u || who == 0x6Cu)) {
        uint8_t ctrl1_xl = 0x40u; /* 104 Hz, +/-2g */
        uint8_t ctrl2_g  = 0x40u; /* 104 Hz, 250 dps */
        (void)HAL_I2C_Mem_Write(&hi2c2, LSM6_ADDR_8B, LSM6_REG_CTRL1XL,
                                I2C_MEMADD_SIZE_8BIT, &ctrl1_xl, 1u, 3u);
        (void)HAL_I2C_Mem_Write(&hi2c2, LSM6_ADDR_8B, LSM6_REG_CTRL2G,
                                I2C_MEMADD_SIZE_8BIT, &ctrl2_g, 1u, 3u);
        g_tyvor_v2_hw.imu_ok = 1u;
    } else {
        g_tyvor_v2_hw.imu_ok = 0u;
    }
}

static void imu_poll(uint64_t now_ms) {
    static uint64_t next_imu_ms = 0u;
    if (!i2c2_ready || !g_tyvor_v2_hw.imu_ok || now_ms < next_imu_ms) return;
    next_imu_ms = now_ms + 40u; /* 25 Hz */

    uint8_t raw[6];
    if (HAL_I2C_Mem_Read(&hi2c2, LSM6_ADDR_8B, LSM6_REG_OUTX_LA,
                         I2C_MEMADD_SIZE_8BIT, raw, 6u, 2u) != HAL_OK) {
        return;
    }
    int16_t ax = (int16_t)((uint16_t)raw[0] | ((uint16_t)raw[1] << 8));
    int16_t ay = (int16_t)((uint16_t)raw[2] | ((uint16_t)raw[3] << 8));
    int16_t az = (int16_t)((uint16_t)raw[4] | ((uint16_t)raw[5] << 8));

    int16_t pitch = fast_atan2_deg(ax, az);
    int16_t roll  = fast_atan2_deg(ay, az);
    if (pitch < -90) pitch = -90;
    if (pitch > 90)  pitch = 90;
    g_tyvor_v2_hw.imu_pitch_deg = (int16_t)((g_tyvor_v2_hw.imu_pitch_deg * 3 + pitch) / 4);
    g_tyvor_v2_hw.imu_roll_deg  = (int16_t)((g_tyvor_v2_hw.imu_roll_deg * 3 + roll) / 4);
}

/* ============================================================================
 * 2. Audio Tone / Click (PA4 digital wave + PE12 AUDIO_AMP_MUTE)
 * ========================================================================== */
static uint64_t audio_end_ms = 0u;
static uint32_t audio_half_period_cyc = 0u;
static uint32_t audio_last_toggle_cyc = 0u;
static uint8_t  audio_pin_state = 0u;
static uint8_t  audio_active = 0u;

void tyvor_v2_audio_beep(uint16_t freq_hz, uint16_t duration_ms, uint64_t now_ms) {
    if (freq_hz < 200u) freq_hz = 200u;
    if (freq_hz > 6000u) freq_hz = 6000u;
    if (duration_ms > 500u) duration_ms = 500u;
    uint32_t core_hz = SystemCoreClock ? SystemCoreClock : 168000000u;
    audio_half_period_cyc = core_hz / ((uint32_t)freq_hz * 2u);
    audio_last_toggle_cyc = DWT->CYCCNT;
    audio_end_ms = now_ms + duration_ms;
    audio_active = 1u;
    HAL_GPIO_WritePin(GPIOE, GPIO_PIN_12, GPIO_PIN_SET); /* Unmute amp */
}

static void audio_poll(uint64_t now_ms) {
    if (!audio_active) return;
    if (now_ms >= audio_end_ms) {
        audio_active = 0u;
        audio_pin_state = 0u;
        GPIOA->BSRR = (uint32_t)GPIO_PIN_4 << 16;
        HAL_GPIO_WritePin(GPIOE, GPIO_PIN_12, GPIO_PIN_RESET); /* Re-mute amp to prevent hiss */
        return;
    }
    uint32_t cyc = DWT->CYCCNT;
    if ((uint32_t)(cyc - audio_last_toggle_cyc) >= audio_half_period_cyc) {
        audio_last_toggle_cyc = cyc;
        audio_pin_state ^= 1u;
        if (audio_pin_state) GPIOA->BSRR = GPIO_PIN_4;
        else GPIOA->BSRR = (uint32_t)GPIO_PIN_4 << 16;
    }
}

/* ============================================================================
 * 3. WS2812B Status RGB LED on PA7 (LED_STRIP_DATA, per-byte IRQ-safe timing)
 * ========================================================================== */
static uint8_t rgb_last[3] = {0xFFu, 0xFFu, 0xFFu};

static void ws2812_send_byte(uint8_t byte) {
    /* 168 MHz: 1 cycle = 5.95 ns
     * T0H = ~0.35us (59 cyc), T0L = ~0.85us (143 cyc)
     * T1H = ~0.75us (126 cyc), T1L = ~0.45us (76 cyc)
     * IRQ masked per byte (~10us) so 460800 bps UART (21.7us/byte) never drops RX! */
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    for (int b = 7; b >= 0; --b) {
        uint32_t t0 = DWT->CYCCNT;
        GPIOA->BSRR = GPIO_PIN_7;
        uint32_t th = (byte & (1u << b)) ? 126u : 59u;
        while ((uint32_t)(DWT->CYCCNT - t0) < th) {}
        GPIOA->BSRR = (uint32_t)GPIO_PIN_7 << 16;
        while ((uint32_t)(DWT->CYCCNT - t0) < 205u) {}
    }
    __set_PRIMASK(mask);
}

void tyvor_v2_rgb_set(uint8_t r, uint8_t g, uint8_t b) {
    if (rgb_last[0] == r && rgb_last[1] == g && rgb_last[2] == b) return;
    rgb_last[0] = r;
    rgb_last[1] = g;
    rgb_last[2] = b;
    /* WS2812B GRB order (drive 4 LEDs on strip with uniform status color) */
    for (int led = 0; led < 4; ++led) {
        ws2812_send_byte(g);
        ws2812_send_byte(r);
        ws2812_send_byte(b);
    }
    GPIOA->BSRR = (uint32_t)GPIO_PIN_7 << 16;
}

/* ============================================================================
 * 4. Physical Trims T1-T4, BTN_EXIT, USB VBUS & Charger Poll
 * ========================================================================== */
static void trims_poll(uint64_t now_ms) {
    static const struct {
        GPIO_TypeDef *dec_port; uint16_t dec_pin;
        GPIO_TypeDef *inc_port; uint16_t inc_pin;
    } k_trims[4] = {
        {GPIOE, GPIO_PIN_3,  GPIOE, GPIO_PIN_4 }, /* T1: Roll */
        {GPIOD, GPIO_PIN_15, GPIOD, GPIO_PIN_14}, /* T2: Pitch */
        {GPIOC, GPIO_PIN_3,  GPIOC, GPIO_PIN_1 }, /* T3: Throttle */
        {GPIOE, GPIO_PIN_5,  GPIOE, GPIO_PIN_6 }  /* T4: Yaw */
    };
    static uint8_t  prev_dir[4] = {0, 0, 0, 0};
    static uint64_t next_rep_ms[4] = {0, 0, 0, 0};

    for (int i = 0; i < 4; ++i) {
        int dec = (HAL_GPIO_ReadPin(k_trims[i].dec_port, k_trims[i].dec_pin) == GPIO_PIN_RESET);
        int inc = (HAL_GPIO_ReadPin(k_trims[i].inc_port, k_trims[i].inc_pin) == GPIO_PIN_RESET);
        uint8_t dir = (inc && !dec) ? 1u : ((dec && !inc) ? 2u : 0u);

        if (dir == 0u) {
            prev_dir[i] = 0u;
            continue;
        }
        int step_now = 0;
        if (dir != prev_dir[i]) {
            prev_dir[i] = dir;
            next_rep_ms[i] = now_ms + 320u; /* Initial debounce + hold delay */
            step_now = 1;
        } else if (now_ms >= next_rep_ms[i]) {
            next_rep_ms[i] = now_ms + 140u; /* Auto-repeat */
            step_now = 1;
        }
        if (step_now) {
            int v = (int)g_tyvor_v2_hw.trims[i] + ((dir == 1u) ? 2 : -2);
            if (v < -100) v = -100;
            if (v > 100)  v = 100;
            if (v != g_tyvor_v2_hw.trims[i]) {
                g_tyvor_v2_hw.trims[i] = (int8_t)v;
                g_tyvor_v2_hw.trims_dirty = 1u;
                /* Distinct higher tone when trim snaps through 0 center */
                tyvor_v2_audio_beep((v == 0) ? 2200u : 1350u, (v == 0) ? 45u : 20u, now_ms);
            }
        }
    }
}

void tyvor_v2_hw_init(const int8_t initial_trims[4]) {
    memset(&g_tyvor_v2_hw, 0, sizeof(g_tyvor_v2_hw));
    if (initial_trims) {
        for (int i = 0; i < 4; ++i) g_tyvor_v2_hw.trims[i] = initial_trims[i];
    }

    /* Configure PA4 (AUDIO_ANALOG) as digital output for clean tone synthesis when active */
    GPIO_InitTypeDef g = {0};
    g.Pin = GPIO_PIN_4;
    g.Mode = GPIO_MODE_OUTPUT_PP;
    g.Pull = GPIO_NOPULL;
    g.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(GPIOA, &g);
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_4, GPIO_PIN_RESET);

    /* Ensure PA7 (WS2812B LED_STRIP_DATA) is very high speed push-pull and LOW */
    g.Pin = GPIO_PIN_7;
    g.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    HAL_GPIO_Init(GPIOA, &g);
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_7, GPIO_PIN_RESET);

    imu_init();
}

void tyvor_v2_hw_poll(uint64_t now_ms, int armed, int binding, int failsafe, int off_charging) {
    audio_poll(now_ms);
    if (!off_charging) {
        trims_poll(now_ms);
        imu_poll(now_ms);
    }

    /* Read BTN_EXIT (PC5), USB_VBUS_SENSE (PA9), Charger (PB5, PB9) */
    g_tyvor_v2_hw.btn_exit = (HAL_GPIO_ReadPin(GPIOC, GPIO_PIN_5) == GPIO_PIN_RESET) ? 1u : 0u;
    g_tyvor_v2_hw.usb_vbus = (HAL_GPIO_ReadPin(GPIOA, GPIO_PIN_9) == GPIO_PIN_SET)   ? 1u : 0u;
    g_tyvor_v2_hw.charging = (HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_5) == GPIO_PIN_RESET) ? 1u : 0u;
    g_tyvor_v2_hw.chg_ok   = (HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_9) == GPIO_PIN_RESET) ? 1u : 0u;

    /* Update WS2812B status LED (25 Hz smooth breathing in off-charging mode, 10 Hz otherwise) */
    static uint64_t next_rgb_ms = 0u;
    if (now_ms >= next_rgb_ms) {
        next_rgb_ms = now_ms + (off_charging ? 40u : 100u);
        uint8_t pulse = ((now_ms / 250u) & 1u) ? 1u : 0u;
        if (off_charging) {
            /* Smooth 2.4s triangle breathing wave (2..42) */
            uint32_t ph = (uint32_t)(now_ms % 2400u);
            uint32_t tri = (ph < 1200u) ? ph : (2400u - ph);
            uint8_t br = (uint8_t)(2u + (tri * 40u) / 1200u);
            if (g_tyvor_v2_hw.chg_ok && !g_tyvor_v2_hw.charging) {
                tyvor_v2_rgb_set(0u, br, (uint8_t)(br / 4u)); /* Calm breathing Emerald Green = FULL */
            } else {
                tyvor_v2_rgb_set(br, (uint8_t)((br * 5u) / 10u), 0u); /* Breathing Amber = CHARGING */
            }
        } else if (failsafe) {
            tyvor_v2_rgb_set(pulse ? 40u : 4u, 0u, 0u);          /* Flashing Red */
        } else if (binding) {
            tyvor_v2_rgb_set(0u, pulse ? 24u : 4u, pulse ? 40u : 8u); /* Pulsing Cyan/Blue */
        } else if (armed) {
            tyvor_v2_rgb_set(0u, 36u, 8u);                       /* Solid Green */
        } else if (g_tyvor_v2_hw.charging) {
            tyvor_v2_rgb_set(32u, 18u, 0u);                      /* Solid Amber (Charging) */
        } else {
            tyvor_v2_rgb_set(6u, 18u, 36u);                      /* Calm TYVOR Ice Blue */
        }
    }
}
