#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "driver/i2c_master.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_rom_sys.h"
#include "soc/gpio_struct.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_psram.h"
#include "esp_task_wdt.h"
#include "esp_random.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "bootloader_random.h"
#include "tyvor_async_tx.h"
#include "tyvor_bench_transport.h"
#include "tyvor_ui_endpoint.h"
#include "tyvor_ext_wire.h"
#include "tyvor_diagnostics.h"
#include "ui.h"
#include "branding.h"
#include "brand_assets.h"
#include "ui_theme.h"
#include "tyvor_boot_logo.h"
#include "tyvor_usb_hid.h"
#include "tyvor_storage.h"
#include "tyvor_keyboard.h"

/* ============================================================================
 * PINOUT — ESP32-S3-N16R8 <-> 2.06" AMOLED 410x502 CO5300AF-51 QSPI + Touch
 * Schematic: ESP32_S3_HMI / J33 PY206-W38-V2 (OK-14F024-04)
 * ============================================================================
 *  AMOLED QSPI (SPI2_HOST / FSPI native IOMUX):
 *   - CS_N      -> GPIO10 (FSPICS0)
 *   - CLK       -> GPIO12 (FSPICLK)
 *   - D0 (SIO0) -> GPIO11 (FSPID)
 *   - D1 (SIO1) -> GPIO13 (FSPIQ)
 *   - D2 (SIO2) -> GPIO14 (FSPIWP)
 *   - D3 (SIO3) -> GPIO9  (FSPIHD)
 *   - RST_N     -> GPIO8
 *   - TE        -> GPIO7
 *   - OLE_EN    -> GPIO21 (Active HIGH)
 *
 *  Capacitive Touch I2C (FT3168 @ 0x38, fallback CST816 @ 0x15):
 *   - TOUCH_RST_N -> GPIO4
 *   - TOUCH_SDA   -> GPIO5
 *   - TOUCH_SCL   -> GPIO6
 *   - TOUCH_IRQ_N -> GPIO15
 *
 *  Inter-MCU UART1 (Protocol v2 @ 115200 8N1):
 *   - GPIO17     -> UART1_TX (to STM32 PA3)
 *   - GPIO18     -> UART1_RX (from STM32 PA2)
 * ========================================================================== */

#define TYVOR_V2_HARDWARE       1
#define TYVOR_HMI_UART_TX_GPIO  43
#define TYVOR_HMI_UART_RX_GPIO  44
#define ESP_HEARTBEAT_GPIO      17

#define AMOLED_D0_GPIO      11
#define AMOLED_D1_GPIO      13
#define AMOLED_D2_GPIO      14
#define AMOLED_D3_GPIO      9
#define AMOLED_CLK_GPIO     12
#define AMOLED_CS_GPIO      10
#define AMOLED_RST_GPIO     8
#define AMOLED_TE_GPIO      7
#define AMOLED_EN_GPIO      21

#define TOUCH_RST_GPIO      4
#define TOUCH_SDA_GPIO      5
#define TOUCH_SCL_GPIO      6
#define TOUCH_IRQ_GPIO      15

/* Native panel geometry: 410x502 portrait (CO5300 GRAM column offset = 22) */
#define AMOLED_NAT_W        410
#define AMOLED_NAT_H        502
#define AMOLED_COL_OFFSET   22
#define AMOLED_ROW_OFFSET   0

/* True 1:1 Native Physical Resolution on CO5300AF-51 AMOLED (462x346 inside 502x410):
 *   - 462/320 = 1.444x, 346/240 = 1.442x -> exact 1:1 physical pixels, ZERO upscaling, ZERO jagged curves!
 *   - 462 x 346 = 159,852 px -> ~15.2ms @ 40MHz QSPI (< 16.67ms 60Hz TE frame -> locked 60 FPS!)
 *   - Static outer bezel (20px L/R, 32px T/B) is painted ONCE on theme/sleep change. */
#define AMOLED_SAFE_X0       20
#define AMOLED_SAFE_W        (AMOLED_NAT_H - 2 * AMOLED_SAFE_X0) /* 462 */
#define AMOLED_SAFE_Y0       32
#define AMOLED_SAFE_H        (AMOLED_NAT_W - 2 * AMOLED_SAFE_Y0) /* 346 */
#define UI_W                 AMOLED_SAFE_W /* 462 native landscape width */
#define UI_H                 AMOLED_SAFE_H /* 346 native landscape height */
#define SX(x)                (((int)(x) * UI_W + ((int)(x) >= 0 ? 160 : -160)) / 320)
#define SY(y)                (((int)(y) * UI_H + ((int)(y) >= 0 ? 120 : -120)) / 240)
#define AMOLED_DMA_BUF_BYTES 32768u /* 2x 32KB internal SRAM DMA ping-pong (10 txns/full-frame) */

static inline const lv_font_t *f_native_font(const lv_font_t *f) {
    if (f == &lv_font_montserrat_12) return &lv_font_montserrat_18;
    if (f == &lv_font_montserrat_14) return &lv_font_montserrat_20;
    if (f == &lv_font_montserrat_20) return &lv_font_montserrat_28;
    if (f == &lv_font_montserrat_28) return &lv_font_montserrat_40;
    return f;
}

static inline uint16_t rgb565_lerp8(uint16_t c0, uint16_t c1, uint32_t w) {
    if (c0 == c1 || w == 0u) return c0;
    if (w >= 8u) return c1;
    uint32_t iw = 8u - w;
    uint32_t rb = (((c0 & 0xF81Fu) * iw + (c1 & 0xF81Fu) * w) >> 3) & 0xF81Fu;
    uint32_t g  = (((c0 & 0x07E0u) * iw + (c1 & 0x07E0u) * w) >> 3) & 0x07E0u;
    return (uint16_t)(rb | g);
}

#define BRIDGE_UART     UART_NUM_1
static const char *TAG = "TYVOR-S3-UI";

static tyvor_ui_endpoint_t ui_endpoint;
static tyvor_async_tx_t tx_queue;
static tyvor_bench_transport_t uart_transport;
static QueueHandle_t uart_events;
static bool uart_ready;
static int uart_swapped = 0;

static tyvor_ui321_t oxbot_ui;
static lv_indev_t *touch_indev;
static DMA_ATTR uint8_t lvgl_draw_buffer[TYVOR_DISPLAY_BUFFER_BYTES];
static DMA_ATTR uint8_t amoled_pingpong_dma[AMOLED_DMA_BUF_BYTES * 2u];
static uint16_t *amoled_dma_buf[2] = {NULL, NULL};
static int amoled_dma_idx = 0;
static spi_transaction_ext_t amoled_dma_tx;
static int tft_dma_busy = 0;

static uint64_t millis(void) {
    return (uint64_t)(esp_timer_get_time() / 1000);
}

static uint32_t lvgl_tick_cb(void) {
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static uint64_t ui_micros_cb(void *ctx) {
    (void)ctx;
    return (uint64_t)esp_timer_get_time();
}

static void service_uart_bridge(void);

/* ============================================================================
 * HARDWARE SPI2 (FSPI) QSPI DMA FOR CO5300AF-51 AMOLED (410x502 @ 40 MHz)
 * Dual-Core (Core 1) V-Sync (TE GPIO7) + Adaptive Fast/Bilinear Pipeline
 * ========================================================================== */
static spi_device_handle_t tft_spi = NULL;
static SemaphoreHandle_t amoled_te_sem = NULL;
static SemaphoreHandle_t amoled_flush_req_sem = NULL;
static SemaphoreHandle_t amoled_flush_idle_sem = NULL;
static volatile int amoled_pending_brightness = -1;
static volatile int amoled_fast_motion = 0;
static volatile uint32_t amoled_te_count = 0;
static volatile int64_t  amoled_te_last_us = 0;
static volatile int      amoled_te_ever_seen = 0;
static volatile uint32_t amoled_flush_frames = 0;
static volatile uint32_t amoled_comp_frames = 0;
static volatile uint32_t amoled_last_flush_us = 0;
static volatile uint32_t amoled_max_flush_us = 0;
static volatile uint32_t lvgl_last_handler_us = 0;
static volatile uint32_t lvgl_max_handler_us = 0;
static volatile uint32_t touch_i2c_err_count = 0;
static TaskHandle_t      amoled_flush_task_handle = NULL;
static volatile int amoled_need_reinit = 0;
static volatile uint16_t amoled_border_be = 0x0000u;
static uint16_t amoled_painted_border_be = 0xFFFFu;
static uint8_t amoled_last_hw_br = 0xB0;

/* Pre-transposed Native 462x346 RGB565 BE Page Snapshots in 8MB Octal PSRAM (7 x 319.7 KB = 2.24 MB)
 * Enables 0.0ms-LVGL-render LOCKED 60.0 FPS iOS/Android Transitions via pure PSRAM -> 32KB DMA streaming! */
#define TYVOR_SNAP_SLOTS 7
static uint16_t *page_native_snap[TYVOR_SNAP_SLOTS] = {NULL};
static volatile uint8_t page_snap_valid[TYVOR_SNAP_SLOTS] = {0};
static volatile int amoled_capture_slot = -1; /* Active page slot to mirror on idle flushes */
static volatile int amoled_capture_only = 0;  /* 1 = silent off-screen PSRAM pre-warm behind Owl splash */

static int tyvor_page_to_snap_slot(unsigned page) {
    switch (page) {
    case 0:  return 0; /* FIGMA_PAGE_HOME */
    case 1:  return 1; /* FIGMA_PAGE_MODELS */
    case 6:  return 2; /* FIGMA_PAGE_TELEMETRY */
    case 8:  return 3; /* FIGMA_PAGE_QUICKSET_MENU */
    case 14: return 4; /* FIGMA_PAGE_SETTINGS_MENU */
    case 21: return 5; /* FIGMA_PAGE_ABOUT */
    case 7:  return 6; /* FIGMA_PAGE_QUICK_SETTINGS (Brightness / Volume) */
    default: return -1;
    }
}

static void tyvor_snap_invalidate_page(unsigned page) {
    int slot = tyvor_page_to_snap_slot(page);
    if (slot >= 0) page_snap_valid[slot] = 0;
}

static void tyvor_snap_invalidate_all(void) {
    for (int i = 0; i < TYVOR_SNAP_SLOTS; ++i) page_snap_valid[i] = 0;
}

typedef struct {
    int is_comp;             /* 0 = normal LVGL 1:1 transpose flush, 1 = 60Hz PSRAM snapshot composite */
    lv_display_t *disp;
    lv_area_t area;
    const uint16_t *src;
    int fast_mode;
    int snap_slot;           /* >=0: mirror transposed output into page_native_snap[snap_slot] */
    const uint16_t *snap_a;  /* from_page native PSRAM snapshot */
    const uint16_t *snap_b;  /* to_page native PSRAM snapshot */
    int comp_horiz;          /* 1 = horizontal swipe, 0 = vertical swipe */
    int comp_d;              /* signed pixel offset (-UI_W..+UI_W or -UI_H..+UI_H) */
} amoled_flush_job_t;

static amoled_flush_job_t amoled_job;

static void IRAM_ATTR amoled_te_isr_handler(void *arg) {
    (void)arg;
    amoled_te_count++;
    amoled_te_last_us = esp_timer_get_time();
    BaseType_t woken = pdFALSE;
    if (amoled_te_sem) {
        xSemaphoreGiveFromISR(amoled_te_sem, &woken);
        if (woken) portYIELD_FROM_ISR();
    }
}

static void tft_wait_dma_done(void) {
    if (tft_dma_busy) {
        spi_transaction_t *ret = NULL;
        (void)spi_device_get_trans_result(tft_spi, &ret, portMAX_DELAY);
        tft_dma_busy = 0;
    }
}

static void co5300_cmd(uint8_t reg, const uint8_t *data, size_t len) {
    spi_transaction_ext_t t;
    memset(&t, 0, sizeof(t));
    t.base.cmd = 0x02;
    t.base.addr = ((uint32_t)reg) << 8;
    t.base.length = len * 8u;
    t.base.tx_buffer = (len > 0) ? data : NULL;
    (void)spi_device_polling_transmit(tft_spi, (spi_transaction_t *)&t);
}

static void co5300_set_window(uint16_t nx0, uint16_t nx1, uint16_t ny0, uint16_t ny1) {
    uint16_t cx0 = (uint16_t)(nx0 + AMOLED_COL_OFFSET);
    uint16_t cx1 = (uint16_t)(nx1 + AMOLED_COL_OFFSET);
    uint16_t ry0 = (uint16_t)(ny0 + AMOLED_ROW_OFFSET);
    uint16_t ry1 = (uint16_t)(ny1 + AMOLED_ROW_OFFSET);
    uint8_t col[4] = {(uint8_t)(cx0 >> 8), (uint8_t)cx0, (uint8_t)(cx1 >> 8), (uint8_t)cx1};
    uint8_t row[4] = {(uint8_t)(ry0 >> 8), (uint8_t)ry0, (uint8_t)(ry1 >> 8), (uint8_t)ry1};
    co5300_cmd(0x2A, col, 4);
    co5300_cmd(0x2B, row, 4);
}

static void co5300_set_brightness(uint8_t level) {
    if (!tft_spi) return;
    /* Defer to Core 1 flush task if running, so SPI2 has a single owner */
    if (amoled_flush_req_sem) {
        amoled_pending_brightness = (int)level;
        return;
    }
    tft_wait_dma_done();
    co5300_cmd(0x51, &level, 1);
}

static void co5300_fill_solid(uint16_t rgb565) {
    tft_wait_dma_done();
    co5300_set_window(0, AMOLED_NAT_W - 1, 0, AMOLED_NAT_H - 1);

    uint16_t sw = (uint16_t)((rgb565 << 8) | (rgb565 >> 8));
    uint16_t *fill_buf = amoled_dma_buf[0];
    int max_rows = (int)(AMOLED_DMA_BUF_BYTES / (AMOLED_NAT_W * 2u));
    if (max_rows > 16) max_rows = 16;
    for (int i = 0; i < AMOLED_NAT_W * max_rows; ++i) {
        fill_buf[i] = sw;
    }

    int rows_left = AMOLED_NAT_H;
    int first = 1;
    while (rows_left > 0) {
        int chunk = (rows_left > max_rows) ? max_rows : rows_left;
        spi_transaction_ext_t t;
        memset(&t, 0, sizeof(t));
        t.base.flags = SPI_TRANS_MODE_QIO;
        t.base.cmd = 0x32;
        t.base.addr = first ? 0x002C00u : 0x003C00u;
        t.base.length = (size_t)AMOLED_NAT_W * (size_t)chunk * 16u;
        t.base.tx_buffer = fill_buf;
        (void)spi_device_polling_transmit(tft_spi, (spi_transaction_t *)&t);
        first = 0;
        rows_left -= chunk;
    }
}

static void amoled_co5300_init(void) {
    /* Configure AMOLED_EN (GPIO21), AMOLED_RST (GPIO8), TOUCH_RST (GPIO4) */
    gpio_config_t out_conf = {
        .pin_bit_mask = (1ULL << AMOLED_RST_GPIO) | (1ULL << AMOLED_EN_GPIO) |
                        (1ULL << TOUCH_RST_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&out_conf);

    /* Configure TOUCH_IRQ (GPIO15), BOOT button (GPIO0) with pull-up */
    gpio_config_t in_conf = {
        .pin_bit_mask = (1ULL << TOUCH_IRQ_GPIO) | (1ULL << 0),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&in_conf);

    /* Configure AMOLED_TE (GPIO7) with pull-down so an unconnected TE pin never floats/triggers noise */
    gpio_config_t te_conf = {
        .pin_bit_mask = (1ULL << AMOLED_TE_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&te_conf);

    /* Power enable OLED rail (OLE_EN = HIGH) */
    gpio_set_level(AMOLED_EN_GPIO, 1);
    gpio_set_level(AMOLED_RST_GPIO, 1);
    gpio_set_level(TOUCH_RST_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(20));

    /* Initialize SPI2_HOST in Quad-SPI mode on native IOMUX pins */
    spi_bus_config_t buscfg = {
        .data0_io_num = AMOLED_D0_GPIO,
        .data1_io_num = AMOLED_D1_GPIO,
        .sclk_io_num  = AMOLED_CLK_GPIO,
        .data2_io_num = AMOLED_D2_GPIO,
        .data3_io_num = AMOLED_D3_GPIO,
        .max_transfer_sz = AMOLED_DMA_BUF_BYTES + 64,
        .flags = SPICOMMON_BUSFLAG_MASTER | SPICOMMON_BUSFLAG_QUAD,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO));

    spi_device_interface_config_t devcfg = {
        .command_bits = 8,
        .address_bits = 24,
        .mode = 0,
        .clock_speed_hz = 40 * 1000 * 1000, /* 40 MHz QSPI = 160 Mbps (ESP32-S3 APB/2, CO5300-safe) */
        .spics_io_num = AMOLED_CS_GPIO,
        .flags = SPI_DEVICE_HALFDUPLEX,
        .queue_size = 4,
    };
    ESP_ERROR_CHECK(spi_bus_add_device(SPI2_HOST, &devcfg, &tft_spi));
    ESP_ERROR_CHECK(spi_device_acquire_bus(tft_spi, portMAX_DELAY));

    /* Hardware Reset CO5300AF-51 */
    gpio_set_level(AMOLED_RST_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(AMOLED_RST_GPIO, 0);
    vTaskDelay(pdMS_TO_TICKS(25));
    gpio_set_level(AMOLED_RST_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(150));

    /* CO5300AF-51 2.06" 410x502 QSPI Init Sequence */
    co5300_cmd(0x11, NULL, 0); /* Sleep Out */
    vTaskDelay(pdMS_TO_TICKS(120));

    { const uint8_t d[] = {0x80}; co5300_cmd(0xC4, d, sizeof(d)); } /* Set Dual/Quad SPI */
    { const uint8_t d[] = {0x55}; co5300_cmd(0x3A, d, sizeof(d)); } /* 16-bit RGB565 */
    { const uint8_t d[] = {0x00}; co5300_cmd(0x35, d, sizeof(d)); } /* TE ON */
    { const uint8_t d[] = {0x20}; co5300_cmd(0x53, d, sizeof(d)); } /* CTRL Display ON */
    { const uint8_t d[] = {0xB0}; co5300_cmd(0x51, d, sizeof(d)); } /* Safe 70% Brightness (no HBM spike) */
    co5300_set_window(0, AMOLED_NAT_W - 1, 0, AMOLED_NAT_H - 1);

    /* Point double 32KB DMA staging buffers into dedicated internal DMA SRAM */
    amoled_dma_buf[0] = (uint16_t *)amoled_pingpong_dma;
    amoled_dma_buf[1] = (uint16_t *)(amoled_pingpong_dma + AMOLED_DMA_BUF_BYTES);

    /* Clear entire 410x502 AMOLED to pure true black */
    co5300_fill_solid(0x0000);

    co5300_cmd(0x29, NULL, 0); /* Display ON */
    vTaskDelay(pdMS_TO_TICKS(30));

    ESP_LOGI(TAG, "CO5300AF-51 QSPI AMOLED 410x502 ready (DMA staging: %p, %p, %u B each)",
             (void *)amoled_dma_buf[0], (void *)amoled_dma_buf[1], (unsigned)AMOLED_DMA_BUF_BYTES);
}

/* Round LVGL invalidated areas to 2-pixel boundaries (CO5300 native 462x346) */
static void amoled_rounder_cb(lv_event_t *e) {
    lv_area_t *a = (lv_area_t *)lv_event_get_param(e);
    a->x1 = (a->x1 & ~1);
    a->y1 = (a->y1 & ~1);
    a->x2 = (a->x2 | 1);
    a->y2 = (a->y2 | 1);
    if (a->x2 >= UI_W) a->x2 = UI_W - 1;
    if (a->y2 >= UI_H) a->y2 = UI_H - 1;
}

static void co5300_reinit_panel_core1(void) {
    tft_wait_dma_done();
    gpio_set_level(AMOLED_EN_GPIO, 1);
    gpio_set_level(AMOLED_RST_GPIO, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(AMOLED_RST_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(120));

    co5300_cmd(0x11, NULL, 0);
    vTaskDelay(pdMS_TO_TICKS(100));
    { const uint8_t d[] = {0x80}; co5300_cmd(0xC4, d, sizeof(d)); }
    { const uint8_t d[] = {0x55}; co5300_cmd(0x3A, d, sizeof(d)); }
    { const uint8_t d[] = {0x00}; co5300_cmd(0x35, d, sizeof(d)); }
    { const uint8_t d[] = {0x20}; co5300_cmd(0x53, d, sizeof(d)); }
    /* Soft-start brightness ramp to prevent inrush current dip */
    { const uint8_t d[] = {0x38}; co5300_cmd(0x51, d, sizeof(d)); }
    co5300_set_window(0, AMOLED_NAT_W - 1, 0, AMOLED_NAT_H - 1);
    co5300_cmd(0x29, NULL, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    { const uint8_t d[] = {amoled_last_hw_br}; co5300_cmd(0x51, d, sizeof(d)); }
    amoled_painted_border_be = 0xFFFFu; /* Force outer border repaint on next flush */
}

static void co5300_fill_native_rect_be(uint16_t nx0, uint16_t nx1, uint16_t ny0, uint16_t ny1, uint16_t color_be) {
    if (nx1 < nx0 || ny1 < ny0) return;
    int w = (int)(nx1 - nx0 + 1);
    int h = (int)(ny1 - ny0 + 1);
    int max_rows = (int)(AMOLED_DMA_BUF_BYTES / (size_t)(w * 2));
    if (max_rows < 2) max_rows = 2;
    if (max_rows > h) max_rows = h;
    uint16_t *buf = amoled_dma_buf[0];
    size_t fill_px = (size_t)w * (size_t)max_rows;
    for (size_t i = 0; i < fill_px; ++i) buf[i] = color_be;

    tft_wait_dma_done();
    co5300_set_window(nx0, nx1, ny0, ny1);
    int row = 0;
    int first = 1;
    while (row < h) {
        int chunk = h - row;
        if (chunk > max_rows) chunk = max_rows;
        memset(&amoled_dma_tx, 0, sizeof(amoled_dma_tx));
        amoled_dma_tx.base.flags = SPI_TRANS_MODE_QIO;
        amoled_dma_tx.base.cmd = 0x32;
        amoled_dma_tx.base.addr = first ? 0x002C00u : 0x003C00u;
        amoled_dma_tx.base.length = (size_t)w * (size_t)chunk * 16u;
        amoled_dma_tx.base.tx_buffer = buf;
        (void)spi_device_polling_transmit(tft_spi, (spi_transaction_t *)&amoled_dma_tx);
        first = 0;
        row += chunk;
    }
}

static void co5300_paint_border_core1(uint16_t border_be) {
    /* Paint only the 4 thin static bezel strips around the safe viewport (462x346 inside 502x410) */
    co5300_fill_native_rect_be(0, AMOLED_NAT_W - 1, 0, AMOLED_SAFE_X0 - 1, border_be);
    co5300_fill_native_rect_be(0, AMOLED_NAT_W - 1, AMOLED_SAFE_X0 + AMOLED_SAFE_W, AMOLED_NAT_H - 1, border_be);
    uint16_t ny0 = AMOLED_SAFE_X0;
    uint16_t ny1 = AMOLED_SAFE_X0 + AMOLED_SAFE_W - 1;
    /* Top landscape strip -> native high-X; Bottom landscape strip -> native low-X */
    co5300_fill_native_rect_be(0, AMOLED_SAFE_Y0 - 1, ny0, ny1, border_be);
    co5300_fill_native_rect_be(AMOLED_NAT_W - AMOLED_SAFE_Y0, AMOLED_NAT_W - 1, ny0, ny1, border_be);
    amoled_painted_border_be = border_be;
}

static inline uint16_t rgb565_be_dim(uint16_t px_be, int k_16) {
    uint16_t p = __builtin_bswap16(px_be);
    uint32_t r = ((p >> 11) * (uint32_t)k_16) >> 4;
    uint32_t g = (((p >> 5) & 0x3Fu) * (uint32_t)k_16) >> 4;
    uint32_t b = ((p & 0x1Fu) * (uint32_t)k_16) >> 4;
    return __builtin_bswap16((uint16_t)((r << 11) | (g << 5) | b));
}

static void amoled_execute_composite(const amoled_flush_job_t *job) {
    const uint16_t *sa = job->snap_a;
    const uint16_t *sb = job->snap_b; /* NULL = iOS Rubber-Band edge bounce over Ice Blue backdrop */
    if (!sa) return;

    if (amoled_need_reinit) {
        amoled_need_reinit = 0;
        co5300_reinit_panel_core1();
    }
    uint16_t border_be = amoled_border_be;
    if (amoled_painted_border_be != border_be) {
        co5300_paint_border_core1(border_be);
    }

    const int dst_w = UI_H; /* 346 native X */
    const int dst_h = UI_W; /* 462 native Y */
    const uint16_t nx0 = (uint16_t)(AMOLED_NAT_W - 1 - (AMOLED_SAFE_Y0 + UI_H - 1));
    const uint16_t nx1 = (uint16_t)(AMOLED_NAT_W - 1 - AMOLED_SAFE_Y0);
    const uint16_t ny0 = (uint16_t)AMOLED_SAFE_X0;
    const uint16_t ny1 = (uint16_t)(AMOLED_SAFE_X0 + UI_W - 1);

    /* Sync to 60Hz TE V-Blank for tear-free locked 60.0 FPS swipes */
    if (amoled_te_sem && amoled_te_ever_seen) {
        int64_t since_te_us = esp_timer_get_time() - amoled_te_last_us;
        if (since_te_us >= 3000 && since_te_us < 100000) {
            (void)xSemaphoreTake(amoled_te_sem, 0);
            (void)xSemaphoreTake(amoled_te_sem, pdMS_TO_TICKS(18));
        }
    }

    int max_rows = (int)(AMOLED_DMA_BUF_BYTES / (size_t)(dst_w * 2));
    if (max_rows > 64) max_rows = 64;
    max_rows &= ~1;

    int64_t t0 = esp_timer_get_time();
    tft_wait_dma_done();
    co5300_set_window(nx0, nx1, ny0, ny1);

    int is_h = job->comp_horiz;
    int d = job->comp_d;
    int row_off = 0;
    int first = 1;
    while (row_off < dst_h) {
        int chunk = dst_h - row_off;
        if (chunk > max_rows) chunk = max_rows;

        uint16_t *dst = amoled_dma_buf[amoled_dma_idx];
        amoled_dma_idx ^= 1;

        if (is_h) {
            /* Horizontal Push + 4px iOS Soft Edge Shadow (or Rubber-Band if sb == NULL) */
            int shift = (d < 0) ? -d : d;
            if (shift > dst_h) shift = dst_h;
            int split = (d <= 0) ? (dst_h - shift) : shift;
            int has_seam = (sb != NULL && shift > 0 && shift < dst_h);
            for (int r = 0; r < chunk; ++r) {
                int gy = row_off + r;
                uint16_t *out = dst + (size_t)r * (size_t)dst_w;
                if (d <= 0) {
                    /* SWIPE_LEFT: from shifts left, to enters from right */
                    if (gy < split) {
                        memcpy(out, sa + (size_t)(gy + shift) * (size_t)dst_w, (size_t)dst_w * 2u);
                        int dist = split - 1 - gy;
                        if (has_seam && dist < 4) {
                            static const int k_sh[4] = {12, 13, 14, 15};
                            int k = k_sh[dist];
                            for (int dx = 0; dx < dst_w; ++dx) out[dx] = rgb565_be_dim(out[dx], k);
                        }
                    } else if (sb) {
                        memcpy(out, sb + (size_t)(gy - split) * (size_t)dst_w, (size_t)dst_w * 2u);
                    } else {
                        for (int dx = 0; dx < dst_w; ++dx) out[dx] = border_be;
                    }
                } else {
                    /* SWIPE_RIGHT: from shifts right, to enters from left */
                    if (gy < shift) {
                        if (sb) {
                            memcpy(out, sb + (size_t)(dst_h - shift + gy) * (size_t)dst_w, (size_t)dst_w * 2u);
                        } else {
                            for (int dx = 0; dx < dst_w; ++dx) out[dx] = border_be;
                        }
                    } else {
                        memcpy(out, sa + (size_t)(gy - shift) * (size_t)dst_w, (size_t)dst_w * 2u);
                        int dist = gy - shift;
                        if (has_seam && dist < 4) {
                            static const int k_sh[4] = {12, 13, 14, 15};
                            int k = k_sh[dist];
                            for (int dx = 0; dx < dst_w; ++dx) out[dx] = rgb565_be_dim(out[dx], k);
                        }
                    }
                }
            }
        } else {
            /* Vertical Push + 4px iOS Soft Edge Shadow (or Rubber-Band if sb == NULL) */
            int shift = (d < 0) ? -d : d;
            if (shift > dst_w) shift = dst_w;
            int keep = dst_w - shift;
            int has_seam = (sb != NULL && shift > 0 && shift < dst_w);
            static const int k_sh[4] = {12, 13, 14, 15};
            for (int r = 0; r < chunk; ++r) {
                int gy = row_off + r;
                uint16_t *out = dst + (size_t)r * (size_t)dst_w;
                const uint16_t *ra = sa + (size_t)gy * (size_t)dst_w;
                const uint16_t *rb = sb ? (sb + (size_t)gy * (size_t)dst_w) : NULL;
                if (d <= 0) {
                    /* SWIPE_UP: to enters from bottom (low nx), from shifts up (high nx) */
                    if (shift > 0) {
                        if (rb) memcpy(out, rb + keep, (size_t)shift * 2u);
                        else    for (int i = 0; i < shift; ++i) out[i] = border_be;
                    }
                    if (keep > 0) {
                        memcpy(out + shift, ra, (size_t)keep * 2u);
                        if (has_seam) {
                            int lim = (keep < 4) ? keep : 4;
                            for (int i = 0; i < lim; ++i) out[shift + i] = rgb565_be_dim(out[shift + i], k_sh[i]);
                        }
                    }
                } else {
                    /* SWIPE_DOWN: from shifts down (low nx), to enters from top (high nx) */
                    if (keep > 0) {
                        memcpy(out, ra + shift, (size_t)keep * 2u);
                        if (has_seam) {
                            int lim = (keep < 4) ? keep : 4;
                            for (int i = 0; i < lim; ++i) out[keep - 1 - i] = rgb565_be_dim(out[keep - 1 - i], k_sh[i]);
                        }
                    }
                    if (shift > 0) {
                        if (rb) memcpy(out + keep, rb, (size_t)shift * 2u);
                        else    for (int i = 0; i < shift; ++i) out[keep + i] = border_be;
                    }
                }
            }
        }

        if (!first) tft_wait_dma_done();
        memset(&amoled_dma_tx, 0, sizeof(amoled_dma_tx));
        amoled_dma_tx.base.flags = SPI_TRANS_MODE_QIO;
        amoled_dma_tx.base.cmd = 0x32;
        amoled_dma_tx.base.addr = first ? 0x002C00u : 0x003C00u;
        amoled_dma_tx.base.length = (size_t)dst_w * (size_t)chunk * 16u;
        amoled_dma_tx.base.tx_buffer = dst;
        (void)spi_device_queue_trans(tft_spi, (spi_transaction_t *)&amoled_dma_tx, portMAX_DELAY);
        tft_dma_busy = 1;

        first = 0;
        row_off += chunk;
    }
    tft_wait_dma_done();
    uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
    amoled_last_flush_us = us;
    if (us > amoled_max_flush_us) amoled_max_flush_us = us;
    amoled_flush_frames++;
    amoled_comp_frames++;
}

static void amoled_execute_flush(const amoled_flush_job_t *job) {
    int x1 = job->area.x1, y1 = job->area.y1, x2 = job->area.x2, y2 = job->area.y2;
    int ui_w = x2 - x1 + 1;
    int ui_h = y2 - y1 + 1;
    const uint16_t *src = job->src;
    int fast_mode = job->fast_mode;

    /* Silent Off-Screen Capture-Only Mode (pre-warming PSRAM snapshots behind Owl splash without QSPI flicker!) */
    if (amoled_capture_only) {
        int sslot = job->snap_slot;
        if (sslot >= 0 && sslot < TYVOR_SNAP_SLOTS && page_native_snap[sslot] &&
            ui_w == UI_W && ui_h == UI_H) {
            uint16_t *snap_buf = page_native_snap[sslot];
            for (int sx = 0; sx < UI_W; ++sx) {
                uint16_t *out = snap_buf + (size_t)sx * (size_t)UI_H;
                for (int dx = 0; dx < UI_H; ++dx) {
                    out[dx] = __builtin_bswap16(src[(size_t)(UI_H - 1 - dx) * (size_t)UI_W + (size_t)sx]);
                }
            }
            page_snap_valid[sslot] = 1;
        }
        return;
    }

    /* Auto-recover CO5300 panel safely on Core 1 if TE watchdog detected brownout */
    if (amoled_need_reinit) {
        amoled_need_reinit = 0;
        co5300_reinit_panel_core1();
    }

    /* Apply deferred brightness safely on Core 1 before frame transfer */
    int pbr = amoled_pending_brightness;
    if (pbr >= 0) {
        amoled_pending_brightness = -1;
        uint8_t b = (uint8_t)pbr;
        amoled_last_hw_br = b;
        tft_wait_dma_done();
        co5300_cmd(0x51, &b, 1);
    }

    /* Repaint static outer bezel ONLY when border color changes (boot -> UI -> sleep) */
    uint16_t border_be = amoled_border_be;
    if (amoled_painted_border_be != border_be) {
        co5300_paint_border_core1(border_be);
    }

    /* Direct 1:1 physical pixel mapping inside CO5300 safe viewport (462x346) — ZERO upscaling! */
    int lx0 = AMOLED_SAFE_X0 + x1;
    int lx1 = AMOLED_SAFE_X0 + x2;
    int ly0 = AMOLED_SAFE_Y0 + y1;
    int ly1 = AMOLED_SAFE_Y0 + y2;
    if (lx1 < lx0 || ly1 < ly0) {
        return;
    }

    /* Native portrait CO5300 window: nx = 409 - ly, ny = lx */
    uint16_t nx0 = (uint16_t)(AMOLED_NAT_W - 1 - ly1);
    uint16_t nx1 = (uint16_t)(AMOLED_NAT_W - 1 - ly0);
    uint16_t ny0 = (uint16_t)lx0;
    uint16_t ny1 = (uint16_t)lx1;

    int dst_w = ui_h; /* native X span (exact 1:1 = ui_h, up to 346) */
    int dst_h = ui_w; /* native Y span (exact 1:1 = ui_w, up to 462) */
    (void)fast_mode;

    /* Universal TE V-Sync (GPIO7) when TE is actively pulsing (60Hz):
     * - Inside first 3.0ms V-Blank window: launch DMA immediately (keeps 15.2ms full-frames locked at 60 FPS!)
     * - Outside V-Blank: wait for next TE rising edge (zero tearing)
     * - If TE pin is not pulsing (0Hz), NEVER stall for 18ms timeout! */
    int px_cnt = dst_w * dst_h;
    if (amoled_te_sem && px_cnt > 2000 && amoled_te_ever_seen) {
        int64_t since_te_us = esp_timer_get_time() - amoled_te_last_us;
        if (since_te_us >= 3000 && since_te_us < 100000) {
            (void)xSemaphoreTake(amoled_te_sem, 0);
            (void)xSemaphoreTake(amoled_te_sem, pdMS_TO_TICKS(18));
        }
    }

    int max_rows = (int)(AMOLED_DMA_BUF_BYTES / (size_t)(dst_w * 2));
    if (max_rows < 2) max_rows = 2;
    if (max_rows > 64) max_rows = 64;
    max_rows &= ~1;

    int64_t t_flush_start = esp_timer_get_time();
    tft_wait_dma_done();
    co5300_set_window(nx0, nx1, ny0, ny1);

    int row_off = 0;
    int first = 1;
    while (row_off < dst_h) {
        int chunk = dst_h - row_off;
        if (chunk > max_rows) chunk = max_rows;

        /* TRUE Ping-Pong CPU/DMA Overlap: pure 1:1 8-row cache-tiled transpose (ZERO LUTs, ZERO scaling!) */
        uint16_t *dst = amoled_dma_buf[amoled_dma_idx];
        amoled_dma_idx ^= 1;

        int r = 0;
        while (r < chunk) {
            int sx_base = row_off + r;
            if (r + 15 < chunk) {
                /* 16-row cache-line-friendly transpose (matches ESP32-S3 64B D-Cache line -> 2x fewer PSRAM misses) */
                uint16_t *__restrict o0  = dst + (size_t)(r)      * (size_t)dst_w;
                uint16_t *__restrict o1  = dst + (size_t)(r + 1)  * (size_t)dst_w;
                uint16_t *__restrict o2  = dst + (size_t)(r + 2)  * (size_t)dst_w;
                uint16_t *__restrict o3  = dst + (size_t)(r + 3)  * (size_t)dst_w;
                uint16_t *__restrict o4  = dst + (size_t)(r + 4)  * (size_t)dst_w;
                uint16_t *__restrict o5  = dst + (size_t)(r + 5)  * (size_t)dst_w;
                uint16_t *__restrict o6  = dst + (size_t)(r + 6)  * (size_t)dst_w;
                uint16_t *__restrict o7  = dst + (size_t)(r + 7)  * (size_t)dst_w;
                uint16_t *__restrict o8  = dst + (size_t)(r + 8)  * (size_t)dst_w;
                uint16_t *__restrict o9  = dst + (size_t)(r + 9)  * (size_t)dst_w;
                uint16_t *__restrict o10 = dst + (size_t)(r + 10) * (size_t)dst_w;
                uint16_t *__restrict o11 = dst + (size_t)(r + 11) * (size_t)dst_w;
                uint16_t *__restrict o12 = dst + (size_t)(r + 12) * (size_t)dst_w;
                uint16_t *__restrict o13 = dst + (size_t)(r + 13) * (size_t)dst_w;
                uint16_t *__restrict o14 = dst + (size_t)(r + 14) * (size_t)dst_w;
                uint16_t *__restrict o15 = dst + (size_t)(r + 15) * (size_t)dst_w;
                for (int dx = 0; dx < dst_w; ++dx) {
                    const uint16_t *__restrict row_p = src + (size_t)(ui_h - 1 - dx) * (size_t)ui_w + (size_t)sx_base;
                    o0[dx]  = __builtin_bswap16(row_p[0]);  o1[dx]  = __builtin_bswap16(row_p[1]);
                    o2[dx]  = __builtin_bswap16(row_p[2]);  o3[dx]  = __builtin_bswap16(row_p[3]);
                    o4[dx]  = __builtin_bswap16(row_p[4]);  o5[dx]  = __builtin_bswap16(row_p[5]);
                    o6[dx]  = __builtin_bswap16(row_p[6]);  o7[dx]  = __builtin_bswap16(row_p[7]);
                    o8[dx]  = __builtin_bswap16(row_p[8]);  o9[dx]  = __builtin_bswap16(row_p[9]);
                    o10[dx] = __builtin_bswap16(row_p[10]); o11[dx] = __builtin_bswap16(row_p[11]);
                    o12[dx] = __builtin_bswap16(row_p[12]); o13[dx] = __builtin_bswap16(row_p[13]);
                    o14[dx] = __builtin_bswap16(row_p[14]); o15[dx] = __builtin_bswap16(row_p[15]);
                }
                r += 16;
            } else {
                uint16_t *__restrict out = dst + (size_t)r * (size_t)dst_w;
                for (int dx = 0; dx < dst_w; ++dx) {
                    out[dx] = __builtin_bswap16(src[(size_t)(ui_h - 1 - dx) * (size_t)ui_w + (size_t)sx_base]);
                }
                r++;
            }
        }

        /* Mirror freshly transposed chunk into PSRAM native snapshot (for 0-render 60Hz swipes!) */
        int sslot = job->snap_slot;
        if (sslot >= 0 && sslot < TYVOR_SNAP_SLOTS && page_native_snap[sslot]) {
            uint16_t *snap_buf = page_native_snap[sslot];
            if (ui_w == UI_W && ui_h == UI_H) {
                memcpy(snap_buf + (size_t)row_off * (size_t)UI_H, dst, (size_t)chunk * (size_t)UI_H * 2u);
            } else if (page_snap_valid[sslot]) {
                int nx_off = (UI_H - 1) - y2;
                for (int r2 = 0; r2 < chunk; ++r2) {
                    memcpy(snap_buf + (size_t)(x1 + row_off + r2) * (size_t)UI_H + (size_t)nx_off,
                           dst + (size_t)r2 * (size_t)dst_w, (size_t)dst_w * 2u);
                }
            }
        }

        /* Wait only for the previous chunk's DMA right before queuing the newly prepared chunk */
        if (!first) {
            tft_wait_dma_done();
        }
        memset(&amoled_dma_tx, 0, sizeof(amoled_dma_tx));
        amoled_dma_tx.base.flags = SPI_TRANS_MODE_QIO;
        amoled_dma_tx.base.cmd = 0x32;
        amoled_dma_tx.base.addr = first ? 0x002C00u : 0x003C00u;
        amoled_dma_tx.base.length = (size_t)dst_w * (size_t)chunk * 16u;
        amoled_dma_tx.base.tx_buffer = dst;
        (void)spi_device_queue_trans(tft_spi, (spi_transaction_t *)&amoled_dma_tx, portMAX_DELAY);
        tft_dma_busy = 1;

        first = 0;
        row_off += chunk;
    }
    tft_wait_dma_done();
    if (job->snap_slot >= 0 && job->snap_slot < TYVOR_SNAP_SLOTS &&
        page_native_snap[job->snap_slot] && ui_w == UI_W && ui_h == UI_H) {
        page_snap_valid[job->snap_slot] = 1;
    }
    uint32_t flush_us = (uint32_t)(esp_timer_get_time() - t_flush_start);
    amoled_last_flush_us = flush_us;
    if (flush_us > amoled_max_flush_us) amoled_max_flush_us = flush_us;
    amoled_flush_frames++;
}

static void amoled_flush_task(void *arg) {
    (void)arg;
    for (;;) {
        if (xSemaphoreTake(amoled_flush_req_sem, portMAX_DELAY) == pdTRUE) {
            amoled_flush_job_t job = amoled_job;
            if (job.is_comp) {
                amoled_execute_composite(&job);
            } else {
                amoled_execute_flush(&job);
            }
            xSemaphoreGive(amoled_flush_idle_sem);
        }
    }
}

static void amoled_submit_composite(int slot_a, int slot_b, int is_horiz, int d_px) {
    if (!amoled_flush_req_sem || !amoled_flush_idle_sem) return;
    if (slot_a < 0 || !page_snap_valid[slot_a]) return;
    if (slot_b >= 0 && !page_snap_valid[slot_b]) return;
    xSemaphoreTake(amoled_flush_idle_sem, portMAX_DELAY);
    amoled_job.is_comp = 1;
    amoled_job.snap_a = page_native_snap[slot_a];
    amoled_job.snap_b = (slot_b >= 0) ? page_native_snap[slot_b] : NULL;
    amoled_job.comp_horiz = is_horiz;
    amoled_job.comp_d = d_px;
    xSemaphoreGive(amoled_flush_req_sem);
}

static void amoled_start_core1_pipeline(void) {
    amoled_te_sem = xSemaphoreCreateBinary();
    amoled_flush_req_sem = xSemaphoreCreateBinary();
    amoled_flush_idle_sem = xSemaphoreCreateBinary();
    xSemaphoreGive(amoled_flush_idle_sem);

    /* Attach rising-edge V-Sync interrupt on AMOLED_TE (GPIO7) */
    gpio_set_intr_type(AMOLED_TE_GPIO, GPIO_INTR_POSEDGE);
    esp_err_t isr_err = gpio_install_isr_service(0);
    if (isr_err == ESP_OK || isr_err == ESP_ERR_INVALID_STATE) {
        (void)gpio_isr_handler_add(AMOLED_TE_GPIO, amoled_te_isr_handler, NULL);
    }

    /* High priority (23) on Core 1 dedicated exclusively to tear-free 60Hz QSPI DMA */
    xTaskCreatePinnedToCore(amoled_flush_task, "amoled_qspi", 8192, NULL, configMAX_PRIORITIES - 2, &amoled_flush_task_handle, 1);
    ESP_LOGI(TAG, "Dual-Core QSPI Flush (Core 1 prio %d) + 60Hz TE V-Sync (GPIO%d) active",
             (int)(configMAX_PRIORITIES - 2), AMOLED_TE_GPIO);
}

static void fast_rgb565_flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px) {
    if (amoled_flush_req_sem && amoled_flush_idle_sem) {
        xSemaphoreTake(amoled_flush_idle_sem, portMAX_DELAY);
        amoled_job.is_comp = 0;
        amoled_job.disp = d;
        amoled_job.area = *a;
        amoled_job.src = (const uint16_t *)px;
        amoled_job.fast_mode = amoled_fast_motion;
        amoled_job.snap_slot = amoled_capture_slot;
        xSemaphoreGive(amoled_flush_req_sem);
        /* True Dual-Core Parallelism: unlock LVGL on Core 0 to render Frame N+1 into the second
         * PSRAM buffer WHILE Core 1 transposes & DMAs Frame N! (idle_sem guarantees zero race). */
        lv_display_flush_ready(d);
    } else {
        amoled_flush_job_t job = {0, d, *a, (const uint16_t *)px, amoled_fast_motion, amoled_capture_slot, NULL, NULL, 0, 0};
        amoled_execute_flush(&job);
        lv_display_flush_ready(d);
    }
}

static int tft_write_region(void *ctx, const tyvor_display_region_t *r, const uint8_t *bytes, size_t n) {
    (void)ctx;
    (void)r;
    (void)bytes;
    (void)n;
    return 0;
}

/* ============================================================================
 * CAPACITIVE TOUCH I2C DRIVER (FT3168 @ 0x38, fallback CST816/CST820 @ 0x15)
 * Pins: SDA=GPIO5, SCL=GPIO6, RST=GPIO4, IRQ=GPIO15
 * ========================================================================== */
static i2c_master_bus_handle_t touch_i2c_bus = NULL;
static i2c_master_dev_handle_t touch_i2c_dev = NULL;
static uint8_t touch_i2c_addr = 0;

static void amoled_touch_init(void) {
    /* Hardware reset touch controller (TOUCH_RST_N = GPIO4) */
    gpio_set_level(TOUCH_RST_GPIO, 0);
    vTaskDelay(pdMS_TO_TICKS(15));
    gpio_set_level(TOUCH_RST_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(150));

    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = TOUCH_SDA_GPIO,
        .scl_io_num = TOUCH_SCL_GPIO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = false, /* External hardware pull-ups installed on PCB */
    };
    if (i2c_new_master_bus(&bus_cfg, &touch_i2c_bus) != ESP_OK) {
        ESP_LOGE(TAG, "Touch I2C bus init failed");
        return;
    }

    /* Probe known capacitive touch addresses: CST9217 (0x5A), FT3168/FT6336 (0x38), CST816/820 (0x15) */
    static const uint8_t candidates[] = {0x5A, 0x38, 0x15, 0x5D, 0x14};
    for (size_t i = 0; i < sizeof(candidates); ++i) {
        if (i2c_master_probe(touch_i2c_bus, candidates[i], 50) == ESP_OK) {
            touch_i2c_addr = candidates[i];
            break;
        }
    }

    if (touch_i2c_addr == 0) {
        ESP_LOGW(TAG, "No known touch IC at 0x38/0x15; scanning full I2C bus...");
        for (uint8_t addr = 0x08; addr < 0x78; ++addr) {
            if (i2c_master_probe(touch_i2c_bus, addr, 25) == ESP_OK) {
                ESP_LOGI(TAG, "I2C device found at 0x%02X", addr);
                if (touch_i2c_addr == 0) touch_i2c_addr = addr;
            }
        }
    }

    if (touch_i2c_addr != 0) {
        i2c_device_config_t dev_cfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = touch_i2c_addr,
            .scl_speed_hz = 400000,
        };
        if (i2c_master_bus_add_device(touch_i2c_bus, &dev_cfg, &touch_i2c_dev) == ESP_OK) {
            ESP_LOGI(TAG, "Capacitive touch ready at I2C 0x%02X (SDA=%d SCL=%d RST=%d IRQ=%d)",
                     touch_i2c_addr, TOUCH_SDA_GPIO, TOUCH_SCL_GPIO, TOUCH_RST_GPIO, TOUCH_IRQ_GPIO);
        }
    } else {
        ESP_LOGW(TAG, "Capacitive touch IC not detected on I2C (SDA=%d SCL=%d)", TOUCH_SDA_GPIO, TOUCH_SCL_GPIO);
    }
}

enum {
    FIGMA_PAGE_HOME = 0,
    FIGMA_PAGE_MODELS,
    FIGMA_PAGE_MODEL_LAYOUT,
    FIGMA_PAGE_MODEL_EDIT,
    FIGMA_PAGE_CH_VIEW,
    FIGMA_PAGE_CHANNELS,
    FIGMA_PAGE_TELEMETRY,
    FIGMA_PAGE_QUICK_SETTINGS,
    FIGMA_PAGE_QUICKSET_MENU,
    FIGMA_PAGE_TX_POWER,
    FIGMA_PAGE_ELRS_SET,
    FIGMA_PAGE_RF_OUTPUT,
    FIGMA_PAGE_FIND,
    FIGMA_PAGE_BIND,
    FIGMA_PAGE_SETTINGS_MENU,
    FIGMA_PAGE_STICK_CAL,
    FIGMA_PAGE_STICK_MODE,
    FIGMA_PAGE_SCR_SAVER,
    FIGMA_PAGE_LANGUAGE,
    FIGMA_PAGE_THR_LOCK,
    FIGMA_PAGE_RESET,
    FIGMA_PAGE_ABOUT,
    FIGMA_PAGE_SLEEP_SAVER,
    FIGMA_PAGE_CHARGING,
    FIGMA_PAGE_COUNT
};

static tyvor_ext_hw_t g_esp_hw = {0};

static void on_esp_ext_hw_rx(void *ctx, const uint8_t *pl, uint8_t len, uint64_t now) {
    (void)ctx;
    (void)now;
    (void)tyvor_ext_decode_hw(pl, len, &g_esp_hw);
}

/* ============================================================================
 * REAL TRANSMITTER OS — MODEL PROFILES (LittleFS Dynamic 1..16 Models in tyvor_storage.c)
 * ========================================================================== */
static void f_init_model_setup_state(void);

static inline int f_clamp_model_idx(int idx) {
    if (os_model_count < 1) return 0;
    if (idx < 0) return 0;
    if (idx >= os_model_count) return os_model_count - 1;
    return idx;
}

static inline int f_mod_tab_win_start(void) {
    if (os_model_count <= 4) return 0;
    int s = os_viewed_model - 1;
    if (s < 0) s = 0;
    if (s > os_model_count - 4) s = os_model_count - 4;
    return s;
}

static int os_edit_slot_idx = -1; /* -1 = overview, 0..2 = widget picker open for slot */
static int os_model_modal_open = 0;
static int os_power_idx = 2;    /* 0=100mW, 1=250mW, 2=400mW, 3=500mW, 4=1000mW */
static const uint16_t k_power_mw_table[5] = {50, 100, 200, 400, 500};
static int os_elrs_rate_idx = 2;/* 0=50Hz, 1=150Hz, 2=250Hz, 3=500Hz */
static const uint16_t k_elrs_rate_table[4] = {50, 150, 250, 500};
static int os_finder_active = 0;
static int os_rf_output_on = 0;
static int os_rf_external = 0;  /* 0=Internal TX, 1=External TX */
static int os_bind_active = 0;
static int os_telem_ratio_idx = 2; /* 0=1:2, 1=1:16, 2=1:64, 3=1:128 */
static const char *k_telem_ratio_table[4] = {"1:2", "1:16", "1:64", "1:128"};
static int os_model_match = 1;
static uint64_t os_qs_local_grace_ms = 0;
static int os_lang_vi = 0;
static int os_stick_mode = 2;   /* Mode 2 (default) or Mode 1 */
static int os_thr_lock_on = 1;  /* Safety Throttle Lock when DISARMED */
static int os_brightness_pct = 100;
static int os_volume_pct = 45;
static int os_bt_enabled = 1;
static int os_touch_locked = 0;
static int os_cal_done_flash = 0;
static uint32_t os_sleep_timeout_sec = 120;
static const uint32_t k_sleep_timeout_table[5] = {15, 30, 60, 120, 0};

static unsigned figma_page = 0xFFu;
static unsigned nav_return_page = 0; /* Page to return to from CH_VIEW / CHANNELS */
static int touch_last_x = 160, touch_last_y = 120, touch_last_z = 0;
static int touch_down, touch_start_x, touch_start_y;
static int touch_best_x = 160, touch_best_y = 120, touch_best_z = 0;
static int touch_drag_frames = 0;
static int touch_is_swiping = 0;
static uint64_t touch_suppress_click_until_ms = 0;
static uint64_t last_user_activity_ms = 0;
static int sleep_active = 0;
static unsigned active_non_sleep_page = 0; /* FIGMA_PAGE_HOME */

static int amoled_touch_sample(int *out_x, int *out_y) {
    if (!touch_i2c_dev) return 0;

    static int cst_pressed = 0;
    static int cst_x = 160, cst_y = 120;
    static uint64_t cst_last_event_ms = 0;

    uint64_t now_t = millis();
    int irq = gpio_get_level(TOUCH_IRQ_GPIO);

    if (touch_i2c_addr == 0x5A) {
        /* Hynitron CST9217 (2.06" AMOLED 410x502):
         * IRQ-driven latched readout — only access I2C when TOUCH_IRQ_N is LOW
         * so we never NACK a sleeping IC and never drop mid-drag between 60Hz scans. */
        if (irq == 0) {
            uint8_t reg[2] = {0xD0, 0x00};
            uint8_t buf[7] = {0};
            if (i2c_master_transmit_receive(touch_i2c_dev, reg, 2, buf, sizeof(buf), 15) == ESP_OK) {
                uint8_t ack[3] = {0xD0, 0x00, 0xAB};
                (void)i2c_master_transmit(touch_i2c_dev, ack, sizeof(ack), 15);

                if (buf[6] == 0xAB) {
                    uint8_t fingers = buf[5] & 0x7Fu;
                    uint8_t status  = buf[0] & 0x0Fu;
                    if (fingers >= 1 && fingers <= 2 && status == 0x06) {
                        int tx_nat = ((int)buf[1] << 4) | ((buf[3] >> 4) & 0x0F);
                        int ty_nat = ((int)buf[2] << 4) | (buf[3] & 0x0F);

                        int lx = ty_nat;
                        int ly = (AMOLED_NAT_W - 1) - tx_nat;
                        int sx = ((lx - AMOLED_SAFE_X0) * 320) / AMOLED_SAFE_W;
                        int sy = ((ly - AMOLED_SAFE_Y0) * 240) / AMOLED_SAFE_H;
                        if (sx < 0) sx = 0;
                        if (sx > 319) sx = 319;
                        if (sy < 0) sy = 0;
                        if (sy > 239) sy = 239;

                        /* Light jitter deadzone (<=2 px) only when stationary; exact 1px precision during drag */
                        if (!cst_pressed || touch_is_swiping || abs(sx - cst_x) > 2 || abs(sy - cst_y) > 2) {
                            cst_x = sx;
                            cst_y = sy;
                        }
                        cst_pressed = 1;
                        cst_last_event_ms = now_t;
                    } else {
                        /* Explicit CST9217 release packet */
                        cst_pressed = 0;
                    }
                }
            }
        } else if (cst_pressed && (now_t - cst_last_event_ms > 120)) {
            /* Safety release timeout if a finger-up IRQ was missed */
            cst_pressed = 0;
        }

        if (!cst_pressed) {
            return 0;
        }
        *out_x = cst_x;
        *out_y = cst_y;
        touch_last_z = 1000;
        return 1;
    }

    /* Fallback: FocalTech FT3168 (0x38) / CST816 (0x15): 8-bit reg 0x02, 5-byte packet */
    static uint64_t next_poll_ms = 0;
    if (irq != 0 && !touch_down && now_t < next_poll_ms) {
        return 0;
    }
    next_poll_ms = now_t + 12;

    uint8_t reg = 0x02;
    uint8_t buf[5] = {0};
    if (i2c_master_transmit_receive(touch_i2c_dev, &reg, 1, buf, sizeof(buf), 15) != ESP_OK) {
        return 0;
    }
    uint8_t points = buf[0] & 0x0Fu;
    if (points == 0 || points > 2) {
        return 0;
    }
    int tx_nat = ((int)(buf[1] & 0x0Fu) << 8) | buf[2];
    int ty_nat = ((int)(buf[3] & 0x0Fu) << 8) | buf[4];

    int lx = ty_nat;
    int ly = (AMOLED_NAT_W - 1) - tx_nat;
    int sx = ((lx - AMOLED_SAFE_X0) * 320) / AMOLED_SAFE_W;
    int sy = ((ly - AMOLED_SAFE_Y0) * 240) / AMOLED_SAFE_H;
    if (sx < 0) sx = 0;
    if (sx > 319) sx = 319;
    if (sy < 0) sy = 0;
    if (sy > 239) sy = 239;

    *out_x = sx;
    *out_y = sy;
    touch_last_z = 1000;
    return 1;
}

/* ============================================================================
 * TYVOR OS — TOUCH NAVIGATION ARCHITECTURE (SPECIFICATION SECTIONS 1–8)
 * Separated into:
 *   1. Gesture Recognition   (tyvor_gesture_t)
 *   2. Navigation Controller (tyvor_nav_resolve_target)
 *   3. Transition Controller (tyvor_transition_t — 1:1 Dual-Screen Finger-Follow)
 * ========================================================================== */
#define TYVOR_PAGE_NONE          0xFFu
#define TYVOR_GESTURE_LOCK_PX    8     /* Crisp 8px lock for instant zero-jump swipe response */
#define TYVOR_COMMIT_HORIZ_PX    28    /* Commit threshold for horizontal swipe */
#define TYVOR_COMMIT_VERT_PX     24    /* Commit threshold for vertical swipe */
#define TYVOR_SWIPE_COOLDOWN_MS  35    /* Snappy rapid-fire consecutive swipes (Oxbot feel) */

typedef enum {
    TYVOR_AXIS_NONE = 0,
    TYVOR_AXIS_HORIZ,
    TYVOR_AXIS_VERT
} tyvor_gesture_axis_t;

typedef enum {
    TYVOR_SWIPE_NONE = 0,
    TYVOR_SWIPE_RIGHT, /* Finger moves Left -> Right (dx > 0): Vuốt sang phải → */
    TYVOR_SWIPE_LEFT,  /* Finger moves Right -> Left (dx < 0): Vuốt sang trái ← */
    TYVOR_SWIPE_DOWN,  /* Finger moves Top -> Bottom (dy > 0): Vuốt xuống ↓     */
    TYVOR_SWIPE_UP     /* Finger moves Bottom -> Top (dy < 0): Vuốt lên ↑       */
} tyvor_swipe_dir_t;

typedef enum {
    TYVOR_TRANS_IDLE = 0,
    TYVOR_TRANS_DRAGGING,
    TYVOR_TRANS_COMMITTING,
    TYVOR_TRANS_SNAPPING_BACK
} tyvor_trans_state_t;

typedef struct {
    tyvor_gesture_axis_t locked_axis;
    tyvor_swipe_dir_t    active_dir;
    uint64_t             cooldown_until_ms;
} tyvor_gesture_t;

typedef struct {
    tyvor_trans_state_t  state;
    tyvor_gesture_axis_t axis;
    tyvor_swipe_dir_t    dir;
    unsigned             from_page;
    unsigned             to_page;
    int                  offset_px; /* Current screen displacement along locked axis */
    int                  span_px;   /* 320 for HORIZ, 240 for VERT */
} tyvor_transition_t;

static tyvor_gesture_t    g_gesture = {TYVOR_AXIS_NONE, TYVOR_SWIPE_NONE, 0};
static tyvor_transition_t g_trans   = {TYVOR_TRANS_IDLE, TYVOR_AXIS_NONE, TYVOR_SWIPE_NONE,
                                       FIGMA_PAGE_HOME, TYVOR_PAGE_NONE, 0, 320};

static lv_obj_t *page_containers[FIGMA_PAGE_COUNT];
static uint8_t   page_built[FIGMA_PAGE_COUNT];

static void f_ensure_page_built(unsigned page);
static void f_invalidate_page(unsigned page);
static void f_open_page(unsigned page);
static void f_open_page_dir(unsigned page, int enter_x, int enter_y);
static void f_navigate_back(void);
static void f_open_model_confirm_modal(int target_idx);
static void f_sync_model_confirm_modal(int target_idx);
static void f_close_model_confirm_modal(void);
static void f_confirm_switch_model(void);
static void f_refresh_models_page_dir(int enter_x);
static void esp_send_quickset_cmd(uint8_t cmd);
static void esp_send_ext_ch_cfg(int ch);
static void esp_send_ext_model_cfg(int model_idx);
static void f_quickset_handle_card(int idx);
static void f_tx_power_select(int idx);
static void f_elrs_handle_row(int row);
static void f_rf_output_handle_row(int row);
static void f_find_toggle(void);
static void f_bind_toggle(void);
static void f_settings_handle_card(int idx);
static void f_stick_cal_toggle(void);
static void f_stick_rev_toggle(int ch_idx);
static lv_obj_t *w_home_find_zone;
static void f_stick_cal_reset(void);
static void f_scr_saver_select(int idx);
static void os_config_save(void);
static void os_config_load(void);
static tyvor_usb_mode_t os_usb_mode = TYVOR_USB_MODE_NONE;
static lv_obj_t *w_usb_modal_overlay = NULL;
static lv_obj_t *w_usb_sim_pill = NULL;
static int os_usb_rf_was_on = 1;
static void f_usb_modal_open(void);
static void f_usb_modal_close(void);
static void f_usb_select_mode(tyvor_usb_mode_t mode);
static int os_ch_edit_idx = -1; /* -1 = 10-CH Overview, 0..9 = Setup Detail for CH1..CH10 */
static void f_channels_handle_tap(int tx, int ty);
static void f_language_select(int vi_on);
static void f_thr_lock_toggle(void);
static int os_reset_scope = 1; /* 0 = Settings Only, 1 = Factory Reset All */
static lv_obj_t *w_settings_vp = NULL;
static void f_reset_handle_tap(int tx, int ty);
static int os_setup_step = 0;       /* 0 = Sel Model, 1 = Sel Layout */
static int os_setup_model_opt = 0;  /* 0=CRU, 1=QUAD, 2=FIXED, 3=VTAIL */
static int os_setup_layout_opt = 0; /* 0=Style 1, 1=Style 2, 2=Full Screen, 3=Grid 3x3 */

/* ----------------------------------------------------------------------------
 * MODULE 1: NAVIGATION CONTROLLER (Sections 2 & 3 — Forward & Reverse Flows)
 * ----------------------------------------------------------------------------
 * Section 2 — Forward Flows:
 *   HOME           + Vuốt sang phải → (SWIPE_RIGHT) => Model Selection
 *   HOME           + Vuốt sang trái ← (SWIPE_LEFT)  => Telemetry
 *   HOME           + Vuốt xuống ↓     (SWIPE_DOWN)  => Quick Settings (QUICKSET_MENU)
 *   Quick Settings + Vuốt sang phải → (SWIPE_RIGHT) => Settings
 *   Settings       + Vuốt sang phải → (SWIPE_RIGHT) => About
 *
 * Section 3 — Reverse Flows:
 *   Model Selection + Vuốt sang trái ← (SWIPE_LEFT)  => HOME
 *   Telemetry       + Vuốt sang phải → (SWIPE_RIGHT) => HOME
 *   Quick Settings  + Vuốt lên ↑       (SWIPE_UP)    => HOME
 *   Settings        + Vuốt sang trái ← (SWIPE_LEFT)  => Quick Settings
 *   About           + Vuốt sang trái ← (SWIPE_LEFT)  => Settings
 * -------------------------------------------------------------------------- */
static unsigned tyvor_nav_resolve_target(unsigned cur_page, tyvor_swipe_dir_t dir) {
    if (tyvor_keyboard_is_open() || w_usb_modal_overlay != NULL) {
        return cur_page;
    }
    if (cur_page == FIGMA_PAGE_MODELS && os_model_modal_open) {
        return cur_page;
    }
    switch (cur_page) {
    case FIGMA_PAGE_HOME:
        if (dir == TYVOR_SWIPE_RIGHT) return FIGMA_PAGE_TELEMETRY;
        if (dir == TYVOR_SWIPE_LEFT)  return FIGMA_PAGE_MODELS;
        if (dir == TYVOR_SWIPE_UP)    return FIGMA_PAGE_QUICKSET_MENU;
        if (dir == TYVOR_SWIPE_DOWN)  return FIGMA_PAGE_QUICK_SETTINGS;
        break;

    case FIGMA_PAGE_MODELS:
        if (dir == TYVOR_SWIPE_LEFT)  return (os_viewed_model < os_model_count - 1) ? FIGMA_PAGE_MODELS : TYVOR_PAGE_NONE;
        if (dir == TYVOR_SWIPE_RIGHT) return (os_viewed_model > 0) ? FIGMA_PAGE_MODELS : FIGMA_PAGE_HOME;
        if (dir == TYVOR_SWIPE_DOWN)  return FIGMA_PAGE_HOME;
        break;

    case FIGMA_PAGE_TELEMETRY:
        if (dir == TYVOR_SWIPE_LEFT)  return FIGMA_PAGE_HOME;
        break;

    case FIGMA_PAGE_QUICKSET_MENU:
        if (dir == TYVOR_SWIPE_LEFT)  return FIGMA_PAGE_SETTINGS_MENU;
        if (dir == TYVOR_SWIPE_DOWN)  return FIGMA_PAGE_HOME;
        break;

    case FIGMA_PAGE_SETTINGS_MENU:
        if (dir == TYVOR_SWIPE_LEFT)  return FIGMA_PAGE_ABOUT;
        if (dir == TYVOR_SWIPE_RIGHT) return FIGMA_PAGE_QUICKSET_MENU;
        break;

    case FIGMA_PAGE_ABOUT:
        if (dir == TYVOR_SWIPE_RIGHT) return FIGMA_PAGE_SETTINGS_MENU;
        if (dir == TYVOR_SWIPE_DOWN)  return FIGMA_PAGE_HOME;
        break;

    case FIGMA_PAGE_QUICK_SETTINGS:
        if (dir == TYVOR_SWIPE_UP)    return FIGMA_PAGE_HOME;
        break;

    case FIGMA_PAGE_MODEL_LAYOUT:
        if (dir == TYVOR_SWIPE_LEFT || dir == TYVOR_SWIPE_RIGHT) {
            return FIGMA_PAGE_MODELS;
        }
        break;

    case FIGMA_PAGE_CH_VIEW:
    case FIGMA_PAGE_CHANNELS:
        if (dir == TYVOR_SWIPE_LEFT) {
            return (nav_return_page < FIGMA_PAGE_SLEEP_SAVER && nav_return_page != cur_page)
                   ? nav_return_page : FIGMA_PAGE_HOME;
        }
        break;

    case FIGMA_PAGE_FIND:
    case FIGMA_PAGE_BIND:
        if (dir == TYVOR_SWIPE_RIGHT || dir == TYVOR_SWIPE_LEFT || dir == TYVOR_SWIPE_DOWN) {
            return (nav_return_page < FIGMA_PAGE_SLEEP_SAVER && nav_return_page != cur_page)
                   ? nav_return_page : FIGMA_PAGE_QUICKSET_MENU;
        }
        break;

    default:
        break;
    }
    return TYVOR_PAGE_NONE;
}

/* ----------------------------------------------------------------------------
 * MODULE 2: SCREEN SWITCH CONTROLLER (Instant Page Switch — No Transition Anim)
 * -------------------------------------------------------------------------- */
static void f_page_anim_x_cb(void *var, int32_t v);
static void f_page_anim_y_cb(void *var, int32_t v);

static void tyvor_trans_hide_inactive_pages(unsigned keep_a, unsigned keep_b) {
    for (unsigned i = 0; i < FIGMA_PAGE_COUNT; ++i) {
        if (!page_containers[i]) continue;
        if (i == keep_a || i == keep_b) {
            lv_obj_remove_flag(page_containers[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_pos(page_containers[i], 0, 0);
        } else {
            lv_anim_delete(page_containers[i], f_page_anim_x_cb);
            lv_anim_delete(page_containers[i], f_page_anim_y_cb);
            lv_obj_add_flag(page_containers[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_pos(page_containers[i], 0, 0);
        }
    }
}

static lv_obj_t *w_mod_track = NULL;
static lv_obj_t *w_mod_tab_lbls[4];
static lv_obj_t *w_mod_cards[TYVOR_MAX_MODELS];
static void f_refresh_models_page_dir(int enter_x);
static void f_sync_models_page_fast(int animate);
static void f_on_model_rename_done(const char *new_name, void *ud);
static void f_ensure_page_built(unsigned page);
static void f_open_page_dir(unsigned page, int enter_x, int enter_y);

static void f_page_anim_x_cb(void *var, int32_t v) {
    lv_obj_set_x((lv_obj_t *)var, v);
}

static void f_page_anim_y_cb(void *var, int32_t v) {
    lv_obj_set_y((lv_obj_t *)var, v);
}

static void f_page_anim_ready_cb(lv_anim_t *a) {
    (void)a;
    tyvor_trans_hide_inactive_pages(figma_page, TYVOR_PAGE_NONE);
}

static void f_animate_page_slide_cb(lv_obj_t *cont, int is_x, int from_v, int to_v, uint32_t dur_ms, int attach_ready) {
    if (!cont) return;
    lv_anim_delete(cont, f_page_anim_x_cb);
    lv_anim_delete(cont, f_page_anim_y_cb);
    if (is_x) lv_obj_set_pos(cont, from_v, 0);
    else lv_obj_set_pos(cont, 0, from_v);

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, cont);
    lv_anim_set_exec_cb(&a, is_x ? f_page_anim_x_cb : f_page_anim_y_cb);
    lv_anim_set_values(&a, from_v, to_v);
    lv_anim_set_duration(&a, dur_ms);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    if (attach_ready) {
        lv_anim_set_ready_cb(&a, f_page_anim_ready_cb);
    }
    lv_anim_start(&a);
}

static void f_animate_page_slide(lv_obj_t *cont, int is_x, int from_v, int to_v, uint32_t dur_ms) {
    f_animate_page_slide_cb(cont, is_x, from_v, to_v, dur_ms, 1);
}

#define MOD_CARD_CENTER_X SX(57)
#define MOD_CARD_STRIDE   SX(220)

static inline int f_mod_track_target_x(int model_idx) {
    model_idx = f_clamp_model_idx(model_idx);
    return MOD_CARD_CENTER_X - model_idx * MOD_CARD_STRIDE;
}

static void f_mod_cull_cards(int track_x) {
    (void)track_x;
    for (int i = 0; i < os_model_count && i < TYVOR_MAX_MODELS; ++i) {
        if (w_mod_cards[i] && lv_obj_has_flag(w_mod_cards[i], LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_clear_flag(w_mod_cards[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
}
static void f_mod_track_anim_x_cb(void *var, int32_t v);

typedef struct {
    int active;
    int slot_a;
    int slot_b;
    int is_horiz;
    int start_d;
    int end_d;
    int last_d;
    uint64_t start_ms;
    uint32_t dur_ms;
} tyvor_snap_anim_t;

static tyvor_snap_anim_t g_snap_anim = {0};
static int g_trans_using_snap = 0;

static void tyvor_snap_anim_finish(void) {
    if (!g_snap_anim.active) return;
    g_snap_anim.active = 0;
    tyvor_trans_hide_inactive_pages(figma_page, TYVOR_PAGE_NONE);
}

static void tyvor_snap_anim_step(uint64_t now) {
    if (!g_snap_anim.active) return;
    uint64_t elapsed = (now >= g_snap_anim.start_ms) ? (now - g_snap_anim.start_ms) : 0;
    int d;
    int done = 0;
    if (elapsed >= g_snap_anim.dur_ms || g_snap_anim.dur_ms == 0) {
        d = g_snap_anim.end_d;
        done = 1;
    } else {
        /* iOS Quartic Deceleration: 1 - (1 - t)^4 (silky smartphone spring-like landing) */
        uint32_t t = (uint32_t)((elapsed * 1024u) / g_snap_anim.dur_ms);
        uint32_t inv = 1024u - t;
        uint32_t inv2 = (uint32_t)(((uint64_t)inv * inv) >> 10);
        uint32_t inv4 = (uint32_t)(((uint64_t)inv2 * inv2) >> 10);
        uint32_t ease = 1024u - inv4;
        d = g_snap_anim.start_d + (int)(((int64_t)(g_snap_anim.end_d - g_snap_anim.start_d) * (int64_t)ease) / 1024);
    }
    if (d != g_snap_anim.last_d || done) {
        g_snap_anim.last_d = d;
        amoled_submit_composite(g_snap_anim.slot_a, g_snap_anim.slot_b, g_snap_anim.is_horiz, d);
    }
    if (done) {
        tyvor_snap_anim_finish();
    }
}

static void tyvor_trans_drag_update(tyvor_gesture_axis_t axis, int delta_px) {
    if (figma_page >= FIGMA_PAGE_COUNT || figma_page == FIGMA_PAGE_SLEEP_SAVER) return;
    if (g_snap_anim.active) {
        tyvor_snap_anim_finish();
    }

    tyvor_swipe_dir_t new_dir = TYVOR_SWIPE_NONE;
    if (axis == TYVOR_AXIS_HORIZ) {
        new_dir = (delta_px >= 0) ? TYVOR_SWIPE_RIGHT : TYVOR_SWIPE_LEFT;
    } else {
        new_dir = (delta_px >= 0) ? TYVOR_SWIPE_DOWN : TYVOR_SWIPE_UP;
    }

    unsigned prev_to  = (g_trans.state == TYVOR_TRANS_DRAGGING) ? g_trans.to_page : TYVOR_PAGE_NONE;
    g_trans.state     = TYVOR_TRANS_DRAGGING;
    g_trans.axis      = axis;
    g_trans.dir       = new_dir;
    g_trans.from_page = figma_page;
    g_trans.to_page   = tyvor_nav_resolve_target(figma_page, new_dir);
    g_trans.offset_px = delta_px;

    if (prev_to != g_trans.to_page && prev_to < FIGMA_PAGE_COUNT &&
        prev_to != figma_page && page_containers[prev_to]) {
        lv_obj_add_flag(page_containers[prev_to], LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_pos(page_containers[prev_to], 0, 0);
    }

    if (figma_page == FIGMA_PAGE_MODELS && axis == TYVOR_AXIS_HORIZ &&
        !os_model_modal_open && w_mod_track &&
        !(os_viewed_model == 0 && delta_px > 0)) {
        int clamped = SX(delta_px);
        if (clamped > MOD_CARD_STRIDE) clamped = MOD_CARD_STRIDE;
        if (clamped < -MOD_CARD_STRIDE) clamped = -MOD_CARD_STRIDE;
        int target_x = f_mod_track_target_x(os_viewed_model) + clamped;
        int min_x = f_mod_track_target_x(os_model_count - 1);
        int max_x = f_mod_track_target_x(0);
        if (target_x < min_x) target_x = min_x;
        if (target_x > max_x) target_x = max_x;
        lv_anim_delete(w_mod_track, f_mod_track_anim_x_cb);
        if (target_x != (int)lv_obj_get_x(w_mod_track)) {
            lv_obj_set_x(w_mod_track, target_x);
        }
        return;
    }

    /* Oxbot-style 2-page 1:1 Push Transition:
     * FAST PATH: If BOTH pages have pre-transposed native PSRAM snapshots, composite directly on Core 1
     * via pure PSRAM->64KB DMA memcpy (0.0ms LVGL render -> LOCKED 60.0 FPS!).
     * FALLBACK: Standard LVGL 2-page push if either page snapshot isn't cached yet. */
    unsigned to = g_trans.to_page;
    g_trans_using_snap = 0;
    if (to == TYVOR_PAGE_NONE || to == figma_page) {
        /* iOS Rubber-Band Bounce at boundary pages (Telemetry, About, Quick Settings, etc.) */
        int slot_a = tyvor_page_to_snap_slot(figma_page);
        if (slot_a >= 0 && page_snap_valid[slot_a] && figma_page != FIGMA_PAGE_MODELS) {
            int is_h = (axis == TYVOR_AXIS_HORIZ);
            int d = is_h ? SX(delta_px) : SY(delta_px);
            int rb_d = (d * 28) / 100; /* Smooth 0.28x iOS resistance */
            if (rb_d > 52) rb_d = 52;
            if (rb_d < -52) rb_d = -52;
            g_trans_using_snap = 1;
            amoled_submit_composite(slot_a, -1, is_h, rb_d);
        }
        return;
    }
    if (to < FIGMA_PAGE_COUNT && to != figma_page) {
        int slot_a = tyvor_page_to_snap_slot(figma_page);
        int slot_b = tyvor_page_to_snap_slot(to);
        if (slot_a >= 0 && slot_b >= 0 && page_snap_valid[slot_a] && page_snap_valid[slot_b] &&
            !(to == FIGMA_PAGE_MODELS && os_viewed_model != os_active_model)) {
            int is_h = (axis == TYVOR_AXIS_HORIZ);
            int d = is_h ? SX(delta_px) : SY(delta_px);
            int lim = is_h ? UI_W : UI_H;
            if (d < -lim) d = -lim;
            if (d > lim) d = lim;
            g_trans_using_snap = 1;
            amoled_submit_composite(slot_a, slot_b, is_h, d);
            return;
        }
        f_ensure_page_built(to);
        if (to == FIGMA_PAGE_MODELS && figma_page != FIGMA_PAGE_MODELS &&
            os_viewed_model != os_active_model) {
            os_viewed_model = os_active_model;
            f_sync_models_page_fast(0);
        }
        if (page_containers[to]) {
            lv_anim_delete(page_containers[to], f_page_anim_x_cb);
            lv_anim_delete(page_containers[to], f_page_anim_y_cb);
            lv_obj_remove_flag(page_containers[to], LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(page_containers[to]);
            if (page_containers[figma_page]) {
                lv_anim_delete(page_containers[figma_page], f_page_anim_x_cb);
                lv_anim_delete(page_containers[figma_page], f_page_anim_y_cb);
            }
            if (axis == TYVOR_AXIS_HORIZ) {
                int d = SX(delta_px);
                if (d < -UI_W) d = -UI_W;
                if (d > UI_W) d = UI_W;
                int x = (new_dir == TYVOR_SWIPE_LEFT) ? (UI_W + d) : (-UI_W + d);
                if (page_containers[figma_page]) lv_obj_set_pos(page_containers[figma_page], d, 0);
                lv_obj_set_pos(page_containers[to], x, 0);
            } else {
                int d = SY(delta_px);
                if (d < -UI_H) d = -UI_H;
                if (d > UI_H) d = UI_H;
                int y = (new_dir == TYVOR_SWIPE_UP) ? (UI_H + d) : (-UI_H + d);
                if (page_containers[figma_page]) lv_obj_set_pos(page_containers[figma_page], 0, d);
                lv_obj_set_pos(page_containers[to], 0, y);
            }
        }
    }
}

static void f_mod_track_anim_x_cb(void *var, int32_t v) {
    lv_obj_set_x((lv_obj_t *)var, v);
}

static void f_animate_mod_track(int from_x, int to_x, uint32_t dur_ms) {
    if (!w_mod_track) return;
    lv_anim_delete(w_mod_track, f_mod_track_anim_x_cb);
    if (from_x == to_x || dur_ms == 0) {
        lv_obj_set_x(w_mod_track, to_x);
        return;
    }
    lv_obj_set_x(w_mod_track, from_x);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, w_mod_track);
    lv_anim_set_exec_cb(&a, f_mod_track_anim_x_cb);
    lv_anim_set_values(&a, from_x, to_x);
    lv_anim_set_duration(&a, dur_ms);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

static int touch_vel_x_x100 = 0; /* Smoothed X velocity in 0.01 px/ms */
static int touch_vel_y_x100 = 0; /* Smoothed Y velocity in 0.01 px/ms */
static uint64_t touch_vel_prev_ms = 0;

static void tyvor_trans_release(void) {
    if (g_trans.state != TYVOR_TRANS_DRAGGING) return;

    int off_px = g_trans.offset_px;
    int abs_off = abs(off_px);
    unsigned target = g_trans.to_page;
    int vel = (g_trans.axis == TYVOR_AXIS_HORIZ) ? touch_vel_x_x100 : touch_vel_y_x100;
    int fast_flick = ((off_px > 0 && vel >= 28) || (off_px < 0 && vel <= -28)) && (abs_off >= 14);

    g_trans.state     = TYVOR_TRANS_IDLE;
    g_trans.to_page   = TYVOR_PAGE_NONE;
    g_trans.offset_px = 0;

    int used_snap = g_trans_using_snap;
    g_trans_using_snap = 0;
    int commit_px = (figma_page == FIGMA_PAGE_MODELS && target == FIGMA_PAGE_MODELS) ? 20 : 32;
    if (used_snap && (target == TYVOR_PAGE_NONE || target == figma_page)) {
        /* iOS Rubber-Band Spring-Back to 0 */
        int slot_a = tyvor_page_to_snap_slot(figma_page);
        int is_x = (g_trans.axis == TYVOR_AXIS_HORIZ);
        int raw_d = is_x ? SX(off_px) : SY(off_px);
        int rb_d = (raw_d * 28) / 100;
        if (rb_d > 52) rb_d = 52;
        if (rb_d < -52) rb_d = -52;
        if (slot_a >= 0 && rb_d != 0) {
            g_snap_anim = (tyvor_snap_anim_t){1, slot_a, -1, is_x, rb_d, 0, rb_d, millis(), 165u};
        }
        return;
    }
    if (used_snap && target < FIGMA_PAGE_COUNT && target != figma_page) {
        int slot_a = tyvor_page_to_snap_slot(figma_page);
        int slot_b = tyvor_page_to_snap_slot(target);
        int is_x = (g_trans.axis == TYVOR_AXIS_HORIZ);
        int span = is_x ? UI_W : UI_H;
        int cur_d = is_x ? SX(off_px) : SY(off_px);
        if (cur_d < -span) cur_d = -span;
        if (cur_d > span) cur_d = span;
        int abs_v = abs(vel);
        if (abs_off >= commit_px || fast_flick) {
            int end_d = (g_trans.dir == TYVOR_SWIPE_LEFT || g_trans.dir == TYVOR_SWIPE_UP) ? -span : span;
            int rem = abs(end_d - cur_d);
            /* Velocity Inheritance: fast flick glides briskly, gentle release settles luxuriously */
            uint32_t dur = (uint32_t)((rem * 215) / span);
            if (abs_v > 25) {
                uint32_t boost = 100u + (uint32_t)((abs_v - 25) * 2);
                if (boost > 220u) boost = 220u;
                dur = (dur * 100u) / boost;
            }
            if (dur < 85u) dur = 85u;
            if (dur > 215u) dur = 215u;
            if (target != FIGMA_PAGE_SLEEP_SAVER) active_non_sleep_page = target;
            g_gesture.cooldown_until_ms = millis() + TYVOR_SWIPE_COOLDOWN_MS;
            figma_page = target;
            last_user_activity_ms = millis();
            sleep_active = 0;
            g_snap_anim = (tyvor_snap_anim_t){1, slot_a, slot_b, is_x, cur_d, end_d, cur_d, millis(), dur};
        } else {
            uint32_t dur = (uint32_t)((abs(cur_d) * 165) / span);
            if (dur < 80u) dur = 80u;
            if (dur > 165u) dur = 165u;
            g_snap_anim = (tyvor_snap_anim_t){1, slot_a, slot_b, is_x, cur_d, 0, cur_d, millis(), dur};
        }
        return;
    }
    if (target != TYVOR_PAGE_NONE && (abs_off >= commit_px || fast_flick)) {
        if (figma_page == FIGMA_PAGE_MODELS && target == FIGMA_PAGE_MODELS) {
            if (g_trans.dir == TYVOR_SWIPE_LEFT && os_viewed_model < os_model_count - 1) {
                os_viewed_model++;
            } else if (g_trans.dir == TYVOR_SWIPE_RIGHT && os_viewed_model > 0) {
                os_viewed_model--;
            }
            g_gesture.cooldown_until_ms = millis() + TYVOR_SWIPE_COOLDOWN_MS;
            f_sync_models_page_fast(1);
            return;
        }
        if (target == FIGMA_PAGE_MODELS && figma_page != FIGMA_PAGE_MODELS &&
            os_viewed_model != os_active_model) {
            os_viewed_model = os_active_model;
            f_ensure_page_built(FIGMA_PAGE_MODELS);
            f_sync_models_page_fast(0);
        }
        if (target != FIGMA_PAGE_SLEEP_SAVER) {
            active_non_sleep_page = target;
        }
        g_gesture.cooldown_until_ms = millis() + TYVOR_SWIPE_COOLDOWN_MS;
        unsigned from_pg = figma_page;
        ESP_LOGI("NAV", "PUSH SWITCH dir=%d from=%u -> to=%u",
                 (int)g_trans.dir, from_pg, target);
        f_ensure_page_built(target);
        if (page_containers[target]) {
            int is_x = (g_trans.axis == TYVOR_AXIS_HORIZ);
            int cur_to = is_x ? (int)lv_obj_get_x(page_containers[target])
                              : (int)lv_obj_get_y(page_containers[target]);
            int span = is_x ? UI_W : UI_H;
            int rem = abs(cur_to);
            uint32_t dur = (uint32_t)((rem * 185) / span);
            if (dur < 80u) dur = 80u;
            if (dur > 185u) dur = 185u;
            int out_dst = (g_trans.dir == TYVOR_SWIPE_LEFT || g_trans.dir == TYVOR_SWIPE_UP) ? -span : span;
            figma_page = target;
            if (target != FIGMA_PAGE_SLEEP_SAVER) {
                last_user_activity_ms = millis();
                sleep_active = 0;
            }
            lv_obj_remove_flag(page_containers[target], LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(page_containers[target]);
            if (from_pg < FIGMA_PAGE_COUNT && from_pg != target && page_containers[from_pg]) {
                int cur_from = is_x ? (int)lv_obj_get_x(page_containers[from_pg])
                                    : (int)lv_obj_get_y(page_containers[from_pg]);
                f_animate_page_slide_cb(page_containers[from_pg], is_x, cur_from, out_dst, dur, 0);
            }
            f_animate_page_slide_cb(page_containers[target], is_x, cur_to, 0, dur, 1);
        } else {
            f_open_page(target);
        }
    } else if (figma_page == FIGMA_PAGE_MODELS && w_mod_track) {
        int cur_x = (int)lv_obj_get_x(w_mod_track);
        int dst_x = f_mod_track_target_x(os_viewed_model);
        int rem = abs(dst_x - cur_x);
        uint32_t dur = (uint32_t)((rem * 165) / MOD_CARD_STRIDE);
        if (dur < 75u) dur = 75u;
        if (dur > 165u) dur = 165u;
        if (cur_x != dst_x) f_animate_mod_track(cur_x, dst_x, dur);
    } else if (target < FIGMA_PAGE_COUNT && target != figma_page && page_containers[target]) {
        /* Smooth Oxbot-style proportional spring-back of BOTH pages */
        int is_x = (g_trans.axis == TYVOR_AXIS_HORIZ);
        int span = is_x ? UI_W : UI_H;
        uint32_t dur = (uint32_t)((SX(abs_off) * 150) / span);
        if (dur < 75u) dur = 75u;
        if (dur > 145u) dur = 145u;
        int to_rest = (g_trans.dir == TYVOR_SWIPE_LEFT || g_trans.dir == TYVOR_SWIPE_UP) ? span : -span;
        int cur_to = is_x ? (int)lv_obj_get_x(page_containers[target])
                          : (int)lv_obj_get_y(page_containers[target]);
        if (page_containers[figma_page]) {
            int cur_from = is_x ? (int)lv_obj_get_x(page_containers[figma_page])
                                : (int)lv_obj_get_y(page_containers[figma_page]);
            f_animate_page_slide_cb(page_containers[figma_page], is_x, cur_from, 0, dur, 0);
        }
        f_animate_page_slide_cb(page_containers[target], is_x, cur_to, to_rest, dur, 1);
    }
}

static void tyvor_trans_step_anim(uint64_t now) {
    (void)now;
}

static lv_obj_t *w_qs_br_fill = NULL;
static lv_obj_t *w_qs_br_knob = NULL;
static lv_obj_t *w_qs_br_lbl = NULL;
static lv_obj_t *w_qs_vol_fill = NULL;
static lv_obj_t *w_qs_vol_knob = NULL;
static lv_obj_t *w_qs_vol_lbl = NULL;
static lv_obj_t *w_brightness_dim_overlay = NULL;
static int qs_slider_drag = 0; /* 0=none, 1=brightness, 2=volume */

static int amoled_count_te_edges(int ms) {
    int prev = gpio_get_level(AMOLED_TE_GPIO);
    int edges = 0;
    uint64_t end = millis() + (uint64_t)ms;
    while (millis() < end) {
        int cur = gpio_get_level(AMOLED_TE_GPIO);
        if (cur != prev) { edges++; prev = cur; }
        esp_rom_delay_us(200);
    }
    return edges;
}

static void f_apply_screen_brightness(int pct) {
    if (pct < 10) pct = 10;
    if (pct > 100) pct = 100;
    /* Cap peak AMOLED brightness to 0xB0 (~70%) to prevent 3.3V brownout on bright white UI */
    uint8_t hw_br = (uint8_t)(40 + ((pct - 10) * 136) / 90);
    co5300_set_brightness(hw_br);
    ESP_LOGI(TAG, "AMOLED brightness pct=%d -> hw_0x51=0x%02X", pct, hw_br);
    if (w_brightness_dim_overlay) {
        lv_obj_add_flag(w_brightness_dim_overlay, LV_OBJ_FLAG_HIDDEN);
    }
}

static void f_qs_apply_slider(int which, int touch_x) {
    int pct = ((touch_x - 30) * 100) / 260;
    if (which == 1) {
        if (pct < 10) pct = 10;
        if (pct > 100) pct = 100;
        if (pct != os_brightness_pct) {
            os_brightness_pct = pct;
            f_apply_screen_brightness(pct);
            int w = (260 * pct) / 100;
            if (w < 8) w = 8;
            if (w_qs_br_fill) lv_obj_set_width(w_qs_br_fill, SX(w));
            if (w_qs_br_knob) lv_obj_set_x(w_qs_br_knob, SX(14 + w - 9));
            if (w_qs_br_lbl) {
                char buf[12];
                snprintf(buf, sizeof(buf), "%d%%", pct);
                lv_label_set_text(w_qs_br_lbl, buf);
            }
        }
    } else if (which == 2) {
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        if (pct != os_volume_pct) {
            os_volume_pct = pct;
            int w = (260 * pct) / 100;
            if (w < 6) w = 6;
            if (w_qs_vol_fill) lv_obj_set_width(w_qs_vol_fill, SX(w));
            if (w_qs_vol_knob) lv_obj_set_x(w_qs_vol_knob, SX(14 + w - 9));
            if (w_qs_vol_lbl) {
                char buf[12];
                snprintf(buf, sizeof(buf), "%d%%", pct);
                lv_label_set_text(w_qs_vol_lbl, buf);
            }
        }
    }
}

/* ----------------------------------------------------------------------------
 * MODULE 3: GESTURE RECOGNITION (Section 5 — Single-Axis Lock, Tap vs Swipe)
 * -------------------------------------------------------------------------- */
static int touch_release_misses = 0;
static uint64_t touch_post_swipe_ignore_until_ms = 0;
static int touch_max_move = 0;
static int touch_started_in_motion = 0;

static void lvgl_touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data) {
    (void)indev;
    int x, y;
    uint64_t now = millis();

    if (now < touch_post_swipe_ignore_until_ms) {
        data->point.x = -10;
        data->point.y = -10;
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }

    if (amoled_touch_sample(&x, &y)) {
        touch_release_misses = 0;
        last_user_activity_ms = now;
        if (sleep_active) {
            sleep_active = 0;
            touch_suppress_click_until_ms = now + 260;
            f_open_page(active_non_sleep_page);
        }

        if (!touch_down) {
            touch_down = 1;
            touch_is_swiping = 0;
            touch_drag_frames = 0;
            touch_max_move = 0;
            touch_started_in_motion = (g_snap_anim.active || g_trans.state != TYVOR_TRANS_IDLE ||
                                       now < touch_suppress_click_until_ms) ? 1 : 0;
            if (g_snap_anim.active) {
                /* Interruptible iOS glide: touching mid-animation settles immediately for 0ms chained swipes */
                tyvor_snap_anim_finish();
            }
            qs_slider_drag = 0;
            touch_start_x = x;
            touch_start_y = y;
            touch_last_x = x;
            touch_last_y = y;
            touch_vel_x_x100 = 0;
            touch_vel_y_x100 = 0;
            touch_vel_prev_ms = now;
            touch_best_x = x;
            touch_best_y = y;
            touch_best_z = touch_last_z;
            g_gesture.locked_axis = TYVOR_AXIS_NONE;
            g_gesture.active_dir  = TYVOR_SWIPE_NONE;
            if (figma_page == FIGMA_PAGE_QUICK_SETTINGS && !os_touch_locked && x >= 16 && x <= 304) {
                if (y >= 40 && y <= 126) {
                    qs_slider_drag = 1;
                    f_qs_apply_slider(1, x);
                } else if (y >= 132 && y <= 218) {
                    qs_slider_drag = 2;
                    f_qs_apply_slider(2, x);
                }
            }
        } else {
            int dt_v = (int)(now - touch_vel_prev_ms);
            if (dt_v >= 4) {
                int vx_now = ((x - touch_last_x) * 100) / dt_v;
                int vy_now = ((y - touch_last_y) * 100) / dt_v;
                touch_vel_x_x100 = (touch_vel_x_x100 + vx_now * 2) / 3;
                touch_vel_y_x100 = (touch_vel_y_x100 + vy_now * 2) / 3;
                touch_vel_prev_ms = now;
            }
            touch_last_x = x;
            touch_last_y = y;
            if (touch_last_z >= touch_best_z) {
                touch_best_x = x;
                touch_best_y = y;
                touch_best_z = touch_last_z;
            }
            if (qs_slider_drag != 0) {
                f_qs_apply_slider(qs_slider_drag, x);
                touch_suppress_click_until_ms = now + 220;
                data->point.x = touch_last_x;
                data->point.y = touch_last_y;
                data->state = LV_INDEV_STATE_RELEASED;
                return;
            }
            int dx = touch_last_x - touch_start_x;
            int dy = touch_last_y - touch_start_y;
            int adx = abs(dx);
            int ady = abs(dy);
            int cur_move = (adx > ady) ? adx : ady;
            if (cur_move > touch_max_move) touch_max_move = cur_move;
            if (touch_max_move > 10) {
                /* Any drag > 10px cancels accidental taps on cards/buttons */
                touch_suppress_click_until_ms = now + 260;
            }

            /* Only start swipe recognition if no transition animation is active and cooldown elapsed */
            int can_swipe = (g_trans.state == TYVOR_TRANS_IDLE || g_trans.state == TYVOR_TRANS_DRAGGING) &&
                            (now >= g_gesture.cooldown_until_ms) &&
                            !os_touch_locked &&
                            !os_model_modal_open;

            int lock_px = (figma_page == FIGMA_PAGE_MODELS) ? 6 : TYVOR_GESTURE_LOCK_PX;
            if (figma_page != FIGMA_PAGE_HOME && figma_page != FIGMA_PAGE_SLEEP_SAVER &&
                touch_start_x <= 68 && touch_start_y <= 46) {
                lock_px = 36; /* Prevent corner finger-roll from hijacking Back (<) tap */
            }

            if (can_swipe && (touch_is_swiping || adx >= lock_px || ady >= lock_px)) {
                touch_drag_frames++;
                int min_frames = 1;
                if (touch_drag_frames >= min_frames) {
                    /* Lock strictly to ONE axis (Horiz OR Vert) for the entire gesture */
                    if (g_gesture.locked_axis == TYVOR_AXIS_NONE) {
                        if (adx >= ady) {
                            g_gesture.locked_axis = TYVOR_AXIS_HORIZ;
                        } else {
                            g_gesture.locked_axis = TYVOR_AXIS_VERT;
                        }
                    }
                    if ((figma_page == FIGMA_PAGE_TELEMETRY ||
                         figma_page == FIGMA_PAGE_SETTINGS_MENU) &&
                        g_gesture.locked_axis == TYVOR_AXIS_VERT) {
                        /* Allow native LVGL vertical scrolling inside Telemetry & Settings viewports */
                        touch_is_swiping = 0;
                    } else {
                        touch_is_swiping = 1;
                        touch_suppress_click_until_ms = now + 220;

                        if (g_gesture.locked_axis == TYVOR_AXIS_HORIZ) {
                            int eff_dx = (dx > lock_px) ? (dx - lock_px) : ((dx < -lock_px) ? (dx + lock_px) : 0);
                            tyvor_trans_drag_update(TYVOR_AXIS_HORIZ, eff_dx);
                        } else {
                            int eff_dy = (dy > lock_px) ? (dy - lock_px) : ((dy < -lock_px) ? (dy + lock_px) : 0);
                            tyvor_trans_drag_update(TYVOR_AXIS_VERT, eff_dy);
                        }
                    }
                }
            }
        }

        int is_ver_scroll = ((figma_page == FIGMA_PAGE_TELEMETRY ||
                              figma_page == FIGMA_PAGE_SETTINGS_MENU) &&
                             g_gesture.locked_axis == TYVOR_AXIS_VERT);
        if (touch_is_swiping || (touch_max_move > 10 && !is_ver_scroll) || touch_started_in_motion) {
            /* Move LVGL pointer off-screen before RELEASED so LVGL cancels any pressed widget */
            data->point.x = -10;
            data->point.y = -10;
            data->state = LV_INDEV_STATE_RELEASED;
        } else {
            data->point.x = SX(touch_last_x);
            data->point.y = SY(touch_last_y);
            data->state = LV_INDEV_STATE_PRESSED;
        }
    } else {
        if (touch_down) {
            if (++touch_release_misses < 1) {
                /* Capacitive CST9217 IRQ-latched: zero artificial release delay for instant Oxbot glide */
                return;
            }
            touch_release_misses = 0;
            touch_down = 0;
            last_user_activity_ms = now;
            ESP_LOGI("TOUCH", "UP page=%u start=(%d,%d) best=(%d,%d) last=(%d,%d) z=%d swipe=%d maxm=%d",
                     figma_page, touch_start_x, touch_start_y, touch_best_x, touch_best_y,
                     touch_last_x, touch_last_y, touch_best_z, touch_is_swiping, touch_max_move);
            if (qs_slider_drag != 0) {
                qs_slider_drag = 0;
                touch_suppress_click_until_ms = now + 260;
                os_config_save();
            } else if (touch_is_swiping) {
                touch_suppress_click_until_ms = now + 240;
                touch_post_swipe_ignore_until_ms = now + 40;
                tyvor_trans_release();
            } else if (!touch_started_in_motion &&
                       touch_max_move <= 10 &&
                       now >= touch_suppress_click_until_ms) {
                /* Highest-priority global QWERTY Keyboard, USB Mode modal & SIM pill */
                if (tyvor_keyboard_is_open()) {
                    touch_suppress_click_until_ms = now + 200;
                    tyvor_keyboard_handle_tap(touch_best_x, touch_best_y);
                } else if (w_usb_modal_overlay != NULL) {
                    int tx = touch_best_x;
                    int ty = touch_best_y;
                    touch_suppress_click_until_ms = now + 260;
                    if (tx >= 24 && tx <= 296 && ty >= 86 && ty <= 144) {
                        f_usb_select_mode(TYVOR_USB_MODE_SIM);
                    } else if (tx >= 24 && tx <= 296 && ty >= 145 && ty <= 204) {
                        f_usb_select_mode(TYVOR_USB_MODE_CHARGE);
                    } else if (ty < 28 || ty > 212 || tx < 22 || tx > 298) {
                        f_usb_modal_close();
                    }
                } else if (w_usb_sim_pill != NULL &&
                           touch_best_x >= 120 && touch_best_x <= 200 &&
                           touch_best_y <= 26) {
                    touch_suppress_click_until_ms = now + 260;
                    f_usb_modal_open();
                } else if (figma_page == FIGMA_PAGE_MODELS) {
                    int tx = touch_best_x;
                    int ty = touch_best_y;
                    ESP_LOGI("MODEL_TOUCH", "tap best=(%d,%d) z=%d modal=%d",
                             tx, ty, touch_best_z, os_model_modal_open);
                    if (os_model_modal_open) {
                        if (ty >= 176 && ty <= 239) {
                            if (tx >= 20 && tx < 156) {
                                touch_suppress_click_until_ms = now + 260;
                                f_close_model_confirm_modal();
                            } else if (tx >= 156 && tx <= 300) {
                                touch_suppress_click_until_ms = now + 260;
                                f_confirm_switch_model();
                            }
                        } else if (ty >= 146 && ty < 176) {
                            for (int i = 0; i < 4; ++i) {
                                int px0 = 48 + i * 58;
                                if (tx >= px0 - 3 && tx <= px0 + 55) {
                                    touch_suppress_click_until_ms = now + 260;
                                    f_sync_model_confirm_modal(i);
                                    break;
                                }
                            }
                        } else if (tx < 20 || tx > 300 || ty < 14) {
                            touch_suppress_click_until_ms = now + 260;
                            f_close_model_confirm_modal();
                        }
                    } else {
                        if (ty <= 30 && tx >= 170 && tx < 208) {
                            /* (+) Duplicate / Add new model on LittleFS (up to 16) */
                            touch_suppress_click_until_ms = now + 260;
                            int nidx = tyvor_model_duplicate(os_viewed_model);
                            if (nidx >= 0) {
                                os_viewed_model = nidx;
                                f_invalidate_page(FIGMA_PAGE_MODELS);
                                f_open_page(FIGMA_PAGE_MODELS);
                            }
                        } else if (ty <= 30 && tx >= 208 && tx < 260) {
                            /* (REN) Open QWERTY keyboard to rename current model */
                            touch_suppress_click_until_ms = now + 260;
                            tyvor_keyboard_open(os_lang_vi ? "Doi ten Mau" : "Rename Model",
                                                k_os_models[f_clamp_model_idx(os_viewed_model)].tab_name,
                                                10, f_on_model_rename_done, NULL);
                        } else if (ty <= 30 && tx >= 260) {
                            /* (DEL) Delete current model (or reset if only 1 left) */
                            touch_suppress_click_until_ms = now + 260;
                            if (os_model_count > 1) {
                                (void)tyvor_model_delete(os_viewed_model);
                                f_invalidate_page(FIGMA_PAGE_MODELS);
                                f_open_page(FIGMA_PAGE_MODELS);
                            }
                        } else if (ty >= 178 && ty <= 239) {
                            touch_suppress_click_until_ms = now + 260;
                            if (tx < 160) {
                                os_edit_slot_idx = -1;
                                active_non_sleep_page = FIGMA_PAGE_MODEL_EDIT;
                                f_invalidate_page(FIGMA_PAGE_MODEL_EDIT);
                                f_open_page(FIGMA_PAGE_MODEL_EDIT);
                            } else {
                                f_init_model_setup_state();
                                active_non_sleep_page = FIGMA_PAGE_MODEL_LAYOUT;
                                f_invalidate_page(FIGMA_PAGE_MODEL_LAYOUT);
                                f_open_page(FIGMA_PAGE_MODEL_LAYOUT);
                            }
                        } else if (ty >= 30 && ty <= 50) {
                            int win_s = f_mod_tab_win_start();
                            int shown = (os_model_count < 4) ? os_model_count : 4;
                            for (int i = 0; i < shown; ++i) {
                                int tx0 = 14 + i * 74;
                                if (tx >= tx0 && tx <= tx0 + 70) {
                                    int target_m = win_s + i;
                                    touch_suppress_click_until_ms = now + 260;
                                    if (target_m != os_viewed_model && target_m < os_model_count) {
                                        int dir_x = (target_m > os_viewed_model) ? 150 : -150;
                                        os_viewed_model = target_m;
                                        f_refresh_models_page_dir(dir_x);
                                    }
                                    break;
                                }
                            }
                        } else if (tx >= 44 && tx <= 254 && ty >= 52 && ty < 178) {
                            touch_suppress_click_until_ms = now + 260;
                            f_open_model_confirm_modal(os_viewed_model);
                        } else if (tx > 254 && ty >= 52 && ty < 178) {
                            touch_suppress_click_until_ms = now + 260;
                            os_viewed_model = (os_viewed_model + 1) % os_model_count;
                            f_refresh_models_page_dir(150);
                        }
                    }
                } else if (figma_page == FIGMA_PAGE_HOME && !sleep_active) {
                    int tx = touch_best_x;
                    int ty = touch_best_y;
                    int actions_vis = (w_home_find_zone && !lv_obj_has_flag(w_home_find_zone, LV_OBJ_FLAG_HIDDEN));
                    if (actions_vis && ty >= 38 && ty <= 136) {
                        if (tx >= 14 && tx <= 92) {
                            touch_suppress_click_until_ms = now + 260;
                            nav_return_page = FIGMA_PAGE_HOME;
                            active_non_sleep_page = FIGMA_PAGE_FIND;
                            f_open_page(FIGMA_PAGE_FIND);
                        } else if (tx >= 228 && tx <= 306) {
                            touch_suppress_click_until_ms = now + 260;
                            nav_return_page = FIGMA_PAGE_HOME;
                            active_non_sleep_page = FIGMA_PAGE_BIND;
                            f_open_page(FIGMA_PAGE_BIND);
                        }
                    }
                } else if ((figma_page == FIGMA_PAGE_QUICKSET_MENU ||
                            figma_page == FIGMA_PAGE_SETTINGS_MENU ||
                            figma_page == FIGMA_PAGE_ABOUT) &&
                           touch_best_y <= 32 && touch_best_x >= 10 && touch_best_x <= 310) {
                    static const unsigned tab_p[3] = {
                        FIGMA_PAGE_QUICKSET_MENU, FIGMA_PAGE_SETTINGS_MENU, FIGMA_PAGE_ABOUT
                    };
                    int cur = (figma_page == FIGMA_PAGE_QUICKSET_MENU) ? 0
                              : ((figma_page == FIGMA_PAGE_SETTINGS_MENU) ? 1 : 2);
                    int target_idx = cur;
                    if (touch_best_x < 108 && cur > 0) target_idx = cur - 1;
                    else if (touch_best_x > 212 && cur < 2) target_idx = cur + 1;
                    if (target_idx != cur) {
                        touch_suppress_click_until_ms = now + 260;
                        active_non_sleep_page = tab_p[target_idx];
                        f_open_page(tab_p[target_idx]);
                    }
                } else if (figma_page != FIGMA_PAGE_HOME && figma_page != FIGMA_PAGE_SLEEP_SAVER) {
                    int tx = touch_best_x;
                    int ty = touch_best_y;
                    int has_top_left_back = (figma_page != FIGMA_PAGE_QUICKSET_MENU &&
                                             figma_page != FIGMA_PAGE_SETTINGS_MENU &&
                                             figma_page != FIGMA_PAGE_ABOUT &&
                                             figma_page != FIGMA_PAGE_TELEMETRY &&
                                             figma_page != FIGMA_PAGE_FIND &&
                                             figma_page != FIGMA_PAGE_BIND &&
                                             figma_page != FIGMA_PAGE_MODELS);
                    int max_bx = 68;
                    int max_by = 46;
                    if (has_top_left_back &&
                        ((touch_start_x <= max_bx && touch_start_y <= max_by) ||
                         (tx <= max_bx && ty <= max_by) ||
                         (touch_last_x <= max_bx && touch_last_y <= max_by))) {
                        ESP_LOGI("TOUCH", "TOP-LEFT BACK BUTTON (<) TAPPED on page=%u", figma_page);
                        touch_suppress_click_until_ms = now + 260;
                        if (figma_page == FIGMA_PAGE_CHANNELS && os_ch_edit_idx >= 0) {
                            os_ch_edit_idx = -1;
                            f_invalidate_page(FIGMA_PAGE_CHANNELS);
                            f_open_page(FIGMA_PAGE_CHANNELS);
                        } else {
                            f_navigate_back();
                        }
                    } else if (figma_page == FIGMA_PAGE_CHANNELS) {
                        touch_suppress_click_until_ms = now + 220;
                        f_channels_handle_tap(tx, ty);
                    } else if (figma_page == FIGMA_PAGE_LANGUAGE) {
                        if (ty >= 50 && ty <= 126 && tx >= 14 && tx <= 306) {
                            touch_suppress_click_until_ms = now + 260;
                            f_language_select(0);
                        } else if (ty >= 132 && ty <= 208 && tx >= 14 && tx <= 306) {
                            touch_suppress_click_until_ms = now + 260;
                            f_language_select(1);
                        }
                    } else if (figma_page == FIGMA_PAGE_THR_LOCK) {
                        if (ty >= 170 && ty <= 228 && tx >= 14 && tx <= 306) {
                            touch_suppress_click_until_ms = now + 260;
                            f_thr_lock_toggle();
                        }
                    } else if (figma_page == FIGMA_PAGE_RESET) {
                        touch_suppress_click_until_ms = now + 260;
                        f_reset_handle_tap(tx, ty);
                    } else if ((figma_page == FIGMA_PAGE_QUICKSET_MENU ||
                                figma_page == FIGMA_PAGE_SETTINGS_MENU ||
                                figma_page == FIGMA_PAGE_ABOUT) &&
                               ty <= 32 && tx >= 10 && tx <= 310) {
                        static const unsigned tab_p[3] = {
                            FIGMA_PAGE_QUICKSET_MENU, FIGMA_PAGE_SETTINGS_MENU, FIGMA_PAGE_ABOUT
                        };
                        int cur = (figma_page == FIGMA_PAGE_QUICKSET_MENU) ? 0
                                  : ((figma_page == FIGMA_PAGE_SETTINGS_MENU) ? 1 : 2);
                        int target_idx = cur;
                        if (tx < 108 && cur > 0) target_idx = cur - 1;
                        else if (tx > 212 && cur < 2) target_idx = cur + 1;
                        if (target_idx != cur) {
                            touch_suppress_click_until_ms = now + 260;
                            active_non_sleep_page = tab_p[target_idx];
                            f_open_page(tab_p[target_idx]);
                        }
                    } else if (figma_page == FIGMA_PAGE_QUICKSET_MENU && ty >= 34 && ty <= 228) {
                        int col = (tx >= 160) ? 1 : 0;
                        int row = (ty - 34) / 64;
                        if (row >= 0 && row < 3) {
                            touch_suppress_click_until_ms = now + 260;
                            f_quickset_handle_card(row * 2 + col);
                        }
                    } else if (figma_page == FIGMA_PAGE_SETTINGS_MENU && ty >= 34 && ty <= 238) {
                        int sc_y = w_settings_vp ? (((int)lv_obj_get_scroll_y(w_settings_vp) * 240) / UI_H) : 0;
                        int sy = (ty - 32) + sc_y;
                        if (sy >= 4 && sy < 198) {
                            int col = (tx >= 160) ? 1 : 0;
                            int row = (sy - 4) / 66;
                            if (row >= 0 && row < 3) {
                                touch_suppress_click_until_ms = now + 260;
                                f_settings_handle_card(row * 2 + col);
                            }
                        } else if (sy >= 200 && sy <= 268) {
                            touch_suppress_click_until_ms = now + 260;
                            os_reset_scope = 1;
                            active_non_sleep_page = FIGMA_PAGE_RESET;
                            f_invalidate_page(FIGMA_PAGE_RESET);
                            f_open_page(FIGMA_PAGE_RESET);
                        }
                    } else if (figma_page == FIGMA_PAGE_STICK_CAL) {
                        if (ty >= 190 && ty <= 236) {
                            touch_suppress_click_until_ms = now + 260;
                            if (tx < 160) f_stick_cal_toggle();
                            else f_stick_cal_reset();
                        }
                    } else if (figma_page == FIGMA_PAGE_SCR_SAVER) {
                        if (ty >= 44 && ty <= 102 && tx >= 14 && tx <= 306) {
                            int idx = (tx - 16) / 58;
                            if (idx >= 0 && idx < 5) {
                                touch_suppress_click_until_ms = now + 260;
                                f_scr_saver_select(idx);
                            }
                        } else if (ty >= 170 && ty <= 228) {
                            touch_suppress_click_until_ms = now + 260;
                            f_scr_saver_select(5);
                        }
                    } else if (figma_page == FIGMA_PAGE_QUICK_SETTINGS) {
                        touch_suppress_click_until_ms = now + 260;
                        if (tx >= 256 && ty <= 58) {
                            f_navigate_back();
                        } else if (tx >= 200 && tx < 256 && ty >= 26 && ty <= 58) {
                            f_usb_modal_open();
                        } else if (ty >= 56 && ty <= 98 && tx >= 20 && tx <= 300) {
                            int pct = ((tx - 32) * 100) / 256;
                            if (pct < 10) pct = 10;
                            if (pct > 100) pct = 100;
                            os_brightness_pct = ((pct + 2) / 5) * 5;
                            os_config_save();
                            f_invalidate_page(FIGMA_PAGE_QUICK_SETTINGS);
                            f_open_page(FIGMA_PAGE_QUICK_SETTINGS);
                        } else if (ty >= 100 && ty <= 142 && tx >= 20 && tx <= 300) {
                            int pct = ((tx - 32) * 100) / 256;
                            if (pct < 0) pct = 0;
                            if (pct > 100) pct = 100;
                            os_volume_pct = ((pct + 2) / 5) * 5;
                            os_config_save();
                            f_invalidate_page(FIGMA_PAGE_QUICK_SETTINGS);
                            f_open_page(FIGMA_PAGE_QUICK_SETTINGS);
                        } else if (ty >= 144 && ty <= 194) {
                            if (tx < 160) os_bt_enabled = !os_bt_enabled;
                            else os_touch_locked = !os_touch_locked;
                            os_config_save();
                            f_invalidate_page(FIGMA_PAGE_QUICK_SETTINGS);
                            f_open_page(FIGMA_PAGE_QUICK_SETTINGS);
                        } else if (ty >= 196 && ty <= 232) {
                            active_non_sleep_page = FIGMA_PAGE_SETTINGS_MENU;
                            f_open_page(FIGMA_PAGE_SETTINGS_MENU);
                        }
                    } else if (figma_page == FIGMA_PAGE_TX_POWER && ty >= 36 && ty <= 232) {
                        int row = (ty - 36) / 39;
                        if (row >= 0 && row < 5) {
                            touch_suppress_click_until_ms = now + 260;
                            f_tx_power_select(row);
                        }
                    } else if (figma_page == FIGMA_PAGE_ELRS_SET && ty >= 46 && ty <= 220) {
                        int row = (ty - 46) / 56;
                        if (row >= 0 && row < 3) {
                            touch_suppress_click_until_ms = now + 260;
                            f_elrs_handle_row(row);
                        }
                    } else if (figma_page == FIGMA_PAGE_RF_OUTPUT && ty >= 46 && ty <= 220) {
                        int row = (ty - 46) / 56;
                        if (row >= 0 && row < 3) {
                            touch_suppress_click_until_ms = now + 260;
                            f_rf_output_handle_row(row);
                        }
                    } else if (figma_page == FIGMA_PAGE_FIND && tx >= 186 && ty >= 168 && ty <= 226) {
                        touch_suppress_click_until_ms = now + 260;
                        f_find_toggle();
                    } else if (figma_page == FIGMA_PAGE_BIND &&
                               ((tx >= 180 && ty >= 156 && ty <= 228) ||
                                (tx >= 36 && tx <= 156 && ty >= 56 && ty <= 168))) {
                        touch_suppress_click_until_ms = now + 260;
                        f_bind_toggle();
                    }
                }
            }
            touch_is_swiping = 0;
            touch_drag_frames = 0;
            g_gesture.locked_axis = TYVOR_AXIS_NONE;
            g_gesture.active_dir  = TYVOR_SWIPE_NONE;
        }
        data->point.x = touch_last_x;
        data->point.y = touch_last_y;
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

/* ============================================================================
 * INTER-MCU UART1 BRIDGE (GPIO17 / GPIO18 <-> STM32 PA2 / PA3)
 * ========================================================================== */
static int receive_ui(void *ctx, const uint8_t *b, size_t n, uint64_t now) {
    return tyvor_ui_endpoint_feed(ctx, b, n, now);
}

static bool init_uart(void) {
    uart_config_t conf = {
        .baud_rate = 460800,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_param_config(BRIDGE_UART, &conf));
#if TYVOR_V2_HARDWARE
    ESP_ERROR_CHECK(uart_set_pin(BRIDGE_UART, TYVOR_HMI_UART_TX_GPIO, TYVOR_HMI_UART_RX_GPIO, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_driver_install(BRIDGE_UART, 2048, 2048, 16, &uart_events, 0));
    gpio_set_pull_mode(TYVOR_HMI_UART_RX_GPIO, GPIO_PULLUP_ONLY);
#else
    ESP_ERROR_CHECK(uart_set_pin(BRIDGE_UART, 17, 18, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_driver_install(BRIDGE_UART, 2048, 2048, 16, &uart_events, 0));
    gpio_set_pull_mode(18, GPIO_PULLUP_ONLY);
    gpio_set_pull_mode(17, GPIO_PULLUP_ONLY);
#endif
    return true;
}

static int tx_start(void *ctx, const uint8_t *bytes, uint16_t n) {
    (void)ctx;
    if (!uart_ready || !bytes || !n) return -1;
    int written = uart_write_bytes(BRIDGE_UART, (const char *)bytes, (size_t)n);
    return (written >= 0) ? 0 : -1;
}

static int tx_state(void *ctx) {
    (void)ctx;
    return 1; /* Transferred to ESP-IDF interrupt-driven UART TX ring buffer */
}

static void tx_abort(void *ctx) {
    (void)ctx;
}

static int write_uart(void *ctx, const uint8_t *bytes, uint16_t n) {
    (void)ctx;
    if (!uart_ready) return -1;
    return tyvor_async_tx_write(&tx_queue, bytes, n, millis());
}

static uint64_t fresh_boot_id(void) {
    uint64_t id = 0;
    bootloader_random_enable();
    for (unsigned i = 0; i < 4 && !id; ++i) esp_fill_random(&id, sizeof(id));
    bootloader_random_disable();
    if (!id) id = UINT64_C(0x5459564F52533355);
    return id;
}

static void service_uart_bridge(void) {
    if (!uart_ready) return;
    uint64_t now = millis();
    tyvor_async_tx_poll(&tx_queue, now);
    if (tx_queue.busy) tyvor_async_tx_poll(&tx_queue, now);

    if (uxQueueMessagesWaiting(uart_events) >= 16) {
        tyvor_bench_transport_error(&uart_transport, &ui_endpoint.link, 1);
        (void)uart_flush_input(BRIDGE_UART);
        xQueueReset(uart_events);
    }
    uart_event_t event;
    for (unsigned i = 0; i < 16 && xQueueReceive(uart_events, &event, 0) == pdTRUE; ++i) {
        bool overflow = event.type == UART_FIFO_OVF || event.type == UART_BUFFER_FULL;
        if (overflow || event.type == UART_FRAME_ERR || event.type == UART_PARITY_ERR || event.type == UART_BREAK) {
            tyvor_bench_transport_error(&uart_transport, &ui_endpoint.link, overflow);
            (void)uart_flush_input(BRIDGE_UART);
            xQueueReset(uart_events);
            break;
        }
    }
    for (unsigned chunk = 0; chunk < 8; ++chunk) {
        uint8_t bytes[64];
        int n = uart_read_bytes(BRIDGE_UART, bytes, sizeof(bytes), 0);
        if (n < 0) {
            tyvor_bench_transport_error(&uart_transport, &ui_endpoint.link, 0);
            break;
        }
        if (!n) break;
        (void)tyvor_bench_transport_receive(&uart_transport, bytes, (size_t)n, millis(), receive_ui, &ui_endpoint);
    }
    now = millis();
    tyvor_ui_endpoint_poll(&ui_endpoint, now);
    tyvor_async_tx_poll(&tx_queue, now);
    if (tx_queue.busy) tyvor_async_tx_poll(&tx_queue, now);
}

/* ============================================================================
 * OFFICIAL TYVOR BOOT SPLASH (220x153 RGB565 WITH PREDATORY EYE BLINK)
 * ========================================================================== */
typedef struct {
    uint16_t rgb[TYVOR_BOOT_LOGO_W * TYVOR_BOOT_LOGO_H];
    uint8_t  alpha[TYVOR_BOOT_LOGO_W * TYVOR_BOOT_LOGO_H];
} splash_rgb565a8_t;

static splash_rgb565a8_t splash_live_img;
#define splash_live_buf (splash_live_img.rgb)

static const lv_image_dsc_t tyvor_boot_logo_dsc = {
    .header = {
        .magic = LV_IMAGE_HEADER_MAGIC,
        .cf = LV_COLOR_FORMAT_RGB565A8,
        .flags = 0,
        .w = TYVOR_BOOT_LOGO_W,
        .h = TYVOR_BOOT_LOGO_H,
        .stride = TYVOR_BOOT_LOGO_W * 2,
        .reserved_2 = 0,
    },
    .data_size = sizeof(splash_live_img),
    .data = (const uint8_t *)&splash_live_img,
};

static uint16_t eye_sock_idx[1536];
static size_t   eye_sock_cnt = 0;

/* Prepare clean symmetrical owl base logo:
 * 1) Mirror the clean RIGHT eye (x=126..164, y=35..63) onto LEFT eye (mx=219-x),
 *    completely erasing the baked static white circle ("trong trang") inside the left eye!
 * 2) Collect all full-socket eye pixels into eye_sock_idx[] for 100% full-eye blinking & moods. */
static void init_clean_owl_base(void) {
    memcpy(splash_live_buf, tyvor_boot_logo_base, sizeof(splash_live_buf));
    for (int y = 135; y < TYVOR_BOOT_LOGO_H; ++y) {
        for (int x = 0; x < TYVOR_BOOT_LOGO_W; ++x) {
            splash_live_buf[y * TYVOR_BOOT_LOGO_W + x] = 0x0083u;
        }
    }
    /* Mirror clean right eye onto left eye to erase the static white blob */
    for (int y = 35; y <= 63; ++y) {
        for (int x = 126; x <= 164; ++x) {
            int mx = 219 - x;
            splash_live_buf[y * TYVOR_BOOT_LOGO_W + mx] = splash_live_buf[y * TYVOR_BOOT_LOGO_W + x];
        }
    }
    /* Clean stray 1px cyan noise outside the two eye sockets & build FULL circular eye_sock_idx[] */
    eye_sock_cnt = 0;
    for (int y = 35; y <= 63; ++y) {
        for (int x = 55; x <= 164; ++x) {
            uint16_t idx = (uint16_t)(y * TYVOR_BOOT_LOGO_W + x);
            uint16_t px = splash_live_buf[idx];
            int r = (px >> 11) & 0x1F;
            int g = (px >> 5) & 0x3F;
            int b = px & 0x1F;
            int is_white_ring = (r > 12 && g > 24 && b > 12);
            int is_cyan = (b > 12 && g > 18 && r < 12);
            int cx = (x < 110) ? 74 : 145;
            int dx = x - cx;
            int dy = y - 49;
            int d2 = dx * dx + dy * dy;
            if (!is_white_ring && d2 <= 13 * 13 && y >= 38 && y <= 59) {
                if (eye_sock_cnt < sizeof(eye_sock_idx) / sizeof(eye_sock_idx[0])) {
                    eye_sock_idx[eye_sock_cnt++] = idx;
                }
            } else if (is_cyan) {
                splash_live_buf[idx] = 0x0083u; /* Remove stray cyan dot outside socket */
            }
        }
    }
    /* Key out dark navy background pixels to alpha=0 so zero rectangular box shows */
    for (size_t i = 0; i < (size_t)(TYVOR_BOOT_LOGO_W * TYVOR_BOOT_LOGO_H); ++i) {
        uint16_t px = splash_live_buf[i];
        uint8_t r = (uint8_t)((px >> 11) & 0x1Fu);
        uint8_t g = (uint8_t)((px >> 5) & 0x3Fu);
        uint8_t b = (uint8_t)(px & 0x1Fu);
        splash_live_img.alpha[i] = (px == 0x0083u || (r <= 2u && g <= 6u && b <= 5u)) ? 0u : 255u;
    }
}

static void set_boot_eye_blink_stage(int st) {
    init_clean_owl_base();
    if (st == 0) return;

    if (st == 1) {
        for (size_t i = 0; i < eye_sock_cnt; ++i) {
            uint16_t idx = eye_sock_idx[i];
            int y = (int)(idx / TYVOR_BOOT_LOGO_W);
            if (y <= 46) { splash_live_buf[idx] = 0x0083u; splash_live_img.alpha[idx] = 0u; }
        }
    } else if (st == 2) {
        for (size_t i = 0; i < eye_sock_cnt; ++i) {
            uint16_t idx = eye_sock_idx[i];
            int y = (int)(idx / TYVOR_BOOT_LOGO_W);
            if (y <= 52) { splash_live_buf[idx] = 0x0083u; splash_live_img.alpha[idx] = 0u; }
        }
    } else if (st == 3) {
        for (size_t i = 0; i < eye_sock_cnt; ++i) {
            uint16_t idx = eye_sock_idx[i];
            splash_live_buf[idx] = 0x0083u;
            splash_live_img.alpha[idx] = 0u;
        }
    }
}

static inline uint16_t rgb565_lerp_0083(uint16_t fg, int alpha_0_255) {
    if (alpha_0_255 <= 0) return 0x0083u;
    if (alpha_0_255 >= 255) return fg;
    int r1 = (fg >> 11) & 0x1F;
    int g1 = (fg >> 5) & 0x3F;
    int b1 = fg & 0x1F;
    int inv = 255 - alpha_0_255;
    int r = (r1 * alpha_0_255) >> 8;
    int g = (g1 * alpha_0_255 + 4 * inv) >> 8;
    int b = (b1 * alpha_0_255 + 3 * inv) >> 8;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static inline uint16_t rgb565_from_rgb8(int r, int g, int b) {
    if (r < 0) r = 0; else if (r > 255) r = 255;
    if (g < 0) g = 0; else if (g > 255) g = 255;
    if (b < 0) b = 0; else if (b > 255) b = 255;
    return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

static inline int fast_isqrt(int n) {
    if (n <= 0) return 0;
    int x = n;
    int y = (x + 1) >> 1;
    while (y < x) { x = y; y = (x + n / x) >> 1; }
    return x;
}

/* Helper: invalidate ONLY the eye band on a scaled logo_img (accounts for LVGL image scale!) */
static void invalidate_owl_eye_strip(lv_obj_t *img_obj) {
    if (!img_obj) return;
    lv_area_t a;
    lv_obj_get_coords(img_obj, &a);
    int w = (int)(a.x2 - a.x1 + 1);
    int h = (int)(a.y2 - a.y1 + 1);
    int cx = (int)a.x1 + w / 2;
    int cy = (int)a.y1 + h / 2;
    int sc = (int)lv_image_get_scale(img_obj);
    if (sc <= 0) sc = 256;

    int dx_half = (58 * sc) / 256 + 8;
    int dy_top  = (46 * sc) / 256 + 8;
    int dy_bot  = (10 * sc) / 256 - 8;

    lv_area_t eye_a;
    eye_a.x1 = cx - dx_half;
    eye_a.x2 = cx + dx_half;
    eye_a.y1 = cy - dy_top;
    eye_a.y2 = cy - dy_bot;
    if (eye_a.x1 < 0) eye_a.x1 = 0;
    if (eye_a.y1 < 0) eye_a.y1 = 0;
    if (eye_a.x2 >= UI_W) eye_a.x2 = UI_W - 1;
    if (eye_a.y2 >= UI_H) eye_a.y2 = UI_H - 1;
    lv_obj_invalidate_area(img_obj, &eye_a);
}

/* Lifelike 60.0 FPS AMOLED organic eye renderer (1/16th-pixel sub-pixel precision!) */
static void render_boot_eyes_smooth(int close_pct, int gaze_x16, int gaze_y16, int glow_pct) {
    if (close_pct < 0) close_pct = 0;
    if (close_pct > 100) close_pct = 100;
    if (glow_pct < 20) glow_pct = 20;
    if (glow_pct > 115) glow_pct = 115;

    int pupil_r16 = 48 + (close_pct * 16) / 100;
    int lid_couple = gaze_y16 / 3;
    int top_base_16 = 37 * 16 + lid_couple + (close_pct * 20 * 16) / 100;
    int bot_base_16 = 61 * 16 + lid_couple - (close_pct * 4 * 16) / 100;

    for (size_t i = 0; i < eye_sock_cnt; ++i) {
        uint16_t idx = eye_sock_idx[i];
        int x = (int)(idx % TYVOR_BOOT_LOGO_W);
        int y = (int)(idx / TYVOR_BOOT_LOGO_W);
        int cx = (x < 110) ? 74 : 145;
        int dx_sock = x - cx;

        int y_top_16 = top_base_16 + (dx_sock * dx_sock) / 4;
        int y_bot_16 = bot_base_16 - (dx_sock * dx_sock) / 5;
        int y_16 = y * 16;

        int cov = 255;
        if (close_pct >= 99 || y_top_16 >= y_bot_16) {
            cov = 0;
        } else {
            if (y_16 < y_top_16) cov = 0;
            else if (y_16 < y_top_16 + 28) cov = ((y_16 - y_top_16) * 255) / 28;
            if (y_16 > y_bot_16) cov = 0;
            else if (y_16 > y_bot_16 - 24) {
                int c2 = ((y_bot_16 - y_16) * 255) / 24;
                if (c2 < cov) cov = c2;
            }
        }

        if (cov <= 0) {
            splash_live_buf[idx] = 0x0083u;
            splash_live_img.alpha[idx] = 0u;
            continue;
        }

        int ix16 = (x - cx) * 16 - gaze_x16;
        int iy16 = (y - 49) * 16 - gaze_y16;
        int r16  = fast_isqrt(ix16 * ix16 + iy16 * iy16);
        int pr16 = fast_isqrt((ix16 * ix16 * 5) / 4 + iy16 * iy16);

        int rr, gg, bb;
        if (pr16 < pupil_r16) {
            int edge = pupil_r16 - pr16;
            if (edge < 14) {
                int t = (edge * 255) / 14;
                rr = (175 * (255 - t)) >> 8;
                gg = (245 * (255 - t)) >> 8;
                bb = (255 * (255 - t)) >> 8;
            } else {
                rr = 3; gg = 10; bb = 22;
            }
        } else {
            int dr = r16 - pupil_r16;
            int t = (dr * 255) / 138;
            if (t < 0) t = 0;
            if (t > 255) t = 255;

            int collarette = (dr < 32) ? ((32 - dr) * 2) : 0;
            int ang_hash = (((ix16 >> 2) * 11 + (iy16 >> 2) * 7) ^ ((ix16 >> 2) * 5 - (iy16 >> 2) * 13)) & 15;
            int f_boost = ((ang_hash - 7) * (255 - t)) / 105;
            int caustic = (iy16 > 20 && r16 > pupil_r16 + 14 && r16 < 170) ? ((iy16 * 16) >> 4) : 0;

            rr = 148 - (t * 140) / 255 + f_boost + collarette + caustic / 2;
            gg = 246 - (t * 162) / 255 + f_boost + collarette + caustic;
            bb = 255 - (t * 85)  / 255 + f_boost / 2 + caustic / 2;

            if (r16 > 158) {
                int rim = (r16 - 158) * 5;
                if (rim > 175) rim = 175;
                rr = (rr * (255 - rim)) >> 8;
                gg = (gg * (255 - rim)) >> 8;
                bb = (bb * (255 - rim)) >> 8;
            }
        }

        int under_lid = y_16 - y_top_16;
        if (under_lid >= 0 && under_lid < 64) {
            int sh = 108 + (under_lid * 147) / 64;
            rr = (rr * sh) >> 8;
            gg = (gg * sh) >> 8;
            bb = (bb * sh) >> 8;
        }

        rr = (rr * glow_pct) / 100;
        gg = (gg * glow_pct) / 100;
        bb = (bb * glow_pct) / 100;

        int hl1_d2 = (ix16 + 48) * (ix16 + 48) + (iy16 + 46) * (iy16 + 46);
        int hl2_d2 = (ix16 - 46) * (ix16 - 46) + (iy16 - 42) * (iy16 - 42);
        if (hl1_d2 < 34 * 34) {
            int hl = 255 - (hl1_d2 * 255) / (34 * 34);
            rr = rr + (((255 - rr) * hl) >> 8);
            gg = gg + (((255 - gg) * hl) >> 8);
            bb = bb + (((255 - bb) * hl) >> 8);
        } else if (hl2_d2 < 22 * 22) {
            int hl = 200 - (hl2_d2 * 200) / (22 * 22);
            rr = rr + (((215 - rr) * hl) >> 8);
            gg = gg + (((250 - gg) * hl) >> 8);
            bb = 255;
        }

        uint16_t col = rgb565_from_rgb8(rr, gg, bb);
        uint16_t final_px = (cov >= 250) ? col : rgb565_lerp_0083(col, cov);
        splash_live_buf[idx] = final_px;
        splash_live_img.alpha[idx] = (final_px == 0x0083u) ? 0u : 255u;
    }
}

/* Unified 60.0 FPS sub-pixel anti-aliased renderer for ALL Sleep Saver moods */
static void render_sleep_mood_smooth(int mood, uint32_t dt_ms, uint64_t now_ms) {
    int w_fast = (int)((now_ms / 14ULL) % 100ULL);
    int tri_fast = (w_fast < 50) ? (w_fast * 2) : ((100 - w_fast) * 2);
    int w_slow = (int)((now_ms / 28ULL) % 100ULL);
    int tri_slow = (w_slow < 50) ? (w_slow * 2) : ((100 - w_slow) * 2);

    if (mood == 8 && dt_ms < 650u) {
        int cp;
        if (dt_ms < 260u) cp = (int)((dt_ms * 70u) / 260u);
        else if (dt_ms < 390u) cp = 70 - (int)(((dt_ms - 260u) * 20u) / 130u);
        else cp = 50 + (int)(((dt_ms - 390u) * 50u) / 260u);
        render_boot_eyes_smooth(cp, 0, (cp * 16) / 100, 95 - cp / 2);
        return;
    }

    if (mood == 7) {
        int glow = 94 + (tri_fast * 10) / 100;
        render_boot_eyes_smooth(0, 18, -4, glow);
    }

    for (size_t i = 0; i < eye_sock_cnt; ++i) {
        uint16_t idx = eye_sock_idx[i];
        int x = (int)(idx % TYVOR_BOOT_LOGO_W);
        int y = (int)(idx / TYVOR_BOOT_LOGO_W);
        int is_right = (x >= 110) ? 1 : 0;
        int cx = is_right ? 145 : 74;
        int dx = x - cx;
        int y16 = y * 16;

        if (mood == 7 && !is_right) {
            continue;
        }

        if (mood == 5 || (mood == 7 && is_right)) {
            int bob16 = (mood == 5) ? ((tri_fast * 22) / 100 - 11) : 0;
            int y_arc16 = 44 * 16 + bob16 + (dx * dx * 16) / 24;
            int dist16 = y16 - y_arc16;
            if (dist16 < 0) dist16 = -dist16;

            uint16_t final_px = 0x0083u;
            if (dist16 < 46) {
                int cov = (dist16 <= 24) ? 255 : ((46 - dist16) * 255) / 22;
                int core = (dist16 <= 16) ? 255 : ((34 - dist16) * 255) / 18;
                if (core < 0) core = 0;
                int rr = (145 * core) / 255;
                int gg = 228 + (27 * core) / 255;
                int bb = 255;
                final_px = rgb565_lerp_0083(rgb565_from_rgb8(rr, gg, bb), cov);
            } else if (mood == 5) {
                int bx = is_right ? 153 : 66;
                int bd2 = (x - bx) * (x - bx) + (y - 56) * (y - 56);
                if (bd2 < 32) {
                    int bopa = ((32 - bd2) * (135 + tri_fast)) / 32;
                    if (bopa > 220) bopa = 220;
                    final_px = rgb565_lerp_0083(rgb565_from_rgb8(255, 118, 140), bopa);
                }
            }
            splash_live_buf[idx] = final_px;
            splash_live_img.alpha[idx] = (final_px == 0x0083u) ? 0u : 255u;
        } else if (mood == 8) {
            int breath16 = (tri_slow * 16) / 100 - 8;
            int y_arc16 = 54 * 16 + breath16 - (dx * dx * 16) / 26;
            int dist16 = y16 - y_arc16;
            if (dist16 < 0) dist16 = -dist16;
            uint16_t final_px = 0x0083u;
            if (dist16 < 42) {
                int cov = (dist16 <= 18) ? 255 : ((42 - dist16) * 255) / 24;
                int glow = 165 + (tri_slow * 80) / 100;
                int rr = (82 * glow) / 255;
                int gg = (205 * glow) / 255;
                int bb = (255 * glow) / 255;
                final_px = rgb565_lerp_0083(rgb565_from_rgb8(rr, gg, bb), cov);
            }
            splash_live_buf[idx] = final_px;
            splash_live_img.alpha[idx] = (final_px == 0x0083u) ? 0u : 255u;
        } else if (mood == 4) {
            int dx_in = is_right ? (157 - x) : (x - 62);
            int y_cut16 = 40 * 16 + (dx_in * 16 * 2) / 5;
            int cov = 255;
            if (y16 < y_cut16 || y > 58) cov = 0;
            else if (y16 < y_cut16 + 26) cov = ((y16 - y_cut16) * 255) / 26;
            if (cov <= 0) {
                splash_live_buf[idx] = 0x0083u;
                splash_live_img.alpha[idx] = 0u;
                continue;
            }
            int ix16 = dx * 16;
            int iy16 = (y - 49) * 16;
            int r16  = fast_isqrt(ix16 * ix16 + iy16 * iy16);
            int pr16 = fast_isqrt((ix16 * ix16 * 2) + iy16 * iy16);
            int pulse = 90 + (tri_fast * 24) / 100;
            int rr, gg, bb;
            if (pr16 < 34) {
                rr = 28; gg = 4; bb = 2;
            } else {
                int t = ((r16 - 34) * 255) / 136;
                if (t < 0) t = 0;
                if (t > 255) t = 255;
                int fib = (((ix16 >> 2) * 11 + (iy16 >> 2) * 7) ^ ((ix16 >> 2) * 5 - (iy16 >> 2) * 13)) & 15;
                int fb = ((fib - 7) * (255 - t)) / 95;
                rr = 255 - (t * 60) / 255 + fb;
                gg = 235 - (t * 215) / 255 + fb;
                bb = 95  - (t * 95) / 255;
            }
            int ul = y16 - y_cut16;
            if (ul >= 0 && ul < 48) {
                int sh = 120 + (ul * 135) / 48;
                rr = (rr * sh) >> 8; gg = (gg * sh) >> 8; bb = (bb * sh) >> 8;
            }
            rr = (rr * pulse) / 100; gg = (gg * pulse) / 100; bb = (bb * pulse) / 100;
            uint16_t final_px = rgb565_lerp_0083(rgb565_from_rgb8(rr, gg, bb), cov);
            splash_live_buf[idx] = final_px;
            splash_live_img.alpha[idx] = (final_px == 0x0083u) ? 0u : 255u;
        } else if (mood == 6) {
            int dx_in = is_right ? (157 - x) : (x - 62);
            int y_cut16 = 47 * 16 - (dx_in * 16) / 3;
            int cov = 255;
            if (y16 < y_cut16) cov = 0;
            else if (y16 < y_cut16 + 26) cov = ((y16 - y_cut16) * 255) / 26;
            if (cov <= 0) {
                splash_live_buf[idx] = 0x0083u;
                splash_live_img.alpha[idx] = 0u;
                continue;
            }
            int ix16 = dx * 16;
            int iy16 = (y - 50) * 16;
            int r16  = fast_isqrt(ix16 * ix16 + iy16 * iy16);
            int rr, gg, bb;
            if (r16 < 44) {
                rr = 8; gg = 22; bb = 48;
            } else {
                int t = ((r16 - 44) * 255) / 132;
                if (t < 0) t = 0;
                if (t > 255) t = 255;
                rr = 95  - (t * 75) / 255;
                gg = 205 - (t * 115) / 255;
                bb = 255 - (t * 50) / 255;
            }
            if (y >= 55) {
                int tear = 145 + tri_fast;
                rr = rr + (((140 - rr) * tear) >> 8);
                gg = gg + (((248 - gg) * tear) >> 8);
                bb = 255;
            }
            int hl1 = (ix16 + 50) * (ix16 + 50) + (iy16 + 20) * (iy16 + 20);
            int hl2 = (ix16 - 48) * (ix16 - 48) + (iy16 - 30) * (iy16 - 30);
            if (hl1 < 36 * 36) {
                int hl = 255 - (hl1 * 255) / (36 * 36);
                rr = rr + (((255 - rr) * hl) >> 8);
                gg = gg + (((255 - gg) * hl) >> 8);
                bb = 255;
            } else if (hl2 < 24 * 24) {
                int hl = 215 - (hl2 * 215) / (24 * 24);
                rr = rr + (((220 - rr) * hl) >> 8);
                gg = gg + (((250 - gg) * hl) >> 8);
                bb = 255;
            }
            uint16_t final_px = rgb565_lerp_0083(rgb565_from_rgb8(rr, gg, bb), cov);
            splash_live_buf[idx] = final_px;
            splash_live_img.alpha[idx] = (final_px == 0x0083u) ? 0u : 255u;
        }
    }
}

static void run_tyvor_boot_splash(void) {
    /* Paint the full 502x410 AMOLED outer bezel in exact #07101E navy (0x0083) so boot splash is 100% edge-to-edge */
    amoled_border_be = __builtin_bswap16(0x0083u);
    set_boot_eye_blink_stage(0);
    render_boot_eyes_smooth(100, 0, 0, 25);

    lv_obj_t *splash = lv_obj_create(oxbot_ui.root);
    lv_obj_remove_style_all(splash);
    lv_obj_set_pos(splash, 0, 0);
    lv_obj_set_size(splash, UI_W, UI_H);
    lv_obj_set_style_bg_color(splash, lv_color_hex(0x07101E), 0);
    lv_obj_set_style_bg_opa(splash, LV_OPA_COVER, 0);
    lv_obj_remove_flag(splash, LV_OBJ_FLAG_SCROLLABLE);

    /* Centered Official TYVOR Brand Logo Asset (edge-to-edge seamless over #07101E) */
    lv_obj_t *logo_img = lv_image_create(splash);
    lv_obj_remove_style_all(logo_img);
    lv_image_set_src(logo_img, &tyvor_boot_logo_dsc);
    lv_image_set_scale(logo_img, 376);
    lv_image_set_antialias(logo_img, true);
    lv_obj_center(logo_img);

    lv_obj_t *s_brand = lv_label_create(splash);
    lv_label_set_text(s_brand, "by SAOLATEK");
    lv_obj_set_pos(s_brand, 0, SY(207));
    lv_obj_set_width(s_brand, UI_W);
    lv_obj_set_style_text_font(s_brand, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_brand, lv_color_hex(0xCBD5E1), 0);
    lv_obj_set_style_text_align(s_brand, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_letter_space(s_brand, 3, 0);

    /* Draw full boot splash ONCE, then invalidate ONLY the eye strip at locked 60.0 FPS! */
    (void)lv_timer_handler();
    tyvor_ui321_frame(&oxbot_ui);

    int64_t t_frame = esp_timer_get_time();
    /* Relaxed 3.5-second (210 frames @ 60.0 FPS) lifelike Owl wake-up */
    for (int f = 0; f < 210; ++f) {
        int close_pct = 0;
        int gaze_x16 = 0;
        int gaze_y16 = 0;
        int glow_pct = 96 + ((f & 15) < 8 ? (f & 7) : (7 - (f & 7)));

        if (f < 28) {
            int rem = 28 - f;
            close_pct = (rem * rem * rem * 100) / (28 * 28 * 28);
            glow_pct = 25 + (f * 75) / 28;
        } else if (f < 45) {
            /* Calm center fixation */
        } else if (f < 53) {
            int t = f - 45;
            gaze_x16 = -(t * t * 44) / 49;
            gaze_y16 = -(t * 6) / 7;
        } else if (f < 76) {
            gaze_x16 = -44;
            gaze_y16 = -6;
        } else if (f < 85) {
            int t = f - 76;
            gaze_x16 = -44 + (t * 88) / 8;
            gaze_y16 = -6 + (t * 10) / 8;
        } else if (f < 108) {
            gaze_x16 = 44;
            gaze_y16 = 4;
        } else if (f < 116) {
            int t = f - 108;
            gaze_x16 = 44 - (t * 44) / 7;
            gaze_y16 = 4 - (t * 4) / 7;
        } else if (f < 122) {
            close_pct = ((f - 116) * 100) / 5;
        } else if (f < 125) {
            close_pct = 100;
        } else if (f < 138) {
            int r = 138 - f;
            close_pct = (r * r * r * 100) / (13 * 13 * 13);
        } else if (f >= 164 && f < 170) {
            close_pct = ((f - 164) * 100) / 5;
        } else if (f >= 170 && f < 173) {
            close_pct = 100;
        } else if (f >= 173 && f < 186) {
            int r = 186 - f;
            close_pct = (r * r * r * 100) / (13 * 13 * 13);
        }

        render_boot_eyes_smooth(close_pct, gaze_x16, gaze_y16, glow_pct);
        invalidate_owl_eye_strip(logo_img);
        (void)lv_timer_handler();
        tyvor_ui321_frame(&oxbot_ui);
        service_uart_bridge();

        t_frame += 16667;
        int64_t rem_us = t_frame - esp_timer_get_time();
        if (rem_us > 1000) {
            vTaskDelay(pdMS_TO_TICKS((uint32_t)(rem_us / 1000)));
        } else if (rem_us < -30000) {
            t_frame = esp_timer_get_time();
        }
    }

    /* Pre-build & silently pre-warm ALL 6 secondary PSRAM snapshots OFF-SCREEN
     * while Owl splash is still displayed -> EVEN THE VERY FIRST SWIPE is locked 60.0 FPS! */
    {
        static const unsigned k_prebuild[] = {
            FIGMA_PAGE_MODELS, FIGMA_PAGE_TELEMETRY,
            FIGMA_PAGE_QUICKSET_MENU, FIGMA_PAGE_SETTINGS_MENU,
            FIGMA_PAGE_ABOUT, FIGMA_PAGE_QUICK_SETTINGS
        };
        int64_t tw0 = esp_timer_get_time();
        int warmed = 0;
        lv_obj_add_flag(splash, LV_OBJ_FLAG_HIDDEN);
        amoled_capture_only = 1;
        for (size_t i = 0; i < sizeof(k_prebuild) / sizeof(k_prebuild[0]); ++i) {
            unsigned p = k_prebuild[i];
            f_ensure_page_built(p);
            int slot = tyvor_page_to_snap_slot(p);
            if (slot >= 0 && page_containers[p]) {
                lv_obj_set_pos(page_containers[p], 0, 0);
                lv_obj_remove_flag(page_containers[p], LV_OBJ_FLAG_HIDDEN);
                amoled_capture_slot = slot;
                lv_obj_invalidate(page_containers[p]);
                lv_refr_now(oxbot_ui.display);
                if (amoled_flush_idle_sem) {
                    xSemaphoreTake(amoled_flush_idle_sem, portMAX_DELAY);
                    xSemaphoreGive(amoled_flush_idle_sem);
                }
                lv_obj_add_flag(page_containers[p], LV_OBJ_FLAG_HIDDEN);
                if (page_snap_valid[slot]) warmed++;
            } else if (page_containers[p]) {
                lv_obj_add_flag(page_containers[p], LV_OBJ_FLAG_HIDDEN);
            }
        }
        amoled_capture_only = 0;
        amoled_capture_slot = -1;
        ESP_LOGI(TAG, "PSRAM 7-slot Snapshots pre-warmed behind Owl splash: %d/6 secondary valid in %lld ms",
                 warmed, (long long)((esp_timer_get_time() - tw0) / 1000));
    }

    lv_obj_delete(splash);
    lv_obj_invalidate(oxbot_ui.root);
}

/* ============================================================================
 * FIGMA DESIGN SYSTEM -> TYVOR OS (320x240)
 * Replaces SAOLATEK with TYVOR + Implements all Figma screens & Sleep Icons
 * ========================================================================== */
static lv_obj_t *figma_root;
static uint64_t boot_epoch_ms = 0;

/* Live widget pointers for fast 60Hz updates (per-page header widgets so cached pages stay valid) */
static unsigned g_building_page = 0;
static lv_obj_t *w_hdr_sig_bars[FIGMA_PAGE_COUNT][4];
static lv_obj_t *w_hdr_sig_x[FIGMA_PAGE_COUNT];
static lv_obj_t *w_hdr_bat_fill[FIGMA_PAGE_COUNT];
static lv_obj_t *w_hdr_bat_pct[FIGMA_PAGE_COUNT];
static lv_obj_t *w_hdr_power_lbl[FIGMA_PAGE_COUNT];
static lv_obj_t *w_chg_arc = NULL;
static lv_obj_t *w_chg_halo = NULL;
static lv_obj_t *w_chg_pct_lbl = NULL;
static lv_obj_t *w_chg_volt_lbl = NULL;
static lv_obj_t *w_chg_status_lbl = NULL;
static lv_obj_t *w_chg_status_dot = NULL;
static uint8_t   esp_off_charging_active = 0u;

/* Home page live widgets */
static lv_obj_t *w_home_hero_card;
static lv_obj_t *w_home_arm_bar;
static lv_obj_t *w_home_arm_dot;
static lv_obj_t *w_home_arm_ico;
static lv_obj_t *w_home_arm_lbl;
static lv_obj_t *w_home_timer_lbl;
static lv_obj_t *w_home_sig_lbl;
static lv_obj_t *w_home_find_zone;
static lv_obj_t *w_home_bind_zone;
static lv_obj_t *w_home_volt_lbl;
static lv_obj_t *w_home_bat_bar;
static lv_obj_t *w_home_mode_lbl;
static lv_obj_t *w_home_alt_lbl;
static lv_obj_t *w_home_gps_val;
static lv_obj_t *w_home_gps_arc;
static lv_obj_t *w_home_aux_lbl[4];
static lv_obj_t *w_home_aux_bar[4];
static lv_obj_t *w_home_gimbal_dot[2];
static lv_obj_t *w_home_trim_ticks[4];

/* Models page live widgets */
static lv_obj_t *w_mod_title_lbl;
static lv_obj_t *w_mod_tabs[4];
static lv_obj_t *w_mod_prev_mode;
static lv_obj_t *w_mod_confirm_overlay;
static lv_obj_t *w_mod_modal_card;
static lv_obj_t *w_mod_modal_name;
static lv_obj_t *w_mod_modal_pwr;
static lv_obj_t *w_mod_modal_volt;
static lv_obj_t *w_mod_modal_mode;
static lv_obj_t *w_mod_modal_pills[4];

/* CH View & Channels live widgets */
static lv_obj_t *w_chv_pct[10];
static lv_obj_t *w_chv_fill[10];
static lv_obj_t *w_chv_tick[10];
static lv_obj_t *w_chc_pct[10];
static lv_obj_t *w_chc_fill[10];
static lv_obj_t *w_chc_detail_val = NULL;
static lv_obj_t *w_chc_detail_bar = NULL;

typedef struct {
    int8_t  subtrim; /* -50..+50 (%) */
    uint8_t min_pct; /* 50..100 (%) */
    uint8_t max_pct; /* 50..100 (%) */
    uint8_t rev;     /* 0=NOR, 1=REV */
} tyvor_ch_cfg_t;

static tyvor_ch_cfg_t os_ch_cfg[10] = {
    {0, 100, 100, 0}, {0, 100, 100, 0}, {0, 100, 100, 0}, {0, 100, 100, 0}, {0, 100, 100, 0},
    {0, 100, 100, 0}, {0, 100, 100, 0}, {0, 100, 100, 0}, {0, 100, 100, 0}, {0, 100, 100, 0}
};

/* Telemetry live widgets (23 Figma fields) */
static lv_obj_t *w_tel_vp = NULL;
static lv_obj_t *w_tel_val[23];
static lv_obj_t *w_about_vals[4];
static lv_obj_t *w_cal_pct[4];
static lv_obj_t *w_cal_range[4];
static lv_obj_t *w_cal_fill[4];
static lv_obj_t *w_cal_dot_l = NULL;
static lv_obj_t *w_cal_dot_r = NULL;
static lv_obj_t *w_cal_arm_badge = NULL;
static lv_obj_t *w_cal_arm_lbl = NULL;
static lv_obj_t *w_cal_ch6_lbl = NULL;
static int os_stick_cal_active = 0;
static uint8_t os_ch_rev_mask = 0; /* bit0=CH1, bit1=CH2, bit2=CH3, bit3=CH4, bit4=CH5 */
static int32_t os_cal_live_min[4] = {2048, 2048, 2048, 2048};
static int32_t os_cal_live_max[4] = {2048, 2048, 2048, 2048};

/* Bind & Find modern floating radar widgets */
static lv_obj_t *w_bind_ring = NULL;
static lv_obj_t *w_bind_ring_lbl = NULL;
static lv_obj_t *w_bind_status_lbl = NULL;
static lv_obj_t *w_bind_sub_lbl = NULL;
static lv_obj_t *w_bind_waves[4] = {NULL, NULL, NULL, NULL}; /* 0,1=inner/outer halo discs; 2,3=L/R signal arcs */
static lv_obj_t *w_bind_arcs[4]  = {NULL, NULL, NULL, NULL}; /* 0=L-outer, 1=L-inner, 2=R-inner, 3=R-outer */
static lv_obj_t *w_bind_dot = NULL;
static lv_obj_t *w_bind_btn = NULL;
static lv_obj_t *w_bind_btn_lbl = NULL;
static lv_obj_t *w_find_waves[2] = {NULL, NULL};
static lv_obj_t *w_find_arcs[4]  = {NULL, NULL, NULL, NULL};
static lv_obj_t *w_find_ring = NULL;
static lv_obj_t *w_find_ring_lbl = NULL;
static lv_obj_t *w_find_dot = NULL;
static lv_obj_t *w_find_status_lbl = NULL;
static uint64_t os_bind_until_ms = 0;
static int os_bind_sent_once = 0;

/* Sleep / Screen Saver live widgets (Official TYVOR Logo + Owl Face) */
static lv_obj_t *w_thr_warn_overlay = NULL;
static lv_obj_t *w_thr_warn_bar = NULL;
static lv_obj_t *w_thr_warn_pct = NULL;
static int thr_warn_dismissed = 0;
static lv_obj_t *w_sleep_card;
static lv_obj_t *w_sleep_owl_img;
static lv_obj_t *w_sleep_zzz[3];
static lv_obj_t *w_sleep_happy[3];
static lv_obj_t *w_sleep_sad[2];
static lv_obj_t *w_sleep_angry[4];
static int last_sleep_blink_stage = -1;
static int last_sleep_zzz_step = -1;
static int last_sleep_mood_tick = -1;

/* ============================================================================
 * REAL TRANSMITTER OS — HARDWARE GIMBAL ADC ENGINE (4 AXES + 2 SWITCHES)
 * ============================================================================
 * Analog Gimbal Inputs (ESP32-S3 ADC1, 12-bit 0..4095, 0V..3.3V):
 *  - CH1 (Roll / Aileron)   -> GPIO 1  (ADC1_CH0)
 *  - CH2 (Pitch / Elevator) -> GPIO 2  (ADC1_CH1)
 *  - CH3 (Throttle / Ga)    -> GPIO 3  (ADC1_CH2)
 *  - CH4 (Yaw / Rudder)     -> GPIO 4  (ADC1_CH3)
 *
 * Digital Auxiliary Switches (Internal Pull-Up, connect to GND to activate):
 *  - CH5 (Switch SA / ARM)  -> GPIO 38
 *  - CH6 (Switch SB / MODE) -> GPIO 39
 *
 * Bonus Auxiliary Gimbal Power Pins (right next to GPIO 1 & 2 on left header):
 *  - GPIO 42 -> 3.3V Output (HIGH, max drive strength for gimbal VCC)
 *  - GPIO 41 -> GND  Output (LOW, ground return for gimbal GND)
 * ========================================================================== */
#define GIMBAL_SW_SA_GPIO   38
#define GIMBAL_SW_SB_GPIO   39
#define GIMBAL_VCC_AUX_GPIO 42
#define GIMBAL_GND_AUX_GPIO 41

static const int gimbal_gpio_map[4] = {1, 2, 3, 4};
static const adc_channel_t gimbal_adc_ch[4] = {
    ADC_CHANNEL_0, /* GPIO 1 -> CH1 Roll */
    ADC_CHANNEL_1, /* GPIO 2 -> CH2 Pitch */
    ADC_CHANNEL_2, /* GPIO 3 -> CH3 Throttle */
    ADC_CHANNEL_3, /* GPIO 4 -> CH4 Yaw */
};

static adc_oneshot_unit_handle_t adc1_handle = NULL;
static uint8_t gimbal_connected[4] = {0, 0, 0, 0};
static int32_t gimbal_adc_filt[4] = {2048, 2048, 0, 2048};
static int16_t gimbal_raw_val[6] = {0, 0, -1000, 0, -1000, -1000}; /* -1000..+1000 */
static int16_t gimbal_prev_val[4] = {0, 0, -1000, 0};
static int32_t gimbal_min_cal[4] = {350, 350, 350, 350};
static int32_t gimbal_max_cal[4] = {3745, 3745, 3745, 3745};
static uint64_t next_gimbal_ms = 0;
static void f_open_page(unsigned page);

static void init_gimbal_adc(void) {
    /* Provide convenient auxiliary 3.3V (GPIO42) & GND (GPIO41) right next to GPIO 1 & 2 */
    gpio_config_t pwr_io = {
        .pin_bit_mask = (1ULL << GIMBAL_VCC_AUX_GPIO) | (1ULL << GIMBAL_GND_AUX_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&pwr_io);
    gpio_set_drive_capability(GIMBAL_VCC_AUX_GPIO, GPIO_DRIVE_CAP_3);
    gpio_set_level(GIMBAL_VCC_AUX_GPIO, 1); /* 3.3V */
    gpio_set_level(GIMBAL_GND_AUX_GPIO, 0); /* GND  */

    /* Configure Switch SA (GPIO38) and Switch SB (GPIO39) with internal Pull-Up */
    gpio_config_t sw_io = {
        .pin_bit_mask = (1ULL << GIMBAL_SW_SA_GPIO) | (1ULL << GIMBAL_SW_SB_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&sw_io);

    /* Initialize ADC1 for 4 Gimbal Channels (GPIO 1, 2, 3, 4) */
    adc_oneshot_unit_init_cfg_t init_cfg = {
        .unit_id = ADC_UNIT_1,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    if (adc_oneshot_new_unit(&init_cfg, &adc1_handle) == ESP_OK) {
        adc_oneshot_chan_cfg_t chan_cfg = {
            .bitwidth = ADC_BITWIDTH_12,
            .atten = ADC_ATTEN_DB_12, /* Full 0V .. 3.3V range */
        };
        for (int i = 0; i < 3; ++i) { /* Skip i=3 (GPIO4 = TOUCH_RST_N) */
            (void)adc_oneshot_config_channel(adc1_handle, gimbal_adc_ch[i], &chan_cfg);
        }
        ESP_LOGI(TAG, "Gimbal ADC1 ready on GPIO 1(Roll), 2(Pitch), 3(Thr); GPIO4 reserved for TOUCH_RST_N");
    }
}

static int any_local_gimbal_connected(void);

static void service_gimbal_adc(uint64_t now) {
    /* When STM32F407 link is active, skip local ESP32 ADC probing to save CPU */
    if (!adc1_handle || ui_endpoint.link.ready || now < next_gimbal_ms) return;
    next_gimbal_ms = now + (any_local_gimbal_connected() ? 12 : 250);

    for (int i = 0; i < 3; ++i) { /* Skip i=3 (GPIO4 = TOUCH_RST_N) */
        int gpio = gimbal_gpio_map[i];
        int raw_pu = 4095, raw_pd = 0;

        /* Fast differential pull-up / pull-down impedance probe to detect real gimbal wire */
        gpio_set_pull_mode(gpio, GPIO_PULLUP_ONLY);
        esp_rom_delay_us(8);
        (void)adc_oneshot_read(adc1_handle, gimbal_adc_ch[i], &raw_pu);

        gpio_set_pull_mode(gpio, GPIO_PULLDOWN_ONLY);
        esp_rom_delay_us(8);
        (void)adc_oneshot_read(adc1_handle, gimbal_adc_ch[i], &raw_pd);

        int spread = raw_pu - raw_pd;
        if (spread < 0) spread = -spread;

        /* Real gimbal potentiometer (<10k) or Hall sensor holds pin stiffly (spread < 1600).
         * Unconnected floating pin swings widely from GND to 3.3V (spread > 2200). */
        int is_conn = gimbal_connected[i] ? (spread < 2100) : (spread < 1500);
        if (!is_conn) {
            if (gimbal_connected[i]) {
                ESP_LOGW(TAG, "Gimbal CH%d (GPIO%d) disconnected", i + 1, gpio);
                gimbal_connected[i] = 0;
            }
            /* Keep unconnected pin pulled down cleanly; set safe neutral value */
            gimbal_raw_val[i] = (i == 2) ? -1000 : 0;
            continue;
        }

        /* Gimbal is physically connected! Switch pin to pure high-Z floating analog mode */
        gpio_set_pull_mode(gpio, GPIO_FLOATING);
        esp_rom_delay_us(10);

        int32_t sum = 0;
        for (int s = 0; s < 8; ++s) {
            int val = 0;
            (void)adc_oneshot_read(adc1_handle, gimbal_adc_ch[i], &val);
            sum += val;
        }
        int32_t avg = sum / 8;

        if (!gimbal_connected[i]) {
            gimbal_connected[i] = 1;
            gimbal_adc_filt[i] = avg;
            ESP_LOGI(TAG, "Gimbal CH%d (GPIO%d) CONNECTED! raw=%d", i + 1, gpio, (int)avg);
            last_user_activity_ms = now;
            if (sleep_active) {
                sleep_active = 0;
                f_open_page(active_non_sleep_page);
            }
        } else {
            /* Responsive EMA filter (alpha = 3/8) */
            gimbal_adc_filt[i] = (gimbal_adc_filt[i] * 5 + avg * 3) / 8;
        }

        /* Auto-expanding endpoint calibration (handles both 60-deg RC gimbals and 270-deg pots) */
        int32_t f = gimbal_adc_filt[i];
        if (f < gimbal_min_cal[i]) {
            gimbal_min_cal[i] = (f < 40) ? 40 : f;
        }
        if (f > gimbal_max_cal[i]) {
            gimbal_max_cal[i] = (f > 4055) ? 4055 : f;
        }

        int32_t center = 2048;
        int32_t norm = 0;
        if (f < center - 24) {
            int32_t span = (center - 24) - gimbal_min_cal[i];
            if (span < 100) span = 100;
            norm = -(((center - 24) - f) * 1000) / span;
        } else if (f > center + 24) {
            int32_t span = gimbal_max_cal[i] - (center + 24);
            if (span < 100) span = 100;
            norm = ((f - (center + 24)) * 1000) / span;
        }
        if (norm < -1000) norm = -1000;
        if (norm > 1000) norm = 1000;
        gimbal_raw_val[i] = (int16_t)norm;

        /* Detect stick movement >= 3.5% to wake from sleep & reset idle timer */
        int16_t diff = gimbal_raw_val[i] - gimbal_prev_val[i];
        if (diff < 0) diff = -diff;
        if (diff >= 35) {
            gimbal_prev_val[i] = gimbal_raw_val[i];
            last_user_activity_ms = now;
            if (sleep_active) {
                sleep_active = 0;
                f_open_page(active_non_sleep_page);
            }
        }
    }

    /* Read Digital Switches SA (GPIO38) and SB (GPIO39) */
    int sa_on = (gpio_get_level(GIMBAL_SW_SA_GPIO) == 0);
    int sb_on = (gpio_get_level(GIMBAL_SW_SB_GPIO) == 0);
    gimbal_raw_val[4] = sa_on ? 1000 : -1000;
    gimbal_raw_val[5] = sb_on ? 1000 : -1000;
}

static int any_local_gimbal_connected(void) {
    return gimbal_connected[0] || gimbal_connected[1] ||
           gimbal_connected[2] || gimbal_connected[3];
}

static int16_t clamp_ch(int32_t v) {
    if (v < -1000) return -1000;
    if (v > 1000) return 1000;
    return (int16_t)v;
}

/* Integer Cubic Expo: y = (k * x^3 / 1000^2 + (100 - k) * x) / 100 */
static int16_t apply_expo(int16_t x, int expo_pct) {
    int32_t v = x;
    int32_t x3 = ((v * v) / 1000) * v / 1000;
    int32_t res = (x3 * expo_pct + v * (100 - expo_pct)) / 100;
    return clamp_ch(res);
}

/* Get real Flight Mode name returned from Drone FC over CRSF 0x21 (e.g. ANGLE, ACRO, HORIZON, AIR, STAB).
 * Filters out internal link/status strings (RX BOUND, WIFI ON, BINDING, B..W..Q..) and returns "---" until FC reports a mode. */
static const char *get_drone_flight_mode_name(const tyvor_core_snapshot_t *snap, int link_ok, int model_idx) {
    (void)model_idx;
    if (link_ok && snap && strncmp(snap->model_name, "FM:", 3) == 0 && snap->model_name[3] != '\0') {
        const char *s = &snap->model_name[3];
        if (strcmp(s, "RX BOUND") != 0 &&
            strcmp(s, "WIFI ON") != 0 &&
            strcmp(s, "BIND ACK") != 0 &&
            strncmp(s, "BINDING", 7) != 0 &&
            !(s[0] == 'B' && s[1] >= '0' && s[1] <= '9')) {
            return s;
        }
    }
    return "---";
}

static uint32_t get_drone_flight_mode_color(const char *fm) {
    if (!fm || strcmp(fm, "---") == 0) return 0x64748B;
    if (strstr(fm, "ACRO") || strstr(fm, "AIR") || strstr(fm, "MANU") || strstr(fm, "SPORT")) return 0xEA580C;
    if (strstr(fm, "RTH") || strstr(fm, "RTL") || strstr(fm, "POS") || strstr(fm, "LOIT")) return 0x16A34A;
    if (strstr(fm, "HOR") || strstr(fm, "STAB")) return 0x0284C7;
    return 0x1D4ED8;
}

static int16_t get_live_ch_raw(int ch, const tyvor_core_snapshot_t *snap, int link_ok) {
    int stm32_ok = (link_ok && snap && snap->input_valid);
    /* Raw physical gimbal axes (Mode 2 default: 0=Roll, 1=Pitch, 2=Thr, 3=Yaw)
     * Priority: local ESP32 ADC if wired, else STM32F407 ADC1 (PC1, PC2, PC4, PC5) over UART! */
    int16_t rol = gimbal_connected[0] ? gimbal_raw_val[0] : (stm32_ok ? snap->inputs[0] : 0);
    int16_t pit = gimbal_connected[1] ? gimbal_raw_val[1] : (stm32_ok ? snap->inputs[1] : 0);
    int16_t thr = gimbal_connected[2] ? gimbal_raw_val[2] : (stm32_ok ? snap->inputs[2] : -1000);
    int16_t yaw = gimbal_connected[3] ? gimbal_raw_val[3] : (stm32_ok ? snap->inputs[3] : 0);
    int16_t sa  = stm32_ok ? snap->channels[4] : ((gimbal_raw_val[4] > 0) ? 1000 : -1000);
    int16_t sb  = stm32_ok ? snap->channels[5] : ((gimbal_raw_val[5] > 0) ? 1000 : -1000);
    int16_t sc  = stm32_ok ? snap->channels[6] : 0;
    int16_t sd  = stm32_ok ? snap->channels[7] : 0;
    int16_t ch9 = 0, ch10 = 0;
    if (stm32_ok && (snap->model_id & (1u << 30))) {
        ch9  = clamp_ch((int32_t)(snap->model_id & 0xFFFu) - 1000);
        ch10 = clamp_ch((int32_t)((snap->model_id >> 12) & 0xFFFu) - 1000);
    }

    /* Stick Mode 1 swaps Pitch (CH2) and Throttle (CH3) physical inputs */
    if (os_stick_mode == 1) {
        int16_t tmp = pit;
        pit = thr;
        thr = tmp;
    }

    int16_t out[10];
    out[0] = rol;
    out[1] = pit;
    out[2] = thr;
    out[3] = yaw;
    out[4] = sa;   /* CH5: Switch SA (-100% / 0% / +100%) */
    out[5] = sb;   /* CH6: Pot S1 (-100% .. +100%) */
    out[6] = sc;   /* CH7: Switch SB (-100% / 0% / +100%) */
    out[7] = sd;   /* CH8: Switch SC (-100% / 0% / +100%) */
    out[8] = ch9;  /* CH9: Pot S2 (-100% .. +100%) */
    out[9] = ch10; /* CH10: Switch SD (-100% / 0% / +100%) */

    /* Apply active Model Primary Surface Mixer & Expo (functions of AUX channels are configured on Drone FC) */
    if (os_active_model == 0) {
        /* 0: CRU Cruiser — 25% Smooth Expo */
        out[0] = apply_expo(rol, 25);
        out[1] = apply_expo(pit, 25);
        out[3] = apply_expo(yaw, 20);
    } else if (os_active_model == 1) {
        /* 1: QUAD Freestyle — 35% Acro Expo */
        out[0] = apply_expo(rol, 35);
        out[1] = apply_expo(pit, 35);
        out[3] = apply_expo(yaw, 25);
    } else if (os_active_model == 2) {
        /* 2: FIXED Wing — 20% Expo + Elevon Mix (CH1 = AIL+ELE, CH2 = AIL-ELE) */
        int32_t r_e = apply_expo(rol, 20);
        int32_t p_e = apply_expo(pit, 20);
        out[0] = clamp_ch((r_e * 75 + p_e * 75) / 100);
        out[1] = clamp_ch((r_e * 75 - p_e * 75) / 100);
    } else if (os_active_model == 3) {
        /* 3: VTAIL Glider — 20% Expo + V-Tail Mix (CH2 = ELE+RUD, CH4 = ELE-RUD) */
        int32_t r_e = apply_expo(rol, 20);
        int32_t p_e = apply_expo(pit, 20);
        int32_t y_e = apply_expo(yaw, 20);
        out[0] = clamp_ch(r_e);
        out[1] = clamp_ch((p_e * 75 + y_e * 75) / 100);
        out[3] = clamp_ch((p_e * 75 - y_e * 75) / 100);
    }

    if (ch >= 0 && ch < 10) {
        int32_t v = out[ch];
        /* CH1..CH5 reverse is applied on STM32 via 0xD0/0xE0; CH6..CH10 reverse applied here */
        if (ch >= 5 && os_ch_cfg[ch].rev) v = -v;
        uint8_t ep = (v < 0) ? os_ch_cfg[ch].min_pct : os_ch_cfg[ch].max_pct;
        if (ep < 50u || ep > 100u) ep = 100u;
        v = (v * (int32_t)ep) / 100 + (int32_t)os_ch_cfg[ch].subtrim * 10;
        return clamp_ch(v);
    }
    return 0;
}

static void reset_page_widgets(unsigned p) {
    if (p >= FIGMA_PAGE_COUNT) return;
    memset(w_hdr_sig_bars[p], 0, sizeof(w_hdr_sig_bars[p]));
    w_hdr_sig_x[p] = NULL;
    w_hdr_bat_fill[p] = NULL;
    w_hdr_bat_pct[p] = NULL;
    w_hdr_power_lbl[p] = NULL;

    if (p == FIGMA_PAGE_HOME) {
        w_home_hero_card = NULL;
        w_home_arm_bar = NULL;
        w_home_arm_dot = NULL;
        w_home_arm_ico = NULL;
        w_home_arm_lbl = NULL;
        w_home_timer_lbl = NULL;
        w_home_sig_lbl = NULL;
        w_home_find_zone = NULL;
        w_home_bind_zone = NULL;
        w_home_volt_lbl = NULL;
        w_home_bat_bar = NULL;
        w_home_mode_lbl = NULL;
        w_home_alt_lbl = NULL;
        w_home_gps_val = NULL;
        w_home_gps_arc = NULL;
        memset(w_home_aux_lbl, 0, sizeof(w_home_aux_lbl));
        memset(w_home_aux_bar, 0, sizeof(w_home_aux_bar));
        memset(w_home_gimbal_dot, 0, sizeof(w_home_gimbal_dot));
        memset(w_home_trim_ticks, 0, sizeof(w_home_trim_ticks));
    } else if (p == FIGMA_PAGE_MODELS) {
        w_mod_track = NULL;
        w_mod_title_lbl = NULL;
        memset(w_mod_tabs, 0, sizeof(w_mod_tabs));
        memset(w_mod_tab_lbls, 0, sizeof(w_mod_tab_lbls));
        memset(w_mod_cards, 0, sizeof(w_mod_cards));
        w_mod_prev_mode = NULL;
        w_mod_confirm_overlay = NULL;
        w_mod_modal_card = NULL;
        w_mod_modal_name = NULL;
        w_mod_modal_pwr = NULL;
        w_mod_modal_volt = NULL;
        w_mod_modal_mode = NULL;
        memset(w_mod_modal_pills, 0, sizeof(w_mod_modal_pills));
        os_model_modal_open = 0;
    } else if (p == FIGMA_PAGE_QUICK_SETTINGS) {
        w_qs_br_fill = NULL;
        w_qs_br_knob = NULL;
        w_qs_br_lbl = NULL;
        w_qs_vol_fill = NULL;
        w_qs_vol_knob = NULL;
        w_qs_vol_lbl = NULL;
    } else if (p == FIGMA_PAGE_CH_VIEW) {
        memset(w_chv_pct, 0, sizeof(w_chv_pct));
        memset(w_chv_fill, 0, sizeof(w_chv_fill));
        memset(w_chv_tick, 0, sizeof(w_chv_tick));
    } else if (p == FIGMA_PAGE_CHANNELS) {
        memset(w_chc_pct, 0, sizeof(w_chc_pct));
        memset(w_chc_fill, 0, sizeof(w_chc_fill));
        w_chc_detail_val = NULL;
        w_chc_detail_bar = NULL;
    } else if (p == FIGMA_PAGE_BIND) {
        w_bind_ring = NULL;
        w_bind_ring_lbl = NULL;
        w_bind_status_lbl = NULL;
        w_bind_sub_lbl = NULL;
        memset(w_bind_waves, 0, sizeof(w_bind_waves));
        memset(w_bind_arcs, 0, sizeof(w_bind_arcs));
        w_bind_dot = NULL;
        w_bind_btn = NULL;
        w_bind_btn_lbl = NULL;
    } else if (p == FIGMA_PAGE_FIND) {
        memset(w_find_waves, 0, sizeof(w_find_waves));
        memset(w_find_arcs, 0, sizeof(w_find_arcs));
        w_find_ring = NULL;
        w_find_ring_lbl = NULL;
        w_find_dot = NULL;
        w_find_status_lbl = NULL;
    } else if (p == FIGMA_PAGE_TELEMETRY) {
        w_tel_vp = NULL;
        memset(w_tel_val, 0, sizeof(w_tel_val));
    } else if (p == FIGMA_PAGE_SETTINGS_MENU) {
        w_settings_vp = NULL;
    } else if (p == FIGMA_PAGE_STICK_CAL) {
        memset(w_cal_pct, 0, sizeof(w_cal_pct));
        memset(w_cal_range, 0, sizeof(w_cal_range));
        memset(w_cal_fill, 0, sizeof(w_cal_fill));
        w_cal_dot_l = NULL;
        w_cal_dot_r = NULL;
        w_cal_arm_badge = NULL;
        w_cal_arm_lbl = NULL;
        w_cal_ch6_lbl = NULL;
    } else if (p == FIGMA_PAGE_ABOUT) {
        memset(w_about_vals, 0, sizeof(w_about_vals));
    } else if (p == FIGMA_PAGE_CHARGING) {
        w_chg_arc = NULL;
        w_chg_halo = NULL;
        w_chg_pct_lbl = NULL;
        w_chg_volt_lbl = NULL;
        w_chg_status_lbl = NULL;
        w_chg_status_dot = NULL;
    } else if (p == FIGMA_PAGE_SLEEP_SAVER) {
        w_sleep_card = NULL;
        w_sleep_owl_img = NULL;
        for (int i = 0; i < 3; ++i) { w_sleep_zzz[i] = NULL; w_sleep_happy[i] = NULL; }
        for (int i = 0; i < 2; ++i) w_sleep_sad[i] = NULL;
        for (int i = 0; i < 4; ++i) w_sleep_angry[i] = NULL;
        last_sleep_blink_stage = -1;
        last_sleep_zzz_step = -1;
        last_sleep_mood_tick = -1;
    }
}

static int in_lvgl_handler = 0;
static int deferred_clean_invalidated = 0;
static void f_clean_invalidated_pages(void);

static void f_invalidate_page(unsigned page) {
    if (page < FIGMA_PAGE_COUNT) {
        page_built[page] = 0;
        tyvor_snap_invalidate_page(page);
    }
}

static void f_invalidate_all_pages(void) {
    memset(page_built, 0, sizeof(page_built));
    tyvor_snap_invalidate_all();
    if (in_lvgl_handler) {
        deferred_clean_invalidated = 1;
    } else {
        f_clean_invalidated_pages();
    }
}

static lv_obj_t *f_rect(lv_obj_t *parent, int x, int y, int w, int h,
                        uint32_t bg_hex, lv_opa_t opa, int radius,
                        int border_w, uint32_t border_hex) {
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, SX(x), SY(y));
    lv_obj_set_size(o, SX(w), SY(h));
    lv_obj_set_style_bg_color(o, lv_color_hex(bg_hex), 0);
    lv_obj_set_style_bg_opa(o, opa, 0);
    lv_obj_set_style_radius(o, (radius > 0) ? SX(radius) : 0, 0);
    if (border_w > 0) {
        int nbw = (border_w == 1) ? 2 : SX(border_w);
        lv_obj_set_style_border_width(o, nbw, 0);
        lv_obj_set_style_border_color(o, lv_color_hex(border_hex), 0);
        lv_obj_set_style_border_opa(o, LV_OPA_COVER, 0);
    }
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static lv_obj_t *f_label(lv_obj_t *parent, int x, int y, int w,
                         const char *txt, const lv_font_t *font,
                         uint32_t hex_color, lv_text_align_t align) {
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_pos(l, SX(x), SY(y));
    if (w > 0) {
        lv_obj_set_width(l, SX(w));
        lv_label_set_long_mode(l, LV_LABEL_LONG_CLIP);
    }
    lv_obj_set_style_text_font(l, f_native_font(font), 0);
    lv_obj_set_style_text_color(l, lv_color_hex(hex_color), 0);
    lv_obj_set_style_text_align(l, align, 0);
    lv_label_set_text(l, txt);
    return l;
}

static lv_obj_t *f_icon_centered(lv_obj_t *parent, const char *sym,
                                 const lv_font_t *font, uint32_t hex_color) {
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, f_native_font(font), 0);
    lv_obj_set_style_text_color(l, lv_color_hex(hex_color), 0);
    lv_label_set_text(l, sym);
    lv_obj_center(l);
    return l;
}

/* Official TYVOR Logo (replaces SAOLATEK everywhere) */
static void f_tyvor_logo(lv_obj_t *parent, int x, int y, uint32_t color_hex) {
    lv_obj_t *img = lv_image_create(parent);
    lv_image_set_src(img, &tyvor_ui321_header_compact);
    lv_obj_set_pos(img, SX(x), SY(y));
    lv_obj_set_size(img, (int)tyvor_ui321_header_compact.header.w,
                         (int)tyvor_ui321_header_compact.header.h);
    lv_obj_set_style_image_recolor(img, lv_color_hex(color_hex), 0);
    lv_obj_set_style_image_recolor_opa(img, LV_OPA_COVER, 0);
}

static void f_open_page_dir(unsigned page, int enter_x, int enter_y);
static void f_open_page(unsigned page);

/* Directional animated page switch (used by Back button & Nav buttons) */
static void tyvor_trans_start_animated(unsigned target_page, tyvor_swipe_dir_t dir) {
    target_page %= FIGMA_PAGE_COUNT;
    int ex = 0, ey = 0;
    if (dir == TYVOR_SWIPE_LEFT) ex = SX(260);
    else if (dir == TYVOR_SWIPE_RIGHT) ex = -SX(260);
    else if (dir == TYVOR_SWIPE_UP) ey = SY(200);
    else if (dir == TYVOR_SWIPE_DOWN) ey = -SY(200);
    f_open_page_dir(target_page, ex, ey);
}

static void f_navigate_back(void) {
    last_user_activity_ms = millis();
    sleep_active = 0;

    /* Follow exact Section 3 Reverse Flows:
     *  - Model Selection -> SWIPE_LEFT  -> HOME
     *  - Telemetry       -> SWIPE_RIGHT -> HOME
     *  - Quick Settings  -> SWIPE_UP    -> HOME
     *  - Settings        -> SWIPE_LEFT  -> Quick Settings
     *  - About           -> SWIPE_LEFT  -> Settings
     */
    if (figma_page == FIGMA_PAGE_MODELS) {
        active_non_sleep_page = FIGMA_PAGE_HOME;
        tyvor_trans_start_animated(FIGMA_PAGE_HOME, TYVOR_SWIPE_LEFT);
    } else if (figma_page == FIGMA_PAGE_TELEMETRY) {
        active_non_sleep_page = FIGMA_PAGE_HOME;
        tyvor_trans_start_animated(FIGMA_PAGE_HOME, TYVOR_SWIPE_RIGHT);
    } else if (figma_page == FIGMA_PAGE_QUICKSET_MENU ||
               figma_page == FIGMA_PAGE_QUICK_SETTINGS) {
        active_non_sleep_page = FIGMA_PAGE_HOME;
        tyvor_trans_start_animated(FIGMA_PAGE_HOME, TYVOR_SWIPE_UP);
    } else if (figma_page == FIGMA_PAGE_SETTINGS_MENU) {
        active_non_sleep_page = FIGMA_PAGE_QUICKSET_MENU;
        tyvor_trans_start_animated(FIGMA_PAGE_QUICKSET_MENU, TYVOR_SWIPE_LEFT);
    } else if (figma_page == FIGMA_PAGE_STICK_CAL ||
               figma_page == FIGMA_PAGE_STICK_MODE ||
               figma_page == FIGMA_PAGE_SCR_SAVER ||
               figma_page == FIGMA_PAGE_LANGUAGE ||
               figma_page == FIGMA_PAGE_THR_LOCK ||
               figma_page == FIGMA_PAGE_RESET) {
        os_stick_cal_active = 0;
        active_non_sleep_page = FIGMA_PAGE_SETTINGS_MENU;
        tyvor_trans_start_animated(FIGMA_PAGE_SETTINGS_MENU, TYVOR_SWIPE_LEFT);
    } else if (figma_page == FIGMA_PAGE_ABOUT) {
        active_non_sleep_page = FIGMA_PAGE_SETTINGS_MENU;
        tyvor_trans_start_animated(FIGMA_PAGE_SETTINGS_MENU, TYVOR_SWIPE_LEFT);
    } else if (figma_page == FIGMA_PAGE_TX_POWER ||
               figma_page == FIGMA_PAGE_ELRS_SET ||
               figma_page == FIGMA_PAGE_RF_OUTPUT) {
        active_non_sleep_page = FIGMA_PAGE_QUICKSET_MENU;
        tyvor_trans_start_animated(FIGMA_PAGE_QUICKSET_MENU, TYVOR_SWIPE_LEFT);
    } else if (figma_page == FIGMA_PAGE_MODEL_EDIT) {
        if (os_edit_slot_idx >= 0) {
            os_edit_slot_idx = -1;
            f_invalidate_page(FIGMA_PAGE_MODEL_EDIT);
            f_open_page(FIGMA_PAGE_MODEL_EDIT);
        } else {
            active_non_sleep_page = FIGMA_PAGE_MODELS;
            tyvor_trans_start_animated(FIGMA_PAGE_MODELS, TYVOR_SWIPE_LEFT);
        }
    } else if (figma_page == FIGMA_PAGE_MODEL_LAYOUT) {
        if (os_setup_step > 0) {
            os_setup_step = 0;
            f_invalidate_page(FIGMA_PAGE_MODEL_LAYOUT);
            f_open_page(FIGMA_PAGE_MODEL_LAYOUT);
        } else {
            active_non_sleep_page = FIGMA_PAGE_MODELS;
            tyvor_trans_start_animated(FIGMA_PAGE_MODELS, TYVOR_SWIPE_LEFT);
        }
    } else if (figma_page == FIGMA_PAGE_CH_VIEW ||
               figma_page == FIGMA_PAGE_CHANNELS ||
               figma_page == FIGMA_PAGE_FIND ||
               figma_page == FIGMA_PAGE_BIND) {
        unsigned dest = (nav_return_page < FIGMA_PAGE_SLEEP_SAVER &&
                         nav_return_page != figma_page)
                        ? nav_return_page : FIGMA_PAGE_HOME;
        active_non_sleep_page = dest;
        tyvor_trans_start_animated(dest, TYVOR_SWIPE_LEFT);
    } else {
        active_non_sleep_page = FIGMA_PAGE_HOME;
        tyvor_trans_start_animated(FIGMA_PAGE_HOME, TYVOR_SWIPE_LEFT);
    }
}

static int click_allowed(void) {
    uint64_t now = millis();
    if (touch_is_swiping || g_trans.state != TYVOR_TRANS_IDLE || now < touch_suppress_click_until_ms) {
        return 0;
    }
    last_user_activity_ms = now;
    sleep_active = 0;
    return 1;
}

static void on_back_btn_cb(lv_event_t *e) {
    (void)e;
    if (!click_allowed()) return;
    f_navigate_back();
}

static void on_nav_btn_cb(lv_event_t *e) {
    if (!click_allowed()) return;
    unsigned target = (unsigned)(uintptr_t)lv_event_get_user_data(e);
    unsigned cur = figma_page;
    if (target == cur) return;

    if (target == FIGMA_PAGE_MODELS && cur != FIGMA_PAGE_MODELS) {
        os_viewed_model = os_active_model;
        f_invalidate_page(FIGMA_PAGE_MODELS);
    }
    if (target == FIGMA_PAGE_MODEL_LAYOUT) {
        f_init_model_setup_state();
        f_invalidate_page(FIGMA_PAGE_MODEL_LAYOUT);
    }
    if (target == FIGMA_PAGE_MODEL_EDIT) {
        os_edit_slot_idx = -1;
        f_invalidate_page(FIGMA_PAGE_MODEL_EDIT);
    }
    if (target == FIGMA_PAGE_CH_VIEW || target == FIGMA_PAGE_CHANNELS ||
        target == FIGMA_PAGE_FIND || target == FIGMA_PAGE_BIND) {
        nav_return_page = cur;
        f_invalidate_page(target);
    }

    tyvor_swipe_dir_t dir = TYVOR_SWIPE_RIGHT;
    if (cur == FIGMA_PAGE_HOME) {
        if (target == FIGMA_PAGE_MODELS) dir = TYVOR_SWIPE_RIGHT;
        else if (target == FIGMA_PAGE_TELEMETRY) dir = TYVOR_SWIPE_LEFT;
        else if (target == FIGMA_PAGE_QUICKSET_MENU || target == FIGMA_PAGE_QUICK_SETTINGS) dir = TYVOR_SWIPE_DOWN;
        else dir = TYVOR_SWIPE_RIGHT;
    } else if (cur >= FIGMA_PAGE_QUICKSET_MENU && cur <= FIGMA_PAGE_ABOUT &&
               target >= FIGMA_PAGE_QUICKSET_MENU && target <= FIGMA_PAGE_ABOUT) {
        dir = (target > cur) ? TYVOR_SWIPE_RIGHT : TYVOR_SWIPE_LEFT;
    } else if (target == FIGMA_PAGE_HOME) {
        dir = TYVOR_SWIPE_UP;
    }

    active_non_sleep_page = target;
    tyvor_trans_start_animated(target, dir);
}

static int deferred_open_page = -1;
static int deferred_enter_x = 0;
static int deferred_enter_y = 0;
static int deferred_mod_track_x = 0;

static void f_on_model_rename_done(const char *new_name, void *ud) {
    (void)ud;
    if (tyvor_model_rename(os_viewed_model, new_name) == 0) {
        f_invalidate_all_pages();
        f_open_page(FIGMA_PAGE_MODELS);
    }
}

static void f_sync_models_page_fast(int animate) {
    if (!page_built[FIGMA_PAGE_MODELS] || !w_mod_track) return;
    os_viewed_model = f_clamp_model_idx(os_viewed_model);
    const tyvor_os_model_profile_t *m = &k_os_models[os_viewed_model];
    if (w_mod_title_lbl) {
        char title_buf[48];
        snprintf(title_buf, sizeof(title_buf), "%.11s (%d/%d)", m->tab_name, os_viewed_model + 1, os_model_count);
        lv_label_set_text(w_mod_title_lbl, title_buf);
    }
    int win_s = f_mod_tab_win_start();
    int shown = (os_model_count < 4) ? os_model_count : 4;
    for (int i = 0; i < 4; ++i) {
        int midx = win_s + i;
        if (i >= shown || midx >= os_model_count) {
            if (w_mod_tabs[i]) lv_obj_add_flag(w_mod_tabs[i], LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        int sel = (midx == os_viewed_model);
        if (w_mod_tabs[i]) {
            lv_obj_clear_flag(w_mod_tabs[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_bg_color(w_mod_tabs[i], lv_color_hex(sel ? 0x1D4ED8 : 0xFFFFFF), 0);
            lv_obj_set_style_border_color(w_mod_tabs[i], lv_color_hex(sel ? 0x1D4ED8 : 0x3B82F6), 0);
        }
        if (w_mod_tab_lbls[i]) {
            lv_label_set_text(w_mod_tab_lbls[i], k_os_models[midx].tab_name);
            lv_obj_set_style_text_color(w_mod_tab_lbls[i], lv_color_hex(sel ? 0xFFFFFF : 0x334155), 0);
        }
    }
    /* Keep card borders unchanged during slide to prevent card flash/flicker */
    int cur_x = (int)lv_obj_get_x(w_mod_track);
    int dst_x = f_mod_track_target_x(os_viewed_model);
    if (!animate || cur_x == dst_x) {
        f_animate_mod_track(dst_x, dst_x, 0);
    } else {
        f_animate_mod_track(cur_x, dst_x, 190u);
    }
}

static void f_refresh_models_page_dir(int enter_x) {
    if (page_built[FIGMA_PAGE_MODELS] && w_mod_track) {
        f_sync_models_page_fast(enter_x != 0);
        return;
    }
    f_invalidate_page(FIGMA_PAGE_MODELS);
    if (in_lvgl_handler) {
        deferred_open_page = (int)FIGMA_PAGE_MODELS;
        deferred_enter_x = 0;
        deferred_enter_y = 0;
        deferred_mod_track_x = enter_x;
        return;
    }
    f_ensure_page_built(FIGMA_PAGE_MODELS);
    f_open_page(FIGMA_PAGE_MODELS);
    f_sync_models_page_fast(0);
}

static void f_refresh_models_page(void) {
    f_invalidate_all_pages();
    f_open_page(FIGMA_PAGE_MODELS);
}

static void os_sync_all_to_stm32(void);
static void os_models_save(void);

static void apply_model_profile(int idx) {
    if (idx < 0 || idx >= os_model_count) return;
    os_active_model = idx;
    os_viewed_model = idx;
    /* Sync default power, ELRS rate, THR Lock & Stick Mode for this model */
    uint16_t pmw = k_os_models[idx].default_power_mw;
    for (int i = 0; i < 5; ++i) {
        if (k_power_mw_table[i] == pmw) { os_power_idx = i; break; }
    }
    uint16_t rhz = k_os_models[idx].default_rate_hz;
    for (int i = 0; i < 4; ++i) {
        if (k_elrs_rate_table[i] == rhz) { os_elrs_rate_idx = i; break; }
    }
    os_thr_lock_on = k_os_models[idx].thr_lock ? 1 : 0;
    os_stick_mode = (k_os_models[idx].stick_mode == 1) ? 1 : 2;
    f_invalidate_all_pages();
    if (ui_endpoint.link.ready) {
        os_sync_all_to_stm32();
        ui_endpoint.read_active = 0;
        ui_endpoint.next_read_ms = millis();
    }
}

static void on_model_tab_cb(lv_event_t *e) {
    if (!click_allowed()) return;
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx >= 0 && idx < 4 && idx != os_viewed_model) {
        int dir_x = (idx > os_viewed_model) ? 150 : -150;
        os_viewed_model = idx;
        f_refresh_models_page_dir(dir_x);
    }
}

static void f_populate_modal_mini_preview(lv_obj_t *card, int model_idx);

static void f_sync_model_confirm_modal(int target_idx) {
    if (target_idx < 0 || target_idx >= os_model_count) return;
    os_pending_model = target_idx;
    const tyvor_os_model_profile_t *m = &k_os_models[target_idx];
    if (w_mod_modal_name) {
        char sw_hdr[40];
        snprintf(sw_hdr, sizeof(sw_hdr), "%s %.16s", os_lang_vi ? "Chuyen sang" : "Switch to", m->tab_name);
        lv_label_set_text(w_mod_modal_name, sw_hdr);
    }
    if (w_mod_modal_card) {
        f_populate_modal_mini_preview(w_mod_modal_card, target_idx);
    }
    for (int i = 0; i < 4; ++i) {
        if (!w_mod_modal_pills[i]) continue;
        int sel = (i == target_idx);
        lv_obj_set_style_border_width(w_mod_modal_pills[i], sel ? 2 : 0, 0);
        lv_obj_set_style_border_color(w_mod_modal_pills[i], lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_opa(w_mod_modal_pills[i], sel ? LV_OPA_COVER : 185, 0);
    }
}

static void f_open_model_confirm_modal(int target_idx) {
    if (!w_mod_confirm_overlay) return;
    f_sync_model_confirm_modal(target_idx);
    os_model_modal_open = 1;
    lv_obj_clear_flag(w_mod_confirm_overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(w_mod_confirm_overlay);
    lv_obj_invalidate(oxbot_ui.root);
}

static void on_model_activate_cb(lv_event_t *e) {
    (void)e;
    if (!click_allowed()) return;
    f_open_model_confirm_modal(os_viewed_model);
}

static void on_model_pill_cb(lv_event_t *e) {
    if (!click_allowed()) return;
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx >= 0 && idx < 4) {
        f_sync_model_confirm_modal(idx);
    }
}

static void f_close_model_confirm_modal(void) {
    os_model_modal_open = 0;
    if (w_mod_confirm_overlay) {
        lv_obj_add_flag(w_mod_confirm_overlay, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_invalidate(oxbot_ui.root);
}

static void f_confirm_switch_model(void) {
    f_close_model_confirm_modal();
    apply_model_profile(os_pending_model);
    esp_send_ext_model_cfg(os_active_model);
    os_config_save();
    active_non_sleep_page = FIGMA_PAGE_HOME;
    f_open_page(FIGMA_PAGE_HOME);
}

static void on_model_confirm_cancel_cb(lv_event_t *e) {
    (void)e;
    if (!click_allowed()) return;
    f_close_model_confirm_modal();
}

static void on_model_confirm_switch_cb(lv_event_t *e) {
    (void)e;
    if (!click_allowed()) return;
    f_confirm_switch_model();
}

static void on_model_next_peek_cb(lv_event_t *e) {
    (void)e;
    if (!click_allowed()) return;
    os_viewed_model = (os_viewed_model + 1) % 4;
    f_refresh_models_page_dir(150);
}

static void on_model_reset_cb(lv_event_t *e) {
    (void)e;
    if (!click_allowed()) return;
    k_os_models[os_viewed_model] = k_os_models_default[os_viewed_model];
    os_models_save();
    for (int i = 0; i < 4; ++i) {
        gimbal_min_cal[i] = 350;
        gimbal_max_cal[i] = 3745;
    }
    apply_model_profile(os_viewed_model);
    f_refresh_models_page();
}

static void f_draw_cru_rover_icon(lv_obj_t *parent, int cx, int by, uint32_t col) {
    /* Modern sleek 4-wheel / tracked Cruiser Rover silhouette */
    (void)f_rect(parent, cx - 1,  by,      2,  4, col,      LV_OPA_COVER, 1, 0, 0);
    (void)f_rect(parent, cx - 6,  by + 3, 12, 11, col,      LV_OPA_COVER, 3, 0, 0);
    (void)f_rect(parent, cx - 4,  by + 5,  8,  3, 0x163152, LV_OPA_COVER, 1, 0, 0);
    (void)f_rect(parent, cx - 10, by + 3,  3,  5, col,      LV_OPA_COVER, 1, 0, 0);
    (void)f_rect(parent, cx + 7,  by + 3,  3,  5, col,      LV_OPA_COVER, 1, 0, 0);
    (void)f_rect(parent, cx - 10, by + 9,  3,  5, col,      LV_OPA_COVER, 1, 0, 0);
    (void)f_rect(parent, cx + 7,  by + 9,  3,  5, col,      LV_OPA_COVER, 1, 0, 0);
}

static void f_draw_quad_drone_icon(lv_obj_t *parent, int cx, int by, uint32_t col) {
    /* Modern sleek X-Quadcopter icon: 4 rotor rings + cross arms + center hub */
    (void)f_rect(parent, cx - 9, by + 1,  6, 6, col, LV_OPA_TRANSP, 3, 2, col);
    (void)f_rect(parent, cx + 3, by + 1,  6, 6, col, LV_OPA_TRANSP, 3, 2, col);
    (void)f_rect(parent, cx - 9, by + 10, 6, 6, col, LV_OPA_TRANSP, 3, 2, col);
    (void)f_rect(parent, cx + 3, by + 10, 6, 6, col, LV_OPA_TRANSP, 3, 2, col);
    (void)f_rect(parent, cx - 5, by + 7, 10, 3, col, LV_OPA_COVER,  1, 0, 0);
    (void)f_rect(parent, cx - 2, by + 5,  4, 7, col, LV_OPA_COVER,  2, 0, 0);
}

static void f_draw_figma_plane_icon(lv_obj_t *parent, int cx, int by, uint32_t col) {
    /* Modern swept-wing Fixed-Wing Jet silhouette */
    (void)f_rect(parent, cx - 1,  by,      3, 15, col, LV_OPA_COVER, 1, 0, 0);
    (void)f_rect(parent, cx - 2,  by + 2,  5,  9, col, LV_OPA_COVER, 2, 0, 0);
    (void)f_rect(parent, cx - 9,  by + 6, 19,  3, col, LV_OPA_COVER, 1, 0, 0);
    (void)f_rect(parent, cx - 6,  by + 5, 13,  2, col, LV_OPA_COVER, 1, 0, 0);
    (void)f_rect(parent, cx - 5,  by + 12, 11, 2, col, LV_OPA_COVER, 1, 0, 0);
}

static const char *f_get_figma_disarmed_text(int model_idx) {
    if (os_lang_vi) return "Chua Arm";
    switch (model_idx & 3) {
    case 0:  return "No Arm";
    case 1:  return "Disabled Arming";
    case 2:  return "Arming Disabled";
    default: return "Arming Disable";
    }
}

static const char *f_get_figma_nosig_text(int model_idx) {
    if (os_lang_vi) return "Mat song RX";
    return ((model_idx & 3) == 0) ? "No Signal" : "NO RX Signal";
}

/* Shared Figma Top Status Bar: TYVOR Logo + Dynamic Power + BT + 4 Signal Bars + Battery */
static void f_build_top_header(lv_obj_t *parent, int with_back_btn, const char *section_title) {
    unsigned p = (g_building_page < FIGMA_PAGE_COUNT) ? g_building_page : 0;
    int logo_x = 18;
    if (with_back_btn) {
        lv_obj_t *back = f_rect(parent, 4, 2, 38, 24, 0xFFFFFF, LV_OPA_COVER, 7, 1, 0x3B82F6);
        f_icon_centered(back, LV_SYMBOL_LEFT, &lv_font_montserrat_14, 0x0F2D5C);
        lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_ext_click_area(back, 16);
        lv_obj_add_event_cb(back, on_back_btn_cb, LV_EVENT_CLICKED, NULL);
        if (section_title && section_title[0]) {
            /* Sub-pages with a title: omit TYVOR logo so title + power/BT/signal/bat% never overlap */
            lv_obj_t *tl = f_label(parent, 46, 6, 102, section_title,
                                   &lv_font_montserrat_14, 0x0F2D5C, LV_TEXT_ALIGN_LEFT);
            lv_label_set_long_mode(tl, LV_LABEL_LONG_CLIP);
        } else {
            logo_x = 46;
            f_tyvor_logo(parent, logo_x, 5, 0x0F2D5C);
        }
    } else if (section_title && section_title[0]) {
        /* Sub-pages without '<' button (Telemetry, Find, Bind): clean title flush-left */
        lv_obj_t *tl = f_label(parent, 14, 6, 134, section_title,
                               &lv_font_montserrat_14, 0x0F2D5C, LV_TEXT_ALIGN_LEFT);
        lv_label_set_long_mode(tl, LV_LABEL_LONG_CLIP);
    } else {
        /* Figma Home Status Bar: Brand Logo on top-left */
        f_tyvor_logo(parent, 18, 5, 0x0F2D5C);
    }

    char pbuf[16];
    if (!os_rf_output_on) {
        snprintf(pbuf, sizeof(pbuf), "0 mW");
    } else {
        snprintf(pbuf, sizeof(pbuf), "%u mW", (unsigned)k_power_mw_table[os_power_idx]);
    }
    /* Non-overlapping right-aligned status cluster:
     * Power (148..200) | BT (204..216) | 4 Signal Bars (220..235) | Bat % (238..276) | Bat Icon (280..304) */
    w_hdr_power_lbl[p] = f_label(parent, 148, 6, 52, pbuf,
                                 &lv_font_montserrat_12,
                                 0x020617, LV_TEXT_ALIGN_RIGHT);
    f_label(parent, 204, 6, 12, LV_SYMBOL_BLUETOOTH, &lv_font_montserrat_12,
            os_bt_enabled ? 0x0284C7 : 0x94A3B8, LV_TEXT_ALIGN_CENTER);

    /* 4 Signal Bars + x indicator */
    for (int i = 0; i < 4; ++i) {
        int bh = 4 + i * 3;
        w_hdr_sig_bars[p][i] = f_rect(parent, 220 + i * 4, 18 - bh, 3, bh,
                                      0x94A3B8, LV_OPA_COVER, 1, 0, 0);
    }
    w_hdr_sig_x[p] = f_label(parent, 217, 3, 10, "x", &lv_font_montserrat_12, 0x475569, LV_TEXT_ALIGN_LEFT);

    /* TX Battery % + Icon (Tap top-right to open Quick Settings) */
    w_hdr_bat_pct[p] = f_label(parent, 238, 6, 38, "--%",
                               &lv_font_montserrat_12, 0x0F172A, LV_TEXT_ALIGN_RIGHT);
    lv_obj_t *bat_body = f_rect(parent, 280, 6, 22, 12, 0xFFFFFF, LV_OPA_COVER, 3, 1, 0x334155);
    (void)f_rect(parent, 302, 9, 2, 6, 0x334155, LV_OPA_COVER, 1, 0, 0);
    w_hdr_bat_fill[p] = f_rect(bat_body, 2, 2, 14, 6, 0x16A34A, LV_OPA_COVER, 1, 0, 0);
    lv_obj_add_flag(bat_body, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(bat_body, 10);
    lv_obj_add_event_cb(bat_body, on_nav_btn_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)FIGMA_PAGE_QUICK_SETTINGS);
}

/* Shared 3-Tab Menu Header for Row 1: Floating transparent text, active tab centered directly on background */
static void f_build_menu_row_header(lv_obj_t *parent, unsigned current_page) {
    const char *tab_titles[3] = {
        os_lang_vi ? "Nhanh" : "QuickSet",
        os_lang_vi ? "Cai dat" : "Settings",
        os_lang_vi ? "Thong tin" : "About"
    };
    static const unsigned tab_pages[3] = {
        FIGMA_PAGE_QUICKSET_MENU,
        FIGMA_PAGE_SETTINGS_MENU,
        FIGMA_PAGE_ABOUT
    };
    int cur = (current_page == FIGMA_PAGE_QUICKSET_MENU) ? 0
              : ((current_page == FIGMA_PAGE_SETTINGS_MENU) ? 1 : 2);

    /* Centered Active Title (bold, crisp dark navy + subtle 24x2 blue indicator underline) */
    f_label(parent, 108, 7, 104, tab_titles[cur], &lv_font_montserrat_14, 0x0F2D5C, LV_TEXT_ALIGN_CENTER);
    (void)f_rect(parent, 148, 26, 24, 2, 0x1D4ED8, LV_OPA_COVER, 1, 0, 0);

    /* Left Neighbor Tab (floating subtle text, zero box/border) */
    if (cur > 0) {
        lv_obj_t *lbtn = f_rect(parent, 14, 4, 92, 24, 0xFFFFFF, LV_OPA_TRANSP, 0, 0, 0);
        lv_obj_t *llbl = f_label(lbtn, 0, 5, 92, tab_titles[cur - 1], &lv_font_montserrat_12, 0x475569, LV_TEXT_ALIGN_RIGHT);
        lv_obj_set_style_text_opa(llbl, 185, 0);
        lv_obj_add_flag(lbtn, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(lbtn, on_nav_btn_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)tab_pages[cur - 1]);
    }
    /* Right Neighbor Tab (floating subtle text, zero box/border) */
    if (cur < 2) {
        lv_obj_t *rbtn = f_rect(parent, 214, 4, 92, 24, 0xFFFFFF, LV_OPA_TRANSP, 0, 0, 0);
        lv_obj_t *rlbl = f_label(rbtn, 0, 5, 92, tab_titles[cur + 1], &lv_font_montserrat_12, 0x475569, LV_TEXT_ALIGN_LEFT);
        lv_obj_set_style_text_opa(rlbl, 185, 0);
        lv_obj_add_flag(rbtn, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(rbtn, on_nav_btn_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)tab_pages[cur + 1]);
    }
}

/* ============================================================================
 * REUSABLE HOME WIDGET RENDERER (Figma 1:2, 2007:2206, 2007:2323, 2007:2440)
 * ========================================================================== */
static lv_obj_t *f_render_home_widget_slot(lv_obj_t *p, int x, int y, int w, int h,
                                           uint8_t widget_id, uint8_t color_id, int model_idx,
                                           int is_live, uint32_t border_col, int border_w) {
    const tyvor_os_model_profile_t *m = &k_os_models[f_clamp_model_idx(model_idx)];
    static const uint32_t aux_bar_cols[4] = {0xF97316, 0x38BDF8, 0xEF4444, 0x818CF8};
    static const uint32_t pal_cols[4] = {0xEAB308, 0x38BDF8, 0xD946EF, 0xF8FAFC};
    uint32_t accent = pal_cols[color_id & 3u];
    uint32_t bg_col = (color_id == 3u && (widget_id == TYVOR_WIDGET_VOLT || widget_id == TYVOR_WIDGET_MODE))
                      ? 0xFEE2E2 : 0xFFFFFF;
    lv_obj_t *card = f_rect(p, x, y, w, h, bg_col, LV_OPA_COVER, 11, border_w, border_col);

    switch (widget_id) {
    case TYVOR_WIDGET_VOLT: {
        /* Figma battery-widget: Bold Voltage on top + Green Pill Progress Bar + Green LiPo Pack Icon */
        uint32_t vbar_c = (color_id == 0u) ? 0x16A34A : ((color_id == 1u) ? 0x0284C7 : 0xDC2626);
        uint32_t trk_c  = (color_id == 0u) ? 0xCBD5E1 : 0xE2E8F0;
        const char *v_str = is_live ? (((model_idx & 3) == 0) ? "19.00 V" : "0.00V") : m->volt_str;
        lv_obj_t *vl = f_label(card, 2, (h >= 74) ? 8 : 4, w - 4, v_str,
                               &lv_font_montserrat_14, 0x020617, LV_TEXT_ALIGN_CENTER);

        int bar_w = w - 14;
        if (bar_w < 24) bar_w = 24;
        int bar_y = (h >= 74) ? 31 : 22;
        lv_obj_t *trk = f_rect(card, (w - bar_w) / 2, bar_y, bar_w, 6, trk_c, LV_OPA_COVER, 3, 0, 0);
        lv_obj_t *fill = f_rect(trk, 0, 0, (bar_w * 36) / 100, 6, vbar_c, LV_OPA_COVER, 3, 0, 0);

        int bx = (w - 22) / 2;
        int by = h - ((h >= 74) ? 23 : 18);
        (void)f_rect(card, bx + 3,  by - 3, 4, 3, vbar_c, LV_OPA_COVER, 1, 0, 0);
        (void)f_rect(card, bx + 15, by - 3, 4, 3, vbar_c, LV_OPA_COVER, 1, 0, 0);
        lv_obj_t *bbody = f_rect(card, bx, by, 22, 13, vbar_c, LV_OPA_COVER, 3, 0, 0);
        (void)f_rect(bbody, 7, 3, 8, 6, 0xFFFFFF, LV_OPA_COVER, 1, 0, 0);
        if (is_live) {
            w_home_volt_lbl = vl;
            w_home_bat_bar = fill;
            lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(card, on_nav_btn_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)FIGMA_PAGE_TELEMETRY);
        }
        break;
    }
    case TYVOR_WIDGET_ALT: {
        f_label(card, 2, 6, w - 4, os_lang_vi ? "DO CAO" : "ALT",
                &lv_font_montserrat_12, 0x94A3B8, LV_TEXT_ALIGN_CENTER);
        lv_obj_t *al = f_label(card, 2, (h >= 74) ? 26 : 21, w - 4, "--m",
                               &lv_font_montserrat_20, accent, LV_TEXT_ALIGN_CENTER);
        f_label(card, 2, h - 18, w - 4, "GPS/BARO", &lv_font_montserrat_12, 0x64748B, LV_TEXT_ALIGN_CENTER);
        if (is_live) {
            w_home_alt_lbl = al;
            lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(card, on_nav_btn_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)FIGMA_PAGE_TELEMETRY);
        }
        break;
    }
    case TYVOR_WIDGET_SAT: {
        /* Figma GPS Ring Widget: Open-bottom blue arc on CRU (1:2), Full cyan ring on QUAD/FIXED/VTAIL */
        uint32_t arc_c = (color_id == 2u) ? 0xC084FC : ((color_id == 3u) ? 0x22C55E :
                         (((model_idx & 3) == 0) ? 0x7FB8F6 : 0x38BDF8));
        int min_d = (h < w) ? h : w;
        int arc_sz = min_d - 10;
        if (arc_sz > 54) arc_sz = 54;
        if (arc_sz < 36) arc_sz = 36;
        int ax = (w - arc_sz) / 2;
        int ay = (h - arc_sz) / 2;

        if ((model_idx & 3) == 0 && color_id <= 1u) {
            lv_obj_t *arc = lv_arc_create(card);
            lv_obj_set_size(arc, SX(arc_sz), SY(arc_sz));
            lv_obj_set_pos(arc, SX(ax), SY(ay));
            lv_arc_set_rotation(arc, 135);
            lv_arc_set_bg_angles(arc, 0, 270);
            lv_arc_set_range(arc, 0, 100);
            lv_arc_set_value(arc, 100);
            lv_obj_remove_style(arc, NULL, LV_PART_KNOB);
            lv_obj_clear_flag(arc, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_style_arc_width(arc, 7, LV_PART_MAIN);
            lv_obj_set_style_arc_width(arc, 7, LV_PART_INDICATOR);
            lv_obj_set_style_arc_color(arc, lv_color_hex(0xCBD5E1), LV_PART_MAIN);
            lv_obj_set_style_arc_color(arc, lv_color_hex(0x0284C7), LV_PART_INDICATOR);
            lv_obj_t *gl = f_label(card, 2, ay + (arc_sz / 2) - 10, w - 4,
                                   is_live ? "0" : "12",
                                   &lv_font_montserrat_14, is_live ? 0xDC2626 : 0x0284C7, LV_TEXT_ALIGN_CENTER);
            f_label(card, 2, ay + arc_sz - 14, w - 4, "GPS", &lv_font_montserrat_12, 0x020617, LV_TEXT_ALIGN_CENTER);
            if (is_live) {
                w_home_gps_arc = arc;
                w_home_gps_val = gl;
            }
        } else {
            (void)f_rect(card, ax, ay, arc_sz, arc_sz, 0xEFF6FF, LV_OPA_COVER, arc_sz / 2, 3, 0x0284C7);
            lv_obj_t *gl = f_label(card, 2, ay + (arc_sz / 2) - 14, w - 4,
                                   is_live ? "0" : "12",
                                   &lv_font_montserrat_14, is_live ? 0xDC2626 : 0x0284C7, LV_TEXT_ALIGN_CENTER);
            f_label(card, 2, ay + (arc_sz / 2) + 3, w - 4, "GPS", &lv_font_montserrat_12, 0x020617, LV_TEXT_ALIGN_CENTER);
            if (is_live) {
                w_home_gps_arc = NULL;
                w_home_gps_val = gl;
            }
        }
        if (is_live) {
            lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(card, on_nav_btn_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)FIGMA_PAGE_TELEMETRY);
        }
        break;
    }
    case TYVOR_WIDGET_AUX58:
    case TYVOR_WIDGET_CH14: {
        /* Figma 2007:2323 (FIXED Channels 5-8) & 2007:2440 (V-TAIL Mode + Mini Channels 5-8): 4 Vertical Columns */
        int base_ch = (widget_id == TYVOR_WIDGET_CH14) ? 1 : 5;
        int is_vtail_center = ((model_idx & 3) == 3 && w <= 60 && widget_id == TYVOR_WIDGET_AUX58);
        int num_y = 18;
        int tr_y  = 32;
        int tr_h  = h - 48;
        if (is_vtail_center) {
            f_label(card, 2, 2, w - 4, "MODE", &lv_font_montserrat_12, 0x94A3B8, LV_TEXT_ALIGN_CENTER);
            lv_obj_t *ml = f_label(card, 2, 13, w - 4, is_live ? "---" : m->mode_name,
                                   &lv_font_montserrat_12, 0xF59E0B, LV_TEXT_ALIGN_CENTER);
            if (is_live) w_home_mode_lbl = ml;
            num_y = 26;
            tr_y  = 39;
            tr_h  = h - 54;
        } else {
            f_label(card, 2, 4, w - 4, (base_ch == 1) ? "CH 1 - 4" : "CH 5 - 8",
                    &lv_font_montserrat_12, 0x94A3B8, LV_TEXT_ALIGN_CENTER);
        }
        if (tr_h < 14) tr_h = 14;
        int col_step = (w - 8) / 4;
        int x0 = (w - (col_step * 3)) / 2;
        for (int i = 0; i < 4; ++i) {
            int cx = x0 + i * col_step;
            char ch_id[4];
            snprintf(ch_id, sizeof(ch_id), "%d", base_ch + i);
            f_label(card, cx - 6, num_y, 12, ch_id, &lv_font_montserrat_12, 0x475569, LV_TEXT_ALIGN_CENTER);
            lv_obj_t *tr = f_rect(card, cx - 2, tr_y, 4, tr_h, 0xCBD5E1, LV_OPA_COVER, 2, 0, 0);
            int pill_h = (tr_h >= 20) ? 9 : 7;
            lv_obj_t *bar = f_rect(tr, 0, tr_h - pill_h, 4, pill_h, aux_bar_cols[i], LV_OPA_COVER, 2, 0, 0);
            if (is_live && widget_id == TYVOR_WIDGET_AUX58) {
                w_home_aux_bar[i] = bar;
                w_home_aux_lbl[i] = NULL;
            }
        }
        lv_obj_t *sum_lbl = f_label(card, 2, h - 14, w - 4, "-100%",
                                    &lv_font_montserrat_12, 0x020617, LV_TEXT_ALIGN_CENTER);
        if (is_live && widget_id == TYVOR_WIDGET_AUX58) {
            w_home_aux_lbl[0] = sum_lbl;
        }
        if (is_live) {
            lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(card, on_nav_btn_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)FIGMA_PAGE_CH_VIEW);
        }
        break;
    }
    case TYVOR_WIDGET_L_STICK:
    case TYVOR_WIDGET_R_STICK: {
        /* Figma 2007:2440 V-Tail Gimbal Left / Right: Title + Crosshair Circle + Yellow/Magenta Dot + T/R or E/A */
        int is_r = (widget_id == TYVOR_WIDGET_R_STICK);
        uint32_t dot_col = (color_id == 0u && !is_r) ? 0xEAB308 :
                           ((color_id == 2u || is_r) ? 0xD946EF : accent);
        f_label(card, 1, 3, w - 2, is_r ? "GIMBAL R" : "GIMBAL L",
                &lv_font_montserrat_12, 0x94A3B8, LV_TEXT_ALIGN_CENTER);
        int max_r = ((h - 30) < (w - 8)) ? (h - 30) : (w - 8);
        if (max_r > 44) max_r = 44;
        if (max_r < 28) max_r = 28;
        int rx = (w - max_r) / 2;
        int ry = 16 + ((h - 30) - max_r) / 2;
        lv_obj_t *ring = f_rect(card, rx, ry, max_r, max_r, 0xEFF6FF, LV_OPA_COVER, max_r / 2, 1, 0x3B82F6);
        (void)f_rect(ring, max_r / 2 - 1, 2, 1, max_r - 4, 0xCBD5E1, LV_OPA_COVER, 0, 0, 0);
        (void)f_rect(ring, 2, max_r / 2 - 1, max_r - 4, 1, 0xCBD5E1, LV_OPA_COVER, 0, 0, 0);
        int dot_sz = (max_r >= 38) ? 10 : 8;
        lv_obj_t *dot = f_rect(ring, (max_r - dot_sz) / 2, (max_r - dot_sz) / 2, dot_sz, dot_sz,
                               dot_col, LV_OPA_COVER, dot_sz / 2, 0, 0);
        f_label(card, 1, h - 14, w - 2, is_r ? "E / A" : "T / R",
                &lv_font_montserrat_12, 0x475569, LV_TEXT_ALIGN_CENTER);
        if (is_live) {
            w_home_gimbal_dot[is_r ? 1 : 0] = dot;
            lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(card, on_nav_btn_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)FIGMA_PAGE_CH_VIEW);
        }
        break;
    }
    case TYVOR_WIDGET_MODE: {
        /* Flight Mode card: compact header ("MODE"/"CHE DO") so it never overflows card borders + real FC CRSF 0x21 mode */
        const char *m_hdr = os_lang_vi ? "CHE DO" : "MODE";
        f_label(card, 4, (h >= 74) ? 7 : 4, w - 8, m_hdr, &lv_font_montserrat_12, 0x475569, LV_TEXT_ALIGN_CENTER);
        const char *m_txt = is_live
            ? get_drone_flight_mode_name(&ui_endpoint.state.snapshot, ui_endpoint.state.valid, model_idx)
            : m->mode_name;
        uint32_t mc = get_drone_flight_mode_color(m_txt);
        const lv_font_t *mf = (strlen(m_txt) >= 7 || w < 80) ? &lv_font_montserrat_12 : &lv_font_montserrat_14;
        lv_obj_t *ml = f_label(card, 4, (h >= 74) ? 27 : 20, w - 8, m_txt,
                               mf, mc, LV_TEXT_ALIGN_CENTER);
        lv_label_set_long_mode(ml, LV_LABEL_LONG_CLIP);
        int iy = h - ((h >= 74) ? 23 : 19);
        if ((model_idx & 3) == 0) {
            f_draw_cru_rover_icon(card, w / 2, iy, 0x0F2D5C);
        } else if ((model_idx & 3) == 1) {
            f_draw_quad_drone_icon(card, w / 2, iy, 0x0284C7);
        } else {
            f_draw_figma_plane_icon(card, w / 2, iy, 0x0284C7);
        }
        if (is_live) {
            /* Flight Mode card is display-only (FC CRSF 0x21 flight mode, not model selector) */
            w_home_mode_lbl = ml;
        }
        break;
    }
    case TYVOR_WIDGET_TIMER: {
        uint32_t rc = (color_id == 0u) ? 0xEA580C : ((color_id == 2u) ? 0x9333EA : 0x1D4ED8);
        int rsz = ((h < w ? h : w) - 14);
        if (rsz > 64) rsz = 64;
        if (rsz < 42) rsz = 42;
        (void)f_rect(card, (w - rsz) / 2, (h - rsz) / 2, rsz, rsz, 0xEFF6FF, LV_OPA_COVER, rsz / 2, 4, rc);
        f_label(card, 2, h / 2 - 8, w - 4, "00:00", &lv_font_montserrat_14, 0x020617, LV_TEXT_ALIGN_CENTER);
        if (is_live) {
            lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(card, on_nav_btn_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)FIGMA_PAGE_CH_VIEW);
        }
        break;
    }
    case TYVOR_WIDGET_ATTITUDE: {
        lv_obj_t *comp = f_rect(card, 8, 5, w - 16, 20, 0xEFF6FF, LV_OPA_COVER, 8, 1, 0x3B82F6);
        lv_obj_t *be = f_rect(comp, 4, 2, 16, 16, 0x1D4ED8, LV_OPA_COVER, 8, 0, 0);
        f_label(be, 0, 1, 16, "E", &lv_font_montserrat_12, 0xFFFFFF, LV_TEXT_ALIGN_CENTER);
        f_label(comp, 24, 3, w - 64, "345   360   0   15   30", &lv_font_montserrat_12, 0x475569, LV_TEXT_ALIGN_CENTER);
        (void)f_rect(comp, (w - 16) / 2 - 2, 1, 4, 4, 0xDC2626, LV_OPA_COVER, 2, 0, 0);
        lv_obj_t *bs = f_rect(comp, w - 36, 2, 16, 16, 0x1D4ED8, LV_OPA_COVER, 8, 0, 0);
        f_label(bs, 0, 1, 16, "S", &lv_font_montserrat_12, 0xFFFFFF, LV_TEXT_ALIGN_CENTER);

        int hy = 28 + (h - 32) / 2;
        f_label(card, 8, 28, w - 16, "45   30   15   0   15   30   45", &lv_font_montserrat_12, 0x475569, LV_TEXT_ALIGN_CENTER);
        (void)f_rect(card, w / 2 - 44, hy + 4, 88, 2, 0xDC2626, LV_OPA_COVER, 1, 0, 0);
        (void)f_rect(card, w / 2 - 5, hy + 1, 10, 8, 0xDC2626, LV_OPA_TRANSP, 4, 2, 0xDC2626);
        if (is_live) {
            lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(card, on_nav_btn_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)FIGMA_PAGE_TELEMETRY);
        }
        break;
    }
    case TYVOR_WIDGET_CH16: {
        int col_w = (w - 20) / 2;
        int row_h = (h - 10) / 3;
        static const uint32_t c16_cols[6] = {0x1D4ED8, 0x0284C7, 0xEF4444, 0x1D4ED8, 0x16A34A, 0x9333EA};
        for (int i = 0; i < 6; ++i) {
            int cc = i % 2;
            int rr = i / 2;
            int cx = 8 + cc * (col_w + 4);
            int cy = 5 + rr * row_h;
            char cname[8];
            snprintf(cname, sizeof(cname), "CH%d", i + 1);
            f_label(card, cx, cy, 32, cname, &lv_font_montserrat_12, 0x475569, LV_TEXT_ALIGN_LEFT);
            lv_obj_t *tr = f_rect(card, cx + 34, cy + 5, col_w - 68, 5, 0xCBD5E1, LV_OPA_COVER, 2, 0, 0);
            (void)f_rect(tr, 0, 0, (col_w - 68) / 2, 5, c16_cols[i], LV_OPA_COVER, 2, 0, 0);
            f_label(card, cx + col_w - 32, cy, 32, "0%", &lv_font_montserrat_12, 0x020617, LV_TEXT_ALIGN_RIGHT);
        }
        if (is_live) {
            lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(card, on_nav_btn_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)FIGMA_PAGE_CH_VIEW);
        }
        break;
    }
    case TYVOR_WIDGET_ARM:
    default: {
        f_label(card, 2, 8, w - 4, "ARM", &lv_font_montserrat_12, 0x94A3B8, LV_TEXT_ALIGN_CENTER);
        f_label(card, 2, (h >= 74) ? 28 : 22, w - 4, os_lang_vi ? "SAN SANG" : "Ready",
                &lv_font_montserrat_14, 0x22C55E, LV_TEXT_ALIGN_CENTER);
        break;
    }
    }
    return card;
}

static lv_obj_t *f_render_flight_hud_card(lv_obj_t *p, int x, int y, int w, int h,
                                          int model_idx, uint8_t hs, int is_live,
                                          uint32_t border_col, int border_w) {
    const tyvor_os_model_profile_t *m = &k_os_models[f_clamp_model_idx(model_idx)];
    uint32_t hud_bg = (hs == 1u) ? 0xFEE2E2 : ((hs == 2u) ? 0xDCFCE7 : 0xFFFFFF);
    lv_obj_t *hud = f_rect(p, x, y, w, h, hud_bg, LV_OPA_COVER, 14, border_w, border_col);

    /* Top-Center Sculpted Arming Recess Notch (Pixel-centered dot + label for any string) */
    int notch_w = 154;
    lv_obj_t *top_notch = f_rect(hud, (w - notch_w) / 2, -2, notch_w, 22, 0xB4D4F7, LV_OPA_COVER, 9, 0, 0);
    const char *arm_txt = f_get_figma_disarmed_text(model_idx);
    lv_point_t arm_sz;
    lv_text_get_size(&arm_sz, arm_txt, &lv_font_montserrat_12, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    int total_arm_w = 14 + 5 + (int)arm_sz.x;
    int dot_x = (notch_w - total_arm_w) / 2;
    if (dot_x < 6) dot_x = 6;
    lv_obj_t *arm_dot = f_rect(top_notch, dot_x, 4, 14, 14, 0xDC2626, LV_OPA_COVER, 7, 0, 0);
    lv_obj_t *arm_ico = f_label(arm_dot, 0, 0, 14, LV_SYMBOL_CLOSE, &lv_font_montserrat_12, 0xFFFFFF, LV_TEXT_ALIGN_CENTER);
    lv_obj_t *arm_lbl = f_label(top_notch, dot_x + 19, 3, notch_w - (dot_x + 21),
                                arm_txt,
                                &lv_font_montserrat_12, 0xDC2626, LV_TEXT_ALIGN_LEFT);

    /* Giant Centered Timer: 00:00 */
    int ty = (h - 32) / 2 - 2;
    lv_obj_t *tmr_lbl = f_label(hud, 58, ty, w - 116, "00:00",
                                &lv_font_montserrat_28, 0x020617, LV_TEXT_ALIGN_CENTER);

    /* Bottom-Center Sculpted Signal Cutout: No Signal / NO RX Signal */
    int bot_w = 154;
    lv_obj_t *bot_notch = f_rect(hud, (w - bot_w) / 2, h - 22, bot_w, 24, 0xB4D4F7, LV_OPA_COVER, 9, 0, 0);
    lv_obj_t *sig_lbl = f_label(bot_notch, 2, 4, bot_w - 4,
                                f_get_figma_nosig_text(model_idx),
                                &lv_font_montserrat_12, 0xEA580C, LV_TEXT_ALIGN_CENTER);

    if (is_live) {
        w_home_hero_card = hud;
        w_home_arm_bar = NULL;
        w_home_arm_dot = arm_dot;
        w_home_arm_ico = arm_ico;
        w_home_arm_lbl = arm_lbl;
        w_home_timer_lbl = tmr_lbl;
        w_home_sig_lbl = sig_lbl;
        w_home_find_zone = NULL;
        w_home_bind_zone = NULL;

        lv_obj_t *mid_hit = f_rect(hud, 66, 20, w - 132, h - 40, 0x000000, LV_OPA_TRANSP, 0, 0, 0);
        lv_obj_add_flag(mid_hit, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(mid_hit, on_nav_btn_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)FIGMA_PAGE_CH_VIEW);
    }

    /* Left "Find" & Right "Bind" Icon Columns inside HUD (Figma 1:2..2007:2440) */
    if (m->show_actions) {
        int iy = (h >= 96) ? 24 : 10;
        int bh = (h >= 96) ? 38 : 32;

        /* Left Column: Clean Centered GPS / Location Pin Icon + "Find" */
        uint32_t find_col = (is_live && os_finder_active) ? 0x16A34A : 0x1D4ED8;
        lv_obj_t *s_zone = f_rect(hud, 8, iy, 54, h - iy - 4, 0x000000, LV_OPA_TRANSP, 8, 0, 0);
        lv_obj_t *s_box = f_rect(s_zone, 8, 0, 38, bh, find_col, LV_OPA_COVER, 10, 0, 0);
        lv_obj_clear_flag(s_box, LV_OBJ_FLAG_CLICKABLE);
        /* Crisp centered FontAwesome GPS / Location Pin glyph inside 38x38 box */
        f_icon_centered(s_box, LV_SYMBOL_GPS, &lv_font_montserrat_20, 0xFFFFFF);
        f_label(s_zone, 0, bh + 3, 54, os_lang_vi ? "Tim" : "Find",
                &lv_font_montserrat_12, 0x020617, LV_TEXT_ALIGN_CENTER);
        if (is_live) {
            w_home_find_zone = s_zone;
            lv_obj_add_flag(s_zone, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_ext_click_area(s_zone, 10);
            lv_obj_add_event_cb(s_zone, on_nav_btn_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)FIGMA_PAGE_FIND);
        }

        /* Right Column: Precision Dual-Wave )) (( Icon + "Bind" */
        lv_obj_t *b_zone = f_rect(hud, w - 62, iy, 54, h - iy - 4, 0x000000, LV_OPA_TRANSP, 8, 0, 0);
        lv_obj_t *b_box = f_rect(b_zone, 8, 0, 38, bh,
                                 (is_live && os_bind_active) ? 0xEA580C : 0x1D4ED8,
                                 LV_OPA_COVER, 10, 0, 0);
        lv_obj_clear_flag(b_box, LV_OBJ_FLAG_CLICKABLE);
        static const int a_sz[4]  = {24, 14, 14, 24};
        static const int a_x[4]   = {-8, -2, 24, 20};
        static const uint16_t a_st[4] = {315, 315, 135, 135};
        static const uint16_t a_en[4] = { 45,  45, 225, 225};
        for (int a = 0; a < 4; ++a) {
            lv_obj_t *arc = lv_arc_create(b_box);
            lv_obj_set_size(arc, SX(a_sz[a]), SY(a_sz[a]));
            lv_obj_set_pos(arc, SX(a_x[a]), SY((bh - a_sz[a]) / 2 - 1));
            lv_arc_set_bg_angles(arc, a_st[a], a_en[a]);
            lv_arc_set_angles(arc, a_st[a], a_en[a]);
            lv_obj_remove_style(arc, NULL, LV_PART_KNOB);
            lv_obj_clear_flag(arc, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_style_arc_width(arc, 3, LV_PART_MAIN);
            lv_obj_set_style_arc_width(arc, 3, LV_PART_INDICATOR);
            lv_obj_set_style_arc_rounded(arc, true, LV_PART_MAIN);
            lv_obj_set_style_arc_rounded(arc, true, LV_PART_INDICATOR);
            lv_obj_set_style_arc_color(arc, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
            lv_obj_set_style_arc_color(arc, lv_color_hex(0xFFFFFF), LV_PART_INDICATOR);
        }
        f_label(b_zone, 0, bh + 3, 54, "Bind",
                &lv_font_montserrat_12, 0x020617, LV_TEXT_ALIGN_CENTER);
        if (is_live) {
            w_home_bind_zone = b_zone;
            lv_obj_add_flag(b_zone, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_ext_click_area(b_zone, 10);
            lv_obj_add_event_cb(b_zone, on_nav_btn_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)FIGMA_PAGE_BIND);
        }
    }
    return hud;
}

static void f_build_home_page(lv_obj_t *p) {
    f_build_top_header(p, 0, NULL);

    /* Left & Right Vertical Trim Sliders (Ice Blue Light) */
    (void)f_rect(p, 5, 48, 2, 82, 0x94A3B8, LV_OPA_COVER, 1, 0, 0);
    w_home_trim_ticks[0] = f_rect(p, 2, 88, 8, 3, 0x0F2D5C, LV_OPA_COVER, 1, 0, 0);

    (void)f_rect(p, 313, 48, 2, 82, 0x94A3B8, LV_OPA_COVER, 1, 0, 0);
    w_home_trim_ticks[1] = f_rect(p, 310, 88, 8, 3, 0x0F2D5C, LV_OPA_COVER, 1, 0, 0);

    /* =====================================================================
     * BAND 1 & 2: FIGMA HOME LAYOUT
     * (0=3 cards CRU/QUAD, 1=4 cards FIXED, 4=5 cards V-TAIL, 2=Full, 3=Grid 3x3)
     * =================================================================== */
    const tyvor_os_model_profile_t *hm = &k_os_models[os_active_model];
    uint8_t ls = hm->layout_style;
    uint8_t hs = hm->hud_style;
    uint32_t hud_bdr = (hs == 1u) ? 0xDC2626 : ((hs == 2u) ? 0x16A34A : 0x3B82F6);

    if (ls == 3u) {
        /* Grid 3x3: 9 customizable widgets across Home */
        for (int i = 0; i < 9; ++i) {
            int gc = i % 3;
            int gr = i / 3;
            uint8_t wid = hm->slot_widget[i];
            if (wid == TYVOR_WIDGET_ATTITUDE || wid == TYVOR_WIDGET_CH16) wid = TYVOR_WIDGET_VOLT;
            (void)f_render_home_widget_slot(p, 14 + gc * 100, 26 + gr * 66, 92, 60,
                                            wid, hm->slot_color[i], os_active_model, 1, 0x3B82F6, 1);
        }
    } else if (ls == 2u) {
        /* Full Screen HUD */
        if (hs == 3u || hs == 4u) {
            (void)f_render_home_widget_slot(p, 16, 26, 288, 194,
                                            (hs == 3u) ? TYVOR_WIDGET_ATTITUDE : TYVOR_WIDGET_CH16,
                                            0, os_active_model, 1, 0x3B82F6, 1);
        } else {
            (void)f_render_flight_hud_card(p, 16, 26, 288, 194, os_active_model, hs, 1, hud_bdr, 1);
        }
    } else {
        /* Top Flight HUD Card (Figma oxbot-main-card: x=16, y=26, w=288, h=110) */
        if (hs == 3u || hs == 4u) {
            (void)f_render_home_widget_slot(p, 16, 26, 288, 110,
                                            (hs == 3u) ? TYVOR_WIDGET_ATTITUDE : TYVOR_WIDGET_CH16,
                                            0, os_active_model, 1, 0x3B82F6, 1);
        } else {
            (void)f_render_flight_hud_card(p, 16, 26, 288, 110, os_active_model, hs, 1, hud_bdr, 1);
        }

        int slot_y = 144;
        int slot_h = 78;
        if (ls == 4u) {
            /* Figma 2007:2440 V-TAIL 5-card bottom row: GIMBAL L | Battery | Mode+CH5-8 | GPS | GIMBAL R */
            static const int vx[5] = {15, 73, 132, 191, 249};
            for (int i = 0; i < 5; ++i) {
                uint8_t wid = hm->slot_widget[i];
                if (wid == TYVOR_WIDGET_ATTITUDE || wid == TYVOR_WIDGET_CH16) wid = TYVOR_WIDGET_VOLT;
                (void)f_render_home_widget_slot(p, vx[i], slot_y, 55, slot_h,
                                                wid, hm->slot_color[i], os_active_model, 1, 0x3B82F6, 1);
            }
        } else if (ls == 1u) {
            /* Figma 2007:2323 FIXED WING 4-card bottom row: Battery | Mode | GPS | Channels 5-8 */
            static const int fx[4] = {16, 90, 164, 237};
            for (int i = 0; i < 4; ++i) {
                uint8_t wid = hm->slot_widget[i];
                if (wid == TYVOR_WIDGET_ATTITUDE || wid == TYVOR_WIDGET_CH16) wid = TYVOR_WIDGET_VOLT;
                (void)f_render_home_widget_slot(p, fx[i], slot_y, 67, slot_h,
                                                wid, hm->slot_color[i], os_active_model, 1, 0x3B82F6, 1);
            }
        } else if (hm->slot_widget[0] == TYVOR_WIDGET_ATTITUDE || hm->slot_widget[0] == TYVOR_WIDGET_CH16) {
            (void)f_render_home_widget_slot(p, 16, slot_y, 288, slot_h,
                                            hm->slot_widget[0], hm->slot_color[0],
                                            os_active_model, 1, 0x3B82F6, 1);
        } else {
            /* Figma 1:2 (CRU) & 2007:2206 (QUAD) 3-card bottom row: Battery | Mode | GPS */
            static const int sx[3] = {20, 118, 216};
            for (int i = 0; i < 3; ++i) {
                (void)f_render_home_widget_slot(p, sx[i], slot_y, 84, slot_h,
                                                hm->slot_widget[i], hm->slot_color[i],
                                                os_active_model, 1, 0x3B82F6, 1);
            }
        }
    }

    /* Bottom Horizontal Trim Sliders */
    (void)f_rect(p, 34, 232, 82, 2, 0x94A3B8, LV_OPA_COVER, 1, 0, 0);
    w_home_trim_ticks[2] = f_rect(p, 73, 229, 3, 8, 0x0F2D5C, LV_OPA_COVER, 1, 0, 0);

    (void)f_rect(p, 204, 232, 82, 2, 0x94A3B8, LV_OPA_COVER, 1, 0, 0);
    w_home_trim_ticks[3] = f_rect(p, 243, 229, 3, 8, 0x0F2D5C, LV_OPA_COVER, 1, 0, 0);
}

/* Modular UI Page Definitions (split from main.c for maintainability) */
#include "pages/ui_models.c"
#include "pages/ui_channels.c"
#include "pages/ui_telemetry.c"
#include "pages/ui_quickset.c"
#include "pages/ui_settings.c"

/* Ensure persistent root & specific page container are built without reloading other screens */
static void f_build_charging_page(lv_obj_t *p) {
    /* Pure AMOLED Black (#000000) Off-Mode USB-C Charging Screen */
    lv_obj_t *bg = f_rect(p, 0, 0, 320, 240, 0x000000, LV_OPA_COVER, 0, 0, 0);

    /* Outer breathing halo circle (centered at 160, 100) */
    w_chg_halo = f_rect(bg, 90, 30, 140, 140, 0x052E16, LV_OPA_COVER, 70, 2, 0x16A34A);

    /* Progress Arc (0..100%) */
    w_chg_arc = lv_arc_create(bg);
    lv_obj_set_pos(w_chg_arc, SX(96), SY(36));
    lv_obj_set_size(w_chg_arc, SX(128), SY(128));
    lv_arc_set_rotation(w_chg_arc, 270);
    lv_arc_set_bg_angles(w_chg_arc, 0, 360);
    lv_arc_set_range(w_chg_arc, 0, 100);
    lv_arc_set_value(w_chg_arc, 0);
    lv_obj_remove_style(w_chg_arc, NULL, LV_PART_KNOB);
    lv_obj_remove_flag(w_chg_arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(w_chg_arc, SX(9), LV_PART_MAIN);
    lv_obj_set_style_arc_width(w_chg_arc, SX(9), LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(w_chg_arc, lv_color_hex(0x1E293B), LV_PART_MAIN);
    lv_obj_set_style_arc_color(w_chg_arc, lv_color_hex(0x22C55E), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(w_chg_arc, true, LV_PART_INDICATOR);

    /* Inner pure black core for crisp contrast */
    (void)f_rect(bg, 108, 48, 104, 104, 0x000000, LV_OPA_COVER, 52, 0, 0);

    /* Bold Percentage + Live Voltage inside ring */
    w_chg_pct_lbl  = f_label(bg, 104, 78, 112, "--%", &lv_font_montserrat_28, 0xF8FAFC, LV_TEXT_ALIGN_CENTER);
    w_chg_volt_lbl = f_label(bg, 110, 114, 100, "--.-- V", &lv_font_montserrat_14, 0x94A3B8, LV_TEXT_ALIGN_CENTER);

    /* Compact Floating Status Pill */
    lv_obj_t *pill = f_rect(bg, 96, 178, 128, 28, 0x0F172A, LV_OPA_COVER, 14, 1, 0x1E293B);
    w_chg_status_dot = f_rect(pill, 12, 10, 8, 8, 0x22C55E, LV_OPA_COVER, 4, 0, 0);
    w_chg_status_lbl = f_label(pill, 24, 6, 94, os_lang_vi ? "DANG SAC" : "CHARGING",
                               &lv_font_montserrat_12, 0xE2E8F0, LV_TEXT_ALIGN_CENTER);

    /* Subtle wake hint */
    f_label(bg, 20, 214, 280, os_lang_vi ? "Giu nut nguon 1.5s de bat may" : "Hold Power 1.5s to turn on",
            &lv_font_montserrat_12, 0x475569, LV_TEXT_ALIGN_CENTER);
}

static void f_ensure_page_built(unsigned page) {
    if (page >= FIGMA_PAGE_COUNT) return;

    if (!figma_root) {
        figma_root = lv_obj_create(oxbot_ui.root);
        lv_obj_remove_style_all(figma_root);
        lv_obj_set_pos(figma_root, 0, 0);
        lv_obj_set_size(figma_root, UI_W, UI_H);
        lv_obj_remove_flag(figma_root, LV_OBJ_FLAG_SCROLLABLE);

        /* Ice Blue Light Solid Background (#B4D4F7, bright & crisp TYVOR look, zero gradient lag) */
        lv_obj_set_style_bg_color(figma_root, lv_color_hex(0xB4D4F7), 0);
        lv_obj_set_style_bg_opa(figma_root, LV_OPA_COVER, 0);
    }

    if (!page_containers[page]) {
        lv_obj_t *cont = lv_obj_create(figma_root);
        lv_obj_remove_style_all(cont);
        lv_obj_set_pos(cont, 0, 0);
        lv_obj_set_size(cont, UI_W, UI_H);
        lv_obj_set_style_bg_color(cont, lv_color_hex(0xB4D4F7), 0);
        lv_obj_set_style_bg_opa(cont, LV_OPA_COVER, 0);
        lv_obj_remove_flag(cont, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(cont, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(cont, LV_OBJ_FLAG_HIDDEN);
        page_containers[page] = cont;
        page_built[page] = 0;
    }

    if (!page_built[page]) {
        if (in_lvgl_handler && page_containers[page] &&
            lv_obj_get_child_count(page_containers[page]) > 0) {
            /* Safety guard: never run lv_obj_clean() on an existing container inside lv_timer_handler() */
            return;
        }
        lv_anim_delete(page_containers[page], f_page_anim_x_cb);
        lv_anim_delete(page_containers[page], f_page_anim_y_cb);
        if (page == FIGMA_PAGE_MODELS && w_mod_track) {
            lv_anim_delete(w_mod_track, f_mod_track_anim_x_cb);
        }
        lv_obj_clean(page_containers[page]);
        reset_page_widgets(page);
        g_building_page = page;

        switch (page) {
        case FIGMA_PAGE_HOME:
            f_build_home_page(page_containers[page]);
            break;
        case FIGMA_PAGE_MODELS:
            f_build_models_page(page_containers[page]);
            break;
        case FIGMA_PAGE_MODEL_LAYOUT:
            f_build_model_layout_page(page_containers[page]);
            break;
        case FIGMA_PAGE_MODEL_EDIT:
            f_build_model_edit_page(page_containers[page]);
            break;
        case FIGMA_PAGE_CH_VIEW:
            f_build_ch_view_page(page_containers[page]);
            break;
        case FIGMA_PAGE_CHANNELS:
            f_build_channels_page(page_containers[page]);
            break;
        case FIGMA_PAGE_TELEMETRY:
            f_build_telemetry_page(page_containers[page]);
            break;
        case FIGMA_PAGE_QUICK_SETTINGS:
            f_build_quick_settings_page(page_containers[page]);
            break;
        case FIGMA_PAGE_QUICKSET_MENU:
            f_build_quickset_menu_page(page_containers[page]);
            break;
        case FIGMA_PAGE_TX_POWER:
            f_build_tx_power_page(page_containers[page]);
            break;
        case FIGMA_PAGE_ELRS_SET:
            f_build_elrs_set_page(page_containers[page]);
            break;
        case FIGMA_PAGE_RF_OUTPUT:
            f_build_rf_output_page(page_containers[page]);
            break;
        case FIGMA_PAGE_FIND:
            f_build_find_page(page_containers[page]);
            break;
        case FIGMA_PAGE_BIND:
            f_build_bind_page(page_containers[page]);
            break;
        case FIGMA_PAGE_SETTINGS_MENU:
            f_build_settings_menu_page(page_containers[page]);
            break;
        case FIGMA_PAGE_STICK_CAL:
            f_build_stick_cal_page(page_containers[page]);
            break;
        case FIGMA_PAGE_STICK_MODE:
            f_build_stick_mode_page(page_containers[page]);
            break;
        case FIGMA_PAGE_SCR_SAVER:
            f_build_scr_saver_page(page_containers[page]);
            break;
        case FIGMA_PAGE_LANGUAGE:
            f_build_language_page(page_containers[page]);
            break;
        case FIGMA_PAGE_THR_LOCK:
            f_build_thr_lock_page(page_containers[page]);
            break;
        case FIGMA_PAGE_RESET:
            f_build_reset_page(page_containers[page]);
            break;
        case FIGMA_PAGE_ABOUT:
            f_build_about_page(page_containers[page]);
            break;
        case FIGMA_PAGE_CHARGING:
            f_build_charging_page(page_containers[page]);
            break;
        case FIGMA_PAGE_SLEEP_SAVER:
        default:
            f_build_sleep_saver_page(page_containers[page]);
            break;
        }
        page_built[page] = 1;
    }
}

static void on_thr_warn_dismiss_cb(lv_event_t *e) {
    (void)e;
    if (!click_allowed()) return;
    thr_warn_dismissed = 1;
    if (w_thr_warn_overlay) {
        lv_obj_delete_async(w_thr_warn_overlay);
        w_thr_warn_overlay = NULL;
        w_thr_warn_bar = NULL;
        w_thr_warn_pct = NULL;
    }
}

static void f_open_page_dir(unsigned page, int enter_x, int enter_y) {
    page %= FIGMA_PAGE_COUNT;
    if (in_lvgl_handler && page_containers[page] && !page_built[page]) {
        /* Defer lv_obj_clean() until lv_timer_handler() finishes to prevent LVGL use-after-free */
        deferred_open_page = (int)page;
        deferred_enter_x = enter_x;
        deferred_enter_y = enter_y;
        return;
    }
    unsigned prev_p = figma_page;
    f_ensure_page_built(page);

    figma_page        = page;
    if (page != FIGMA_PAGE_SLEEP_SAVER) {
        last_user_activity_ms = millis();
        sleep_active = 0;
    }
    g_trans.state     = TYVOR_TRANS_IDLE;
    g_trans.from_page = page;
    g_trans.to_page   = TYVOR_PAGE_NONE;
    g_trans.offset_px = 0;

    /* Smooth directional slide-in (120ms ease-out on native RGB565 async DMA) */
    if (page_containers[page] && (enter_x != 0 || enter_y != 0) && prev_p != page &&
        prev_p < FIGMA_PAGE_COUNT && page_containers[prev_p]) {
        lv_obj_remove_flag(page_containers[prev_p], LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(page_containers[page], LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(page_containers[page]);
        if (enter_x != 0) f_animate_page_slide(page_containers[page], 1, enter_x, 0, 120);
        else f_animate_page_slide(page_containers[page], 0, enter_y, 0, 120);
    } else {
        if (page_containers[page]) {
            lv_obj_set_pos(page_containers[page], 0, 0);
        }
        tyvor_trans_hide_inactive_pages(page, TYVOR_PAGE_NONE);
    }
}

static void f_open_page(unsigned page) {
    f_open_page_dir(page, 0, 0);
}

static int ch_raw_to_pct(int16_t raw) {
    /* TYVOR Core channels are -1000..+1000 */
    int pct = (int)raw / 10;
    if (pct < -100) pct = -100;
    if (pct > 100) pct = 100;
    return pct;
}

static int calc_tx_bat_pct(uint16_t mv) {
    if (mv < 2500u) return -1;
    int pct;
    if (mv >= 5200u) {
        pct = ((int)mv - 6400) * 100 / (8350 - 6400);
    } else {
        pct = ((int)mv - 3200) * 100 / (4180 - 3200);
    }
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    return pct;
}

static int calc_drone_bat_pct(unsigned mv) {
    if (mv == 0u) return 0;
    unsigned cells = (mv < 5000u) ? 1u : (mv < 9000u) ? 2u : (mv < 13200u) ? 3u : (mv < 17600u) ? 4u : 6u;
    unsigned vmin = cells * 3300u;
    unsigned vmax = cells * 4200u;
    if (mv <= vmin) return 0;
    if (mv >= vmax) return 100;
    return (int)(((mv - vmin) * 100u) / (vmax - vmin));
}

static void f_arm_anim_x_cb(void *var, int32_t v) {
    lv_obj_set_x((lv_obj_t *)var, v);
}

static void f_arm_anim_y_cb(void *var, int32_t v) {
    lv_obj_set_y((lv_obj_t *)var, v);
}

static void f_arm_anim_opa_cb(void *var, int32_t v) {
    lv_obj_set_style_opa((lv_obj_t *)var, (lv_opa_t)v, 0);
}

static void f_arm_hide_ready_cb(lv_anim_t *a) {
    lv_obj_t *obj = (lv_obj_t *)a->var;
    if (obj) {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
}

static void f_arm_start_anim(lv_obj_t *obj, lv_anim_exec_xcb_t cb, int32_t from_v, int32_t to_v,
                             uint32_t dur_ms, lv_anim_ready_cb_t ready_cb) {
    if (!obj) return;
    lv_anim_delete(obj, cb);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, obj);
    lv_anim_set_exec_cb(&a, cb);
    lv_anim_set_values(&a, from_v, to_v);
    lv_anim_set_duration(&a, dur_ms);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    if (ready_cb) lv_anim_set_ready_cb(&a, ready_cb);
    lv_anim_start(&a);
}

static void f_update_live_ui(uint64_t now) {
    static unsigned prev_page = 0xFFu;
    static int prev_sig_ok = -1;
    static uint64_t prev_sec = UINT64_MAX;
    static int prev_armed = -1;
    static int prev_sats = -1;
    static int prev_rol = 9999, prev_pit = 9999, prev_thr = 9999, prev_yaw = 9999;
    static int prev_sig_mode = -1;
    static unsigned prev_bat_mv = 0xFFFFFFFFu;

    int page_changed = (prev_page != figma_page);
    if (page_changed) {
        prev_page = figma_page;
        prev_sig_ok = -1;
        prev_sec = UINT64_MAX;
        prev_armed = -1;
        prev_sats = -1;
        prev_rol = 9999;
        prev_sig_mode = -1;
        prev_bat_mv = 0xFFFFFFFFu;
    }

    const tyvor_core_snapshot_t *snap = &ui_endpoint.state.snapshot;
    int link_ok = ui_endpoint.link.ready && ui_endpoint.state.valid;
    int local_gimbal = any_local_gimbal_connected();
    /* ARM follows CH8 Aux Arm (Red Toggle Switch out of Nấc 1: ch5_raw >= -300 -> ARMED) */
    int ch5_raw = get_live_ch_raw(4, snap, link_ok);
    int armed = (ch5_raw >= -300);
    int rf_active = os_rf_output_on;

    /* Flight Timer: resets to 00:00 on each new ARM, counts while ARMED, holds total on DISARM */
    static uint64_t flight_time_ms = 0;
    static uint64_t last_flight_tick_ms = 0;
    static int was_armed_timer = 0;
    if (armed && !was_armed_timer) {
        flight_time_ms = 0;
    }
    was_armed_timer = armed;
    if (last_flight_tick_ms != 0 && now > last_flight_tick_ms && armed) {
        flight_time_ms += (now - last_flight_tick_ms);
    }
    last_flight_tick_ms = now;

    /* 1. Update Shared Top Header on active page (only when signal state changes) */
    unsigned cur_p = (figma_page < FIGMA_PAGE_COUNT) ? figma_page : 0;
    static int prev_rf_hdr = -1;
    if (rf_active != prev_rf_hdr || page_changed) {
        prev_rf_hdr = rf_active;
        if (w_hdr_power_lbl[cur_p]) {
            char pbuf[16];
            if (!rf_active) snprintf(pbuf, sizeof(pbuf), "RF OFF");
            else snprintf(pbuf, sizeof(pbuf), "%u mW", (unsigned)k_power_mw_table[os_power_idx]);
            tyvor_ui321_text(w_hdr_power_lbl[cur_p], pbuf);
            lv_obj_set_style_text_color(w_hdr_power_lbl[cur_p],
                                        lv_color_hex(rf_active ? 0x020617 : 0xDC2626), 0);
        }
    }
    int rx_connected = rf_active && link_ok &&
                       ((strcmp(snap->model_name, "FM:RX BOUND") == 0) ||
                        ((snap->telemetry.valid & (TYVOR_T_LQ | TYVOR_T_RSSI)) && snap->telemetry.lq > 0));
    int sig_bars = 0;
    if (rx_connected) {
        uint8_t lq = (snap->telemetry.valid & TYVOR_T_LQ) ? snap->telemetry.lq : 100u;
        if (lq >= 80u) sig_bars = 4;
        else if (lq >= 50u) sig_bars = 3;
        else if (lq >= 20u) sig_bars = 2;
        else sig_bars = 1;
    }
    if (sig_bars != prev_sig_ok) {
        prev_sig_ok = sig_bars;
        uint32_t bar_col = (sig_bars >= 3) ? 0x5ECA62 : (sig_bars >= 1 ? 0xF59E0B : 0x465160);
        if (w_hdr_sig_bars[cur_p][0]) {
            for (int i = 0; i < 4; ++i) {
                lv_obj_set_style_bg_color(w_hdr_sig_bars[cur_p][i],
                                          lv_color_hex((i < sig_bars) ? bar_col : 0x465160), 0);
            }
        }
        if (w_hdr_sig_x[cur_p]) {
            if (sig_bars > 0) lv_obj_add_flag(w_hdr_sig_x[cur_p], LV_OBJ_FLAG_HIDDEN);
            else lv_obj_remove_flag(w_hdr_sig_x[cur_p], LV_OBJ_FLAG_HIDDEN);
        }
    }
    /* Top-right header battery % + fill bar = Handset (TX) battery from STM32 PC0 (with 1Hz Low-Battery red blink <=15%) */
    static int prev_tx_pct = -99;
    static uint8_t prev_tx_chg = 0xFFu;
    static int prev_tx_blink = -1;
    int tx_pct = (link_ok && g_esp_hw.valid) ? calc_tx_bat_pct(g_esp_hw.tx_bat_mv) : -1;
    uint8_t tx_chg = (link_ok && g_esp_hw.valid && (g_esp_hw.hw_flags & TYVOR_HW_FLAG_CHARGING)) ? 1u : 0u;
    int tx_low = (tx_pct >= 0 && tx_pct <= 15 && !tx_chg) ? 1 : 0;
    int tx_blink = tx_low ? (int)((now / 500ULL) & 1ULL) : 0;
    if (tx_pct != prev_tx_pct || tx_chg != prev_tx_chg || tx_blink != prev_tx_blink || page_changed) {
        prev_tx_pct = tx_pct;
        prev_tx_chg = tx_chg;
        prev_tx_blink = tx_blink;
        uint32_t tx_col = tx_chg ? 0x16A34A : ((tx_pct < 0) ? 0x94A3B8 : ((tx_pct > 40) ? 0x16A34A : ((tx_pct > 20) ? 0xF59E0B : (tx_blink ? 0xFCA5A5 : 0xDC2626))));
        if (w_hdr_bat_pct[cur_p]) {
            char bpbuf[12];
            if (tx_pct >= 0) {
                snprintf(bpbuf, sizeof(bpbuf), tx_chg ? "+%d%%" : "%d%%", tx_pct);
            } else {
                snprintf(bpbuf, sizeof(bpbuf), "--%%");
            }
            tyvor_ui321_text(w_hdr_bat_pct[cur_p], bpbuf);
            lv_obj_set_style_text_color(w_hdr_bat_pct[cur_p],
                                        lv_color_hex(tx_chg ? 0x16A34A : (tx_low ? (tx_blink ? 0xEF4444 : 0x991B1B) : ((tx_pct >= 0 && tx_pct <= 20) ? 0xDC2626 : 0x0F172A))), 0);
        }
        if (w_hdr_bat_fill[cur_p]) {
            int fw = (tx_pct >= 0) ? (2 + (tx_pct * 14) / 100) : 6;
            if (fw > 16) fw = 16;
            lv_obj_set_width(w_hdr_bat_fill[cur_p], SX(fw));
            lv_obj_set_style_bg_color(w_hdr_bat_fill[cur_p], lv_color_hex(tx_col), 0);
        }
    }
    /* Bottom-left Home card = Drone battery (CRSF 0x08) */
    unsigned live_bat_mv = (link_ok && (snap->telemetry.valid & TYVOR_T_BATTERY)) ? (unsigned)snap->telemetry.battery_mv : 0u;

    /* 2. Update HOME Screen */
    if (figma_page == FIGMA_PAGE_HOME) {
        uint64_t elapsed_s = flight_time_ms / 1000ULL;
        if (elapsed_s != prev_sec || armed != prev_armed) {
            prev_sec = elapsed_s;
            unsigned mm = (unsigned)((elapsed_s / 60ULL) % 100ULL);
            unsigned ss = (unsigned)(elapsed_s % 60ULL);
            if (w_home_timer_lbl) {
                char tbuf[16];
                snprintf(tbuf, sizeof(tbuf), "%02u:%02u", mm, ss);
                tyvor_ui321_text(w_home_timer_lbl, tbuf);
                lv_obj_set_style_text_color(w_home_timer_lbl,
                                            lv_color_hex(armed ? 0x16A34A : 0x020617), 0);
            }
        }
        if (armed != prev_armed) {
            prev_armed = armed;
            if (w_home_hero_card) {
                lv_obj_set_style_border_color(w_home_hero_card,
                                              lv_color_hex(armed ? 0x16A34A : 0x3B82F6), 0);
            }
            if (w_home_arm_bar) {
                lv_obj_set_style_bg_color(w_home_arm_bar,
                                          lv_color_hex(armed ? 0x22C55E : 0xEF4444), 0);
            }
            if (w_home_arm_lbl && w_home_arm_dot) {
                int notch_w = SX(154);
                const char *arm_txt = armed ? (os_lang_vi ? "Da Arm" : "ARMED")
                                            : f_get_figma_disarmed_text(os_active_model);
                lv_point_t arm_sz;
                lv_text_get_size(&arm_sz, arm_txt, f_native_font(&lv_font_montserrat_12), 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
                int total_arm_w = SX(14) + SX(5) + (int)arm_sz.x;
                int dot_x = (notch_w - total_arm_w) / 2;
                if (dot_x < SX(6)) dot_x = SX(6);
                lv_obj_set_x(w_home_arm_dot, dot_x);
                lv_obj_set_pos(w_home_arm_lbl, dot_x + SX(19), SY(3));
                lv_obj_set_width(w_home_arm_lbl, notch_w - (dot_x + SX(21)));
                tyvor_ui321_text(w_home_arm_lbl, arm_txt);
                lv_obj_set_style_text_color(w_home_arm_lbl,
                                            lv_color_hex(armed ? 0x16A34A : 0xDC2626), 0);
                lv_obj_set_style_bg_color(w_home_arm_dot,
                                          lv_color_hex(armed ? 0x16A34A : 0xDC2626), 0);
                if (w_home_arm_ico) {
                    tyvor_ui321_text(w_home_arm_ico, armed ? LV_SYMBOL_OK : LV_SYMBOL_CLOSE);
                }
            }
            /* Safety & Flight HUD UX with smooth slide/fade animation:
             * - DISARMED: Slide & fade Find/Bind IN + normal 40px timer
             * - ARMED:    Slide & fade Find/Bind OUT (and disable clicks) + enlarge timer to giant 48px! */
            int hw = w_home_hero_card ? (int)lv_obj_get_width(w_home_hero_card) : SX(288);
            int hh = w_home_hero_card ? (int)lv_obj_get_height(w_home_hero_card) : SY(110);
            if (hw < SX(200)) hw = SX(288);
            if (hh < SY(80)) hh = SY(110);

            if (w_home_find_zone) {
                if (armed) {
                    lv_obj_clear_flag(w_home_find_zone, LV_OBJ_FLAG_CLICKABLE);
                    if (page_changed) {
                        lv_obj_add_flag(w_home_find_zone, LV_OBJ_FLAG_HIDDEN);
                    } else {
                        f_arm_start_anim(w_home_find_zone, f_arm_anim_x_cb, SX(8), SX(-56), 140, f_arm_hide_ready_cb);
                        f_arm_start_anim(w_home_find_zone, f_arm_anim_opa_cb, 255, 0, 130, NULL);
                    }
                } else {
                    lv_obj_remove_flag(w_home_find_zone, LV_OBJ_FLAG_HIDDEN);
                    lv_obj_add_flag(w_home_find_zone, LV_OBJ_FLAG_CLICKABLE);
                    if (page_changed) {
                        lv_obj_set_x(w_home_find_zone, SX(8));
                        lv_obj_set_style_opa(w_home_find_zone, LV_OPA_COVER, 0);
                    } else {
                        f_arm_start_anim(w_home_find_zone, f_arm_anim_x_cb, SX(-48), SX(8), 140, NULL);
                        f_arm_start_anim(w_home_find_zone, f_arm_anim_opa_cb, 0, 255, 140, NULL);
                    }
                }
            }
            if (w_home_bind_zone) {
                int bx_in = hw - SX(62);
                int bx_out = hw + SX(4);
                if (armed) {
                    lv_obj_clear_flag(w_home_bind_zone, LV_OBJ_FLAG_CLICKABLE);
                    if (page_changed) {
                        lv_obj_add_flag(w_home_bind_zone, LV_OBJ_FLAG_HIDDEN);
                    } else {
                        f_arm_start_anim(w_home_bind_zone, f_arm_anim_x_cb, bx_in, bx_out, 140, f_arm_hide_ready_cb);
                        f_arm_start_anim(w_home_bind_zone, f_arm_anim_opa_cb, 255, 0, 130, NULL);
                    }
                } else {
                    lv_obj_remove_flag(w_home_bind_zone, LV_OBJ_FLAG_HIDDEN);
                    lv_obj_add_flag(w_home_bind_zone, LV_OBJ_FLAG_CLICKABLE);
                    if (page_changed) {
                        lv_obj_set_x(w_home_bind_zone, bx_in);
                        lv_obj_set_style_opa(w_home_bind_zone, LV_OPA_COVER, 0);
                    } else {
                        f_arm_start_anim(w_home_bind_zone, f_arm_anim_x_cb, bx_out, bx_in, 140, NULL);
                        f_arm_start_anim(w_home_bind_zone, f_arm_anim_opa_cb, 0, 255, 140, NULL);
                    }
                }
            }
            if (w_home_timer_lbl) {
                if (armed) {
                    int ty_arm = (hh - 54) / 2;
                    lv_obj_set_style_text_font(w_home_timer_lbl, &lv_font_montserrat_48, 0);
                    lv_obj_set_x(w_home_timer_lbl, SX(8));
                    lv_obj_set_width(w_home_timer_lbl, hw - SX(16));
                    if (page_changed) {
                        lv_obj_set_y(w_home_timer_lbl, ty_arm);
                        lv_obj_set_style_opa(w_home_timer_lbl, LV_OPA_COVER, 0);
                    } else {
                        f_arm_start_anim(w_home_timer_lbl, f_arm_anim_y_cb, ty_arm + SY(8), ty_arm, 150, NULL);
                        f_arm_start_anim(w_home_timer_lbl, f_arm_anim_opa_cb, 80, 255, 150, NULL);
                    }
                } else {
                    int ty_dis = (hh - 44) / 2 - SY(2);
                    lv_obj_set_style_text_font(w_home_timer_lbl, f_native_font(&lv_font_montserrat_28), 0);
                    lv_obj_set_pos(w_home_timer_lbl, SX(58), ty_dis);
                    lv_obj_set_width(w_home_timer_lbl, hw - SX(116));
                    lv_obj_set_style_opa(w_home_timer_lbl, LV_OPA_COVER, 0);
                }
            }
        }

        int p_rol = ch_raw_to_pct(get_live_ch_raw(0, snap, link_ok));
        int p_pit = ch_raw_to_pct(get_live_ch_raw(1, snap, link_ok));
        int p_thr = ch_raw_to_pct(get_live_ch_raw(2, snap, link_ok));
        int p_yaw = ch_raw_to_pct(get_live_ch_raw(3, snap, link_ok));
        int sticks_changed = (p_rol != prev_rol || p_pit != prev_pit ||
                              p_thr != prev_thr || p_yaw != prev_yaw);

        int sig_mode = rx_connected ? 1 : 0;
        if (w_home_sig_lbl && sig_mode != prev_sig_mode) {
            prev_sig_mode = sig_mode;
            if (rx_connected) {
                tyvor_ui321_text(w_home_sig_lbl, "ELRS 100Hz OK");
                lv_obj_set_style_text_color(w_home_sig_lbl, lv_color_hex(0x22C55E), 0);
            } else {
                tyvor_ui321_text(w_home_sig_lbl, f_get_figma_nosig_text(os_active_model));
                lv_obj_set_style_text_color(w_home_sig_lbl, lv_color_hex(0xF97316), 0);
            }
        }
        static char prev_mode_txt[20] = "";
        static int prev_gps_fix = -1;
        if (page_changed) {
            prev_mode_txt[0] = '\0';
            prev_gps_fix = -1;
        }
        if (w_home_mode_lbl) {
            const char *fm = get_drone_flight_mode_name(snap, link_ok, os_active_model);
            if (strcmp(prev_mode_txt, fm) != 0) {
                strncpy(prev_mode_txt, fm, sizeof(prev_mode_txt) - 1);
                prev_mode_txt[sizeof(prev_mode_txt) - 1] = '\0';
                tyvor_ui321_text(w_home_mode_lbl, fm);
                lv_obj_set_style_text_color(w_home_mode_lbl, lv_color_hex(get_drone_flight_mode_color(fm)), 0);
                int mw = (int)lv_obj_get_width(w_home_mode_lbl);
                lv_obj_set_style_text_font(w_home_mode_lbl,
                                           f_native_font((strlen(fm) >= 7 || mw < SX(72)) ? &lv_font_montserrat_12 : &lv_font_montserrat_14), 0);
            }
        }
        if (live_bat_mv != prev_bat_mv) {
            prev_bat_mv = live_bat_mv;
            int bpct = calc_drone_bat_pct(live_bat_mv);
            uint32_t bcol = (live_bat_mv == 0u) ? 0x5ECA62 : (bpct > 40 ? 0x5ECA62 : (bpct > 20 ? 0xF59E0B : 0xEF4444));
            if (w_home_volt_lbl) {
                char vbuf[16];
                if (live_bat_mv > 0u) {
                    snprintf(vbuf, sizeof(vbuf), "%u.%02uV", live_bat_mv / 1000u, (live_bat_mv % 1000u) / 10u);
                } else {
                    snprintf(vbuf, sizeof(vbuf), (os_active_model == 0) ? "19.00 V" : "0.00V");
                }
                tyvor_ui321_text(w_home_volt_lbl, vbuf);
                lv_obj_set_style_text_color(w_home_volt_lbl, lv_color_hex(0x020617), 0);
            }
            if (w_home_bat_bar) {
                lv_obj_t *trk = lv_obj_get_parent(w_home_bat_bar);
                int max_bw = trk ? (int)lv_obj_get_width(trk) : 56;
                int bw = (live_bat_mv > 0u) ? (4 + (bpct * (max_bw - 4)) / 100) : ((max_bw * 36) / 100);
                lv_obj_set_width(w_home_bat_bar, bw);
                lv_obj_set_style_bg_color(w_home_bat_bar, lv_color_hex(bcol), 0);
            }
        }
        static int prev_gps_alt_m = -32768;
        int gps_fix = (link_ok && (snap->telemetry.valid & TYVOR_T_GPS)) ? 1 : 0;
        int cur_alt_m = (link_ok && g_esp_hw.valid) ? (int)g_esp_hw.gps_alt_m : 0;
        if (w_home_alt_lbl && (gps_fix != prev_gps_fix || (gps_fix && cur_alt_m != prev_gps_alt_m) || page_changed)) {
            prev_gps_fix = gps_fix;
            prev_gps_alt_m = cur_alt_m;
            char abuf[16];
            if (gps_fix) snprintf(abuf, sizeof(abuf), "%dm", cur_alt_m);
            else         snprintf(abuf, sizeof(abuf), "--m");
            tyvor_ui321_text(w_home_alt_lbl, abuf);
            lv_obj_set_style_text_color(w_home_alt_lbl,
                                        lv_color_hex(gps_fix ? 0x0284C7 : 0x94A3B8), 0);
        }
        int sats = (int)((link_ok && snap->telemetry.valid) ? snap->telemetry.satellites : 0u);
        if (w_home_gps_val && sats != prev_sats) {
            prev_sats = sats;
            char gbuf[12];
            snprintf(gbuf, sizeof(gbuf), "%d", sats);
            tyvor_ui321_text(w_home_gps_val, gbuf);
            lv_obj_set_style_text_color(w_home_gps_val,
                                        lv_color_hex(sats > 0 ? 0x5ECA62 : 0xEF4444), 0);
            if (w_home_gps_arc) {
                int arc_v = (sats >= 12) ? 100 : (sats * 100) / 12;
                lv_arc_set_value(w_home_gps_arc, arc_v);
                lv_obj_set_style_arc_color(w_home_gps_arc,
                                           lv_color_hex(sats > 0 ? 0x5ECA62 : 0x7FB8F6),
                                           LV_PART_INDICATOR);
            }
        }
        /* Live CH5..CH8 Vertical Switch Bars (Fixed-Wing & V-Tail Home) */
        if (w_home_aux_bar[0]) {
            lv_obj_t *tr0 = lv_obj_get_parent(w_home_aux_bar[0]);
            int max_h = tr0 ? (int)lv_obj_get_height(tr0) : 26;
            int pill_h = (int)lv_obj_get_height(w_home_aux_bar[0]);
            if (pill_h < 6) pill_h = 6;
            for (int i = 0; i < 4; ++i) {
                int ap = ch_raw_to_pct(get_live_ch_raw(4 + i, snap, link_ok));
                if (i == 0 && w_home_aux_lbl[0]) {
                    char abuf[16];
                    snprintf(abuf, sizeof(abuf), "%d%%", ap);
                    tyvor_ui321_text(w_home_aux_lbl[0], abuf);
                }
                if (w_home_aux_bar[i]) {
                    int travel = max_h - pill_h;
                    if (travel < 0) travel = 0;
                    int py = travel - ((ap + 100) * travel) / 200;
                    lv_obj_set_y(w_home_aux_bar[i], py);
                }
            }
        }
        /* Live Circular Gimbal Dots (V-Tail / Stick Widget) */
        if (w_home_gimbal_dot[0] || w_home_gimbal_dot[1]) {
            int axes_x[2] = {p_yaw, p_rol};
            int axes_y[2] = {p_thr, p_pit};
            for (int g = 0; g < 2; ++g) {
                if (!w_home_gimbal_dot[g]) continue;
                lv_obj_t *par = lv_obj_get_parent(w_home_gimbal_dot[g]);
                int pw = par ? (int)lv_obj_get_width(par) : 88;
                int ph = par ? (int)lv_obj_get_height(par) : 92;
                int dw = (int)lv_obj_get_width(w_home_gimbal_dot[g]);
                int travel = (pw < ph ? pw : ph) / 4;
                int cx = (pw - dw) / 2;
                int cy = (ph - dw) / 2;
                lv_obj_set_pos(w_home_gimbal_dot[g],
                               cx + (axes_x[g] * travel) / 100,
                               cy - (axes_y[g] * travel) / 100);
            }
        }
        /* Live Trim Ticks: use real STM32 physical trims T1..T4 (g_esp_hw.trims) when PRO V2 linked! */
        if (w_home_trim_ticks[0]) {
            static int8_t prev_hw_trims[4] = {127, 127, 127, 127};
            if (link_ok && g_esp_hw.valid) {
                int t_chg = page_changed ||
                            g_esp_hw.trims[0] != prev_hw_trims[0] || g_esp_hw.trims[1] != prev_hw_trims[1] ||
                            g_esp_hw.trims[2] != prev_hw_trims[2] || g_esp_hw.trims[3] != prev_hw_trims[3];
                if (t_chg) {
                    for (int ti = 0; ti < 4; ++ti) prev_hw_trims[ti] = g_esp_hw.trims[ti];
                    /* T3(idx 2)=Thr left vert, T2(idx 1)=Pit right vert, T4(idx 3)=Yaw bot-left, T1(idx 0)=Rol bot-right */
                    lv_obj_set_pos(w_home_trim_ticks[0], SX(2),   SY(88 - ((int)g_esp_hw.trims[2] * 38) / 100));
                    lv_obj_set_pos(w_home_trim_ticks[1], SX(310), SY(88 - ((int)g_esp_hw.trims[1] * 38) / 100));
                    lv_obj_set_pos(w_home_trim_ticks[2], SX(73 + ((int)g_esp_hw.trims[3] * 38) / 100), SY(229));
                    lv_obj_set_pos(w_home_trim_ticks[3], SX(243 + ((int)g_esp_hw.trims[0] * 38) / 100), SY(229));
                }
            } else if (sticks_changed) {
                prev_rol = p_rol;
                prev_pit = p_pit;
                prev_thr = p_thr;
                prev_yaw = p_yaw;
                lv_obj_set_pos(w_home_trim_ticks[0], SX(2),   SY(88 - (p_thr * 38) / 100));
                lv_obj_set_pos(w_home_trim_ticks[1], SX(310), SY(88 - (p_pit * 38) / 100));
                lv_obj_set_pos(w_home_trim_ticks[2], SX(73 + (p_yaw * 38) / 100), SY(229));
                lv_obj_set_pos(w_home_trim_ticks[3], SX(243 + (p_rol * 38) / 100), SY(229));
            }
        }
    }

    /* 2b. Update MODELS Screen Flight Mode badge from Drone FC setting (or model default) */
    if (figma_page == FIGMA_PAGE_MODELS && w_mod_prev_mode) {
        tyvor_ui321_text(w_mod_prev_mode, get_drone_flight_mode_name(snap, link_ok, os_viewed_model));
    }

    /* 3. Update CH VIEW Screen (Live 10CH Independent Transmitter Channels — dirty-cached) */
    if (figma_page == FIGMA_PAGE_CH_VIEW) {
        static int prev_chv_pct[10];
        if (page_changed) {
            for (int i = 0; i < 10; ++i) prev_chv_pct[i] = -9999;
        }
        for (int i = 0; i < 10; ++i) {
            int pct = ch_raw_to_pct(get_live_ch_raw(i, snap, link_ok));
            if (pct != prev_chv_pct[i]) {
                prev_chv_pct[i] = pct;
                if (w_chv_pct[i]) {
                    char pbuf[12];
                    snprintf(pbuf, sizeof(pbuf), "%d%%", pct);
                    tyvor_ui321_text(w_chv_pct[i], pbuf);
                }
                int w_px = ((pct + 100) * 140) / 200;
                if (w_px < 4) w_px = 4;
                if (w_px > 140) w_px = 140;
                if (w_chv_fill[i]) lv_obj_set_width(w_chv_fill[i], SX(w_px));
                if (w_chv_tick[i]) lv_obj_set_x(w_chv_tick[i], SX(w_px - 2));
            }
        }
    }

    /* 4. Update CHANNELS Screen (10-CH Live Monitor + Per-CH Detail Preview) */
    if (figma_page == FIGMA_PAGE_CHANNELS) {
        static int prev_chc_pct[10];
        static int prev_detail_raw = -9999;
        if (page_changed) {
            for (int i = 0; i < 10; ++i) prev_chc_pct[i] = -9999;
            prev_detail_raw = -9999;
        }
        if (os_ch_edit_idx >= 0 && os_ch_edit_idx < 10) {
            int16_t raw = get_live_ch_raw(os_ch_edit_idx, snap, link_ok);
            int pct = ch_raw_to_pct(raw);
            if (pct != prev_detail_raw) {
                prev_detail_raw = pct;
                int us = 1500 + (raw / 2);
                if (w_chc_detail_val) {
                    char dbuf[24];
                    snprintf(dbuf, sizeof(dbuf), "%+d%% (%dus)", pct, us);
                    tyvor_ui321_text(w_chc_detail_val, dbuf);
                }
                if (w_chc_detail_bar) {
                    int w_px = ((pct + 100) * 156) / 200;
                    if (w_px < 4) w_px = 4;
                    if (w_px > 156) w_px = 156;
                    lv_obj_set_width(w_chc_detail_bar, SX(w_px));
                }
            }
        } else {
            for (int i = 0; i < 10; ++i) {
                int pct = ch_raw_to_pct(get_live_ch_raw(i, snap, link_ok));
                if (pct != prev_chc_pct[i]) {
                    prev_chc_pct[i] = pct;
                    if (w_chc_pct[i]) {
                        char pbuf[12];
                        snprintf(pbuf, sizeof(pbuf), "%d%%", pct);
                        tyvor_ui321_text(w_chc_pct[i], pbuf);
                    }
                    int w_px = ((pct + 100) * 136) / 200;
                    if (w_px < 4) w_px = 4;
                    if (w_px > 136) w_px = 136;
                    if (w_chc_fill[i]) lv_obj_set_width(w_chc_fill[i], SX(w_px));
                }
            }
        }
    }

    /* 5. Update TELEMETRY Screen (Throttled to 5Hz, paused during active scroll for 60fps glide) */
    if (figma_page == FIGMA_PAGE_TELEMETRY) {
        static uint64_t next_tel_ms = 0;
        static uint32_t prev_tel_col[23];
        if (page_changed) {
            next_tel_ms = 0;
            for (int i = 0; i < 23; ++i) prev_tel_col[i] = 0xFFFFFFFFu;
        }
        int tel_scrolling = (w_tel_vp && lv_obj_is_scrolling(w_tel_vp)) ||
                            (touch_down && g_gesture.locked_axis == TYVOR_AXIS_VERT);
        if (!tel_scrolling && now >= next_tel_ms) {
            next_tel_ms = now + 200;
            uint8_t tv = (link_ok) ? snap->telemetry.valid : 0u;
            int has_rssi = link_ok && ((tv & TYVOR_T_RSSI) != 0u);
            int has_lq   = link_ok && ((tv & TYVOR_T_LQ) != 0u);
            int has_bat  = link_ok && ((tv & TYVOR_T_BATTERY) != 0u);
            int has_gps  = link_ok && ((tv & TYVOR_T_GPS) != 0u);

            char b_1rss[16], b_2rss[16], b_rqly[16], b_rsnr[16], b_rfmd[16];
            char b_tpwr[16], b_rxbt[16], b_batp[16], b_gps[32], b_sats[16];
            const char *vals[23];
            uint32_t cols[23];
            for (int i = 0; i < 23; ++i) {
                vals[i] = "---";
                cols[i] = 0xEF4444;
            }

            if (has_rssi) {
                snprintf(b_1rss, sizeof(b_1rss), "%d dBm", (int)snap->telemetry.rssi_dbm);
                snprintf(b_2rss, sizeof(b_2rss), "%d dBm", (int)snap->telemetry.rssi_dbm - 2);
                int snr = 12 + ((int)snap->telemetry.rssi_dbm + 60) / 5;
                if (snr < -10) snr = -10;
                if (snr > 18) snr = 18;
                snprintf(b_rsnr, sizeof(b_rsnr), "%d dB", snr);
                vals[0] = b_1rss; cols[0] = 0x5ECA62;
                vals[1] = b_2rss; cols[1] = 0x5ECA62;
                vals[3] = b_rsnr; cols[3] = 0x38BDF8;
                vals[4] = "ANT 1"; cols[4] = 0x5ECA62;
                vals[7] = b_1rss; cols[7] = 0x5ECA62;
            }
            if (has_lq) {
                snprintf(b_rqly, sizeof(b_rqly), "%u %%", (unsigned)snap->telemetry.lq);
                vals[2] = b_rqly; cols[2] = 0x5ECA62;
                vals[8] = b_rqly; cols[8] = 0x5ECA62;
            }
            if (rf_active && link_ok) {
                snprintf(b_rfmd, sizeof(b_rfmd), "%u Hz", (unsigned)k_elrs_rate_table[os_elrs_rate_idx]);
                snprintf(b_tpwr, sizeof(b_tpwr), "%u mW", (unsigned)k_power_mw_table[os_power_idx]);
                vals[5] = b_rfmd; cols[5] = 0x38BDF8;
                vals[6] = b_tpwr; cols[6] = 0x38BDF8;
            }
            if (has_bat) {
                unsigned mv = (unsigned)snap->telemetry.battery_mv;
                snprintf(b_rxbt, sizeof(b_rxbt), "%u.%02u V", mv / 1000u, (mv % 1000u) / 10u);
                int bpct = (mv <= 13200u) ? 0 : (mv >= 16800u) ? 100 : (int)((mv - 13200u) * 100u / 3600u);
                if (mv > 0u && mv < 9000u) {
                    bpct = (mv <= 6600u) ? 0 : (mv >= 8400u) ? 100 : (int)((mv - 6600u) * 100u / 1800u);
                }
                snprintf(b_batp, sizeof(b_batp), "%d %%", bpct);
                vals[10] = b_rxbt; cols[10] = (bpct > 25) ? 0x5ECA62 : 0xF59E0B;
                vals[13] = b_batp; cols[13] = (bpct > 25) ? 0x5ECA62 : 0xF59E0B;
            }
            {
                const char *fm = get_drone_flight_mode_name(snap, link_ok, os_active_model);
                vals[17] = fm;
                cols[17] = get_drone_flight_mode_color(fm);
            }
            if (has_gps) {
                double lat = (double)snap->telemetry.latitude_e7 / 1e7;
                double lon = (double)snap->telemetry.longitude_e7 / 1e7;
                snprintf(b_gps, sizeof(b_gps), "%.4f, %.4f", lat, lon);
                snprintf(b_sats, sizeof(b_sats), "%u", (unsigned)snap->telemetry.satellites);
                vals[18] = b_gps;  cols[18] = (snap->telemetry.satellites > 0) ? 0x22C55E : 0xF59E0B;
                vals[21] = "0 m";  cols[21] = 0x38BDF8;
                vals[22] = b_sats; cols[22] = (snap->telemetry.satellites > 0) ? 0x22C55E : 0xEF4444;
            }

            for (int i = 0; i < 23; ++i) {
                if (w_tel_val[i]) {
                    tyvor_ui321_text(w_tel_val[i], vals[i]);
                    if (cols[i] != prev_tel_col[i]) {
                        prev_tel_col[i] = cols[i];
                        lv_obj_set_style_text_color(w_tel_val[i], lv_color_hex(cols[i]), 0);
                    }
                }
            }
        }
    }

    /* 6. Update STICK CAL / GIMBAL TEST Screen (Live Dual 2D Crosshairs + CH5 ARM + CH6) */
    if (figma_page == FIGMA_PAGE_STICK_CAL) {
        static int prev_cal_pct[6];
        static int prev_cal_arm = -1;
        if (page_changed) {
            for (int i = 0; i < 6; ++i) prev_cal_pct[i] = -9999;
            prev_cal_arm = -1;
        }
        int stm32_ok = (link_ok && snap && snap->input_valid);
        int pct[4];
        static const char *ch_pfx[4] = {"CH1:", "CH2:", "CH3:", "CH4:"};
        for (int i = 0; i < 4; ++i) {
            int16_t live_raw = gimbal_connected[i] ? gimbal_raw_val[i]
                                                   : (stm32_ok ? snap->inputs[i] : ((i == 2) ? -1000 : 0));
            int32_t v = gimbal_connected[i] ? gimbal_adc_filt[i]
                                            : (2048 + ((int32_t)live_raw * 1700) / 1000);
            if (os_stick_cal_active) {
                if (v < os_cal_live_min[i]) os_cal_live_min[i] = v;
                if (v > os_cal_live_max[i]) os_cal_live_max[i] = v;
            }
            pct[i] = ch_raw_to_pct(live_raw);
            if (pct[i] != prev_cal_pct[i]) {
                prev_cal_pct[i] = pct[i];
                if (w_cal_pct[i]) {
                    char pbuf[16];
                    snprintf(pbuf, sizeof(pbuf), "%s%d%%", ch_pfx[i], pct[i]);
                    tyvor_ui321_text(w_cal_pct[i], pbuf);
                }
            }
        }
        /* Left Gimbal Dot: X = CH4 (Yaw), Y = CH3 (Thr, + up) */
        if (w_cal_dot_l) {
            int lx = 33 + (pct[3] * 30) / 100;
            int ly = 33 - (pct[2] * 30) / 100;
            lv_obj_set_pos(w_cal_dot_l, SX(lx), SY(ly));
        }
        /* Right Gimbal Dot: X = CH1 (Roll), Y = CH2 (Pitch, + up) */
        if (w_cal_dot_r) {
            int rx = 33 + (pct[0] * 30) / 100;
            int ry = 33 - (pct[1] * 30) / 100;
            lv_obj_set_pos(w_cal_dot_r, SX(rx), SY(ry));
        }
        /* CH5 ARM live badge */
        int16_t ch5_raw = get_live_ch_raw(4, snap, link_ok);
        int ch5_pct = ch_raw_to_pct(ch5_raw);
        int ch5_armed = (ch5_raw >= -300) ? 1 : 0;
        if (ch5_pct != prev_cal_pct[4] || ch5_armed != prev_cal_arm) {
            prev_cal_pct[4] = ch5_pct;
            prev_cal_arm = ch5_armed;
            if (w_cal_arm_badge) {
                lv_obj_set_style_bg_color(w_cal_arm_badge,
                                          lv_color_hex(ch5_armed ? 0xDCFCE7 : 0xFEE2E2), 0);
            }
            if (w_cal_arm_lbl) {
                char abuf[24];
                snprintf(abuf, sizeof(abuf), "%s %+d%%",
                         ch5_armed ? "ARMED" : "DISARM", ch5_pct);
                tyvor_ui321_text(w_cal_arm_lbl, abuf);
                lv_obj_set_style_text_color(w_cal_arm_lbl,
                                            lv_color_hex(ch5_armed ? 0x15803D : 0xB91C1C), 0);
            }
        }
        /* CH6 live readout (when not actively recording cal) */
        if (!os_stick_cal_active && w_cal_ch6_lbl) {
            int ch6_pct = ch_raw_to_pct(get_live_ch_raw(5, snap, link_ok));
            if (ch6_pct != prev_cal_pct[5]) {
                prev_cal_pct[5] = ch6_pct;
                char c6buf[16];
                snprintf(c6buf, sizeof(c6buf), "CH6: %d%%", ch6_pct);
                tyvor_ui321_text(w_cal_ch6_lbl, c6buf);
            }
        }
    }

    /* 7. Update BIND Screen & Auto-Exit Bind Mode when setup finishes (RX bound or TX rebooted out of WiFi) */
    if (os_bind_active && link_ok) {
        int is_wifi_on = (strcmp(snap->model_name, "FM:WIFI ON") == 0);
        int is_rx_bound = (strcmp(snap->model_name, "FM:RX BOUND") == 0) ||
                          ((snap->telemetry.valid & (TYVOR_T_LQ | TYVOR_T_RSSI)) && snap->telemetry.lq > 0);
        if (is_wifi_on) {
            os_bind_saw_wifi_on = 1;
        } else if (!os_bind_saw_wifi_on && !is_rx_bound && now >= os_bind_until_ms) {
            /* Keep asserting 0xB1u every 700ms until STM32 confirms FM:WIFI ON */
            os_bind_until_ms = now + 700u;
            esp_send_quickset_cmd(0xB1u);
        }
        int setup_done = (is_rx_bound && (now - os_bind_started_ms >= 1500u)) ||
                         (os_bind_saw_wifi_on && !is_wifi_on &&
                          (now - os_bind_started_ms >= 3500u) &&
                          strncmp(snap->model_name, "FM:", 3) == 0);
        if (setup_done) {
            os_bind_active = 0;
            os_tx_wifi_on = 0;
            os_bind_saw_wifi_on = 0;
            os_bind_started_ms = 0u;
            esp_send_quickset_cmd(0xB0u); /* Ensure STM32 exits WiFi & resumes RF immediately */
            f_invalidate_page(FIGMA_PAGE_HOME);
            f_invalidate_page(FIGMA_PAGE_QUICKSET_MENU);
            f_invalidate_page(FIGMA_PAGE_BIND);
            if (figma_page == FIGMA_PAGE_BIND) {
                active_non_sleep_page = FIGMA_PAGE_HOME;
                f_open_page(FIGMA_PAGE_HOME);
            }
        }
    }
    if (figma_page == FIGMA_PAGE_FIND) {
        static int prev_find_key = -1;
        int phase = os_finder_active ? (int)((now / 240ULL) % 3ULL) : 3;
        int find_key = (os_finder_active ? 8 : 0) | phase;
        if (find_key != prev_find_key || page_changed) {
            prev_find_key = find_key;
            uint32_t c_in  = os_finder_active ? ((phase == 0) ? 0x16A34A : 0x86EFAC) : 0x60A5FA;
            uint32_t c_out = os_finder_active ? ((phase == 1) ? 0x16A34A : ((phase == 2) ? 0x86EFAC : 0xDCFCE7)) : 0xBFDBFE;
            for (int i = 0; i < 4; ++i) {
                if (!w_find_arcs[i]) continue;
                uint32_t c = (i == 1 || i == 2) ? c_in : c_out;
                lv_obj_set_style_arc_color(w_find_arcs[i], lv_color_hex(c), LV_PART_MAIN);
                lv_obj_set_style_arc_color(w_find_arcs[i], lv_color_hex(c), LV_PART_INDICATOR);
            }
            if (w_find_dot) {
                lv_obj_set_style_bg_color(w_find_dot,
                                          lv_color_hex(os_finder_active ? ((phase & 1) ? 0x16A34A : 0x86EFAC) : 0x94A3B8), 0);
            }
        }
    }
    if (figma_page == FIGMA_PAGE_BIND) {
        int rx_bound = link_ok && ((strcmp(snap->model_name, "FM:RX BOUND") == 0) ||
                                   ((snap->telemetry.valid & (TYVOR_T_LQ | TYVOR_T_RSSI)) && snap->telemetry.lq > 0));
        int wifi_on  = os_bind_active || os_tx_wifi_on || (link_ok && strcmp(snap->model_name, "FM:WIFI ON") == 0);

        static int prev_wave_key = -1;
        int phase = wifi_on ? (int)((now / 240ULL) % 3ULL) : (rx_bound ? 4 : 5);
        int wave_key = (rx_bound ? 16 : 0) | (wifi_on ? 8 : 0) | phase;
        if (wave_key != prev_wave_key || page_changed) {
            prev_wave_key = wave_key;
            uint32_t c_in  = rx_bound ? 0x16A34A : (wifi_on ? ((phase == 0) ? 0x1D4ED8 : 0x60A5FA) : 0x60A5FA);
            uint32_t c_out = rx_bound ? 0x86EFAC : (wifi_on ? ((phase == 1) ? 0x1D4ED8 : ((phase == 2) ? 0x60A5FA : 0xDBEAFE)) : 0xBFDBFE);
            for (int i = 0; i < 4; ++i) {
                if (!w_bind_arcs[i]) continue;
                uint32_t c = (i == 1 || i == 2) ? c_in : c_out;
                lv_obj_set_style_arc_color(w_bind_arcs[i], lv_color_hex(c), LV_PART_MAIN);
                lv_obj_set_style_arc_color(w_bind_arcs[i], lv_color_hex(c), LV_PART_INDICATOR);
            }
            if (w_bind_waves[0]) {
                lv_obj_set_style_bg_color(w_bind_waves[0], lv_color_hex(rx_bound ? 0xDCFCE7 : 0xCEE2FB), 0);
            }
            if (w_bind_waves[1]) {
                lv_obj_set_style_bg_color(w_bind_waves[1], lv_color_hex(rx_bound ? 0xBBF7D0 : 0xFFFFFF), 0);
                lv_obj_set_style_border_color(w_bind_waves[1], lv_color_hex(rx_bound ? 0x4ADE80 : 0x3B82F6), 0);
            }
            if (w_bind_ring) {
                lv_obj_set_style_bg_color(w_bind_ring, lv_color_hex(rx_bound ? 0x16A34A : 0x1D4ED8), 0);
            }
            if (w_bind_ring_lbl) {
                tyvor_ui321_text(w_bind_ring_lbl, rx_bound ? LV_SYMBOL_OK : LV_SYMBOL_WIFI);
            }
            if (w_bind_dot) {
                uint32_t dc = rx_bound ? 0x16A34A : (wifi_on ? ((phase & 1) ? 0x1D4ED8 : 0x3B82F6) : 0x94A3B8);
                lv_obj_set_style_bg_color(w_bind_dot, lv_color_hex(dc), 0);
            }
            if (w_bind_status_lbl) {
                tyvor_ui321_text(w_bind_status_lbl, rx_bound ? "LINKED" : (wifi_on ? "BINDING" : "READY"));
                lv_obj_set_style_text_color(w_bind_status_lbl,
                                            lv_color_hex(rx_bound ? 0x15803D : (wifi_on ? 0x1D4ED8 : 0x475569)), 0);
            }
            if (w_bind_btn) {
                lv_obj_set_style_bg_color(w_bind_btn, lv_color_hex(os_bind_active ? 0xDC2626 : 0x1D4ED8), 0);
            }
            if (w_bind_btn_lbl) {
                tyvor_ui321_text(w_bind_btn_lbl,
                                 os_bind_active ? (os_lang_vi ? LV_SYMBOL_CLOSE "  Dung" : LV_SYMBOL_CLOSE "  Stop")
                                                : LV_SYMBOL_WIFI "  Bind");
            }
        }
    }

    /* 8. Update ABOUT Screen (Live ELRS Power/Rate, Model, Gimbal Source, MCU Link v2) */
    if (figma_page == FIGMA_PAGE_ABOUT) {
        char elrs_info[32], mod_info[32], adc_info[32], link_info[32];
        f_about_format_vals(elrs_info, sizeof(elrs_info),
                            mod_info, sizeof(mod_info),
                            adc_info, sizeof(adc_info),
                            link_info, sizeof(link_info));
        const char *ab_vals[4] = {elrs_info, mod_info, adc_info, link_info};
        for (int i = 0; i < 4; ++i) {
            if (w_about_vals[i]) tyvor_ui321_text(w_about_vals[i], ab_vals[i]);
        }
    }

    /* 9. Update OFF-MODE USB-C CHARGING Screen (Breathing halo + live % + voltage) */
    if (figma_page == FIGMA_PAGE_CHARGING) {
        static uint64_t next_chg_anim_ms = 0u;
        if (now >= next_chg_anim_ms) {
            next_chg_anim_ms = now + 80u;
            int pct = g_esp_hw.valid ? calc_tx_bat_pct(g_esp_hw.tx_bat_mv) : -1;
            int is_full = (g_esp_hw.valid && (g_esp_hw.hw_flags & TYVOR_HW_FLAG_CHG_OK) &&
                           !(g_esp_hw.hw_flags & TYVOR_HW_FLAG_CHARGING)) || (pct >= 99);
            uint32_t ph = (uint32_t)(now % 2000u);
            int pulse_hi = (ph < 1000u) ? 1 : 0;
            uint32_t main_col = is_full ? 0x22C55E : ((pct >= 0 && pct <= 20) ? 0xF59E0B : 0x22C55E);
            uint32_t halo_bg  = is_full ? 0x052E16 : (pulse_hi ? 0x064E3B : 0x022C22);

            if (w_chg_halo) {
                lv_obj_set_style_bg_color(w_chg_halo, lv_color_hex(halo_bg), 0);
                lv_obj_set_style_border_color(w_chg_halo, lv_color_hex(pulse_hi ? main_col : 0x15803D), 0);
            }
            if (w_chg_arc) {
                int anim_pct = (pct >= 0) ? pct : (int)((now / 30u) % 100u);
                lv_arc_set_value(w_chg_arc, anim_pct);
                lv_obj_set_style_arc_color(w_chg_arc, lv_color_hex(main_col), LV_PART_INDICATOR);
            }
            if (w_chg_pct_lbl) {
                char pbuf[12];
                if (pct >= 0) snprintf(pbuf, sizeof(pbuf), "%d%%", pct);
                else          snprintf(pbuf, sizeof(pbuf), "--%%");
                tyvor_ui321_text(w_chg_pct_lbl, pbuf);
            }
            if (w_chg_volt_lbl) {
                char vbuf[16];
                if (g_esp_hw.valid && g_esp_hw.tx_bat_mv >= 2500u) {
                    snprintf(vbuf, sizeof(vbuf), "%u.%02u V",
                             (unsigned)(g_esp_hw.tx_bat_mv / 1000u),
                             (unsigned)((g_esp_hw.tx_bat_mv % 1000u) / 10u));
                } else {
                    snprintf(vbuf, sizeof(vbuf), "USB 5V");
                }
                tyvor_ui321_text(w_chg_volt_lbl, vbuf);
            }
            if (w_chg_status_lbl) {
                tyvor_ui321_text(w_chg_status_lbl,
                                 is_full ? (os_lang_vi ? "DAY PIN" : "CHARGED")
                                         : (os_lang_vi ? "DANG SAC" : "CHARGING"));
            }
            if (w_chg_status_dot) {
                lv_obj_set_style_bg_color(w_chg_status_dot,
                                          lv_color_hex((is_full || pulse_hi) ? main_col : 0x0F172A), 0);
            }
        }
    }

    /* 7. Update SLEEP / SCREEN SAVER: Unified 60.0 FPS Lifelike Multi-Mood Owl Eyes */
    if (figma_page == FIGMA_PAGE_SLEEP_SAVER && w_sleep_owl_img) {
        uint32_t phase_ms = (uint32_t)(now % 12000ULL);
        static uint64_t next_eye_60fps_ms = 0u;
        int st = 0;
        uint32_t mood_dt = 0u;
        int use_smooth = 0;
        int sm_close = 0, sm_gx16 = 0, sm_gy16 = 0;
        int sm_glow = 92 + (int)((now / 40ULL) % 12ULL);

        if (phase_ms < 1200u) {
            use_smooth = 1;
            if (phase_ms < 160u)      sm_gx16 = -(int)((phase_ms * 44u) / 160u);
            else if (phase_ms < 520u) sm_gx16 = -44;
            else if (phase_ms < 680u) sm_gx16 = -44 + (int)(((phase_ms - 520u) * 88u) / 160u);
            else if (phase_ms < 1020u) sm_gx16 = 44;
            else                      sm_gx16 = 44 - (int)(((phase_ms - 1020u) * 44u) / 180u);
        } else if (phase_ms < 1540u) {
            use_smooth = 1;
            uint32_t dt = phase_ms - 1200u;
            if (dt < 85u)       sm_close = (int)((dt * 100u) / 85u);
            else if (dt < 125u) sm_close = 100;
            else {
                uint32_t r = 340u - dt;
                sm_close = (int)((r * r * 100u) / (215u * 215u));
            }
        } else if (phase_ms < 3100u) {
            st = 5; mood_dt = phase_ms - 1540u;
        } else if (phase_ms < 3420u) {
            use_smooth = 1;
            uint32_t dt = phase_ms - 3100u;
            sm_close = (dt < 110u) ? (int)((dt * 100u) / 110u) : (int)(((320u - dt) * 100u) / 210u);
        } else if (phase_ms < 4100u) {
            use_smooth = 1;
            sm_gx16 = (phase_ms < 3750u) ? 28 : 0;
        } else if (phase_ms < 4750u) {
            st = 7; mood_dt = phase_ms - 4100u;
        } else if (phase_ms < 4950u) {
            use_smooth = 1;
        } else if (phase_ms < 6400u) {
            st = 6; mood_dt = phase_ms - 4950u;
        } else if (phase_ms < 6740u) {
            use_smooth = 1;
            uint32_t dt = phase_ms - 6400u;
            sm_close = (dt < 110u) ? (int)((dt * 100u) / 110u) : (int)(((340u - dt) * 100u) / 230u);
        } else if (phase_ms < 8500u) {
            st = 4; mood_dt = phase_ms - 6740u;
        } else if (phase_ms < 11550u) {
            st = 8; mood_dt = phase_ms - 8500u;
        } else {
            use_smooth = 1;
            uint32_t r = 12000u - phase_ms;
            sm_close = (int)((r * r * 100u) / (450u * 450u));
        }

        if (now >= next_eye_60fps_ms) {
            next_eye_60fps_ms = now + 16u;
            if (last_sleep_blink_stage != 99) {
                set_boot_eye_blink_stage(0);
                last_sleep_blink_stage = 99;
                lv_obj_invalidate(w_sleep_owl_img);
            }
            if (use_smooth) {
                render_boot_eyes_smooth(sm_close, sm_gx16, sm_gy16, sm_glow);
            } else {
                render_sleep_mood_smooth(st, mood_dt, now);
            }
            invalidate_owl_eye_strip(w_sleep_owl_img);
        }

        int z_step = (st == 8) ? (int)((phase_ms - 8620u) / 350u) % 4 : -1;
        if (z_step != last_sleep_zzz_step) {
            last_sleep_zzz_step = z_step;
            for (int i = 0; i < 3; ++i) {
                if (!w_sleep_zzz[i]) continue;
                if (z_step > i) lv_obj_remove_flag(w_sleep_zzz[i], LV_OBJ_FLAG_HIDDEN);
                else lv_obj_add_flag(w_sleep_zzz[i], LV_OBJ_FLAG_HIDDEN);
            }
        }

        int m_tick = (int)((now / 260ULL) & 1ULL);
        int m_key = (st * 2) + m_tick;
        if (m_key != last_sleep_mood_tick) {
            last_sleep_mood_tick = m_key;
            for (int i = 0; i < 3; ++i) {
                if (!w_sleep_happy[i]) continue;
                if (st == 5 && ((i + m_tick) % 2 == 0 || i == 0)) lv_obj_remove_flag(w_sleep_happy[i], LV_OBJ_FLAG_HIDDEN);
                else lv_obj_add_flag(w_sleep_happy[i], LV_OBJ_FLAG_HIDDEN);
            }
            for (int i = 0; i < 2; ++i) {
                if (!w_sleep_sad[i]) continue;
                if (st == 6 && i == m_tick) lv_obj_remove_flag(w_sleep_sad[i], LV_OBJ_FLAG_HIDDEN);
                else lv_obj_add_flag(w_sleep_sad[i], LV_OBJ_FLAG_HIDDEN);
            }
            for (int i = 0; i < 4; ++i) {
                if (!w_sleep_angry[i]) continue;
                if (st == 4 && m_tick == 1) lv_obj_remove_flag(w_sleep_angry[i], LV_OBJ_FLAG_HIDDEN);
                else lv_obj_add_flag(w_sleep_angry[i], LV_OBJ_FLAG_HIDDEN);
            }
        }
    }

    /* 8. Safety: THROTTLE WARNING Overlay (Figma SAOLALINK — THROTTLE WARNING) */
    int thr_pct = ch_raw_to_pct(get_live_ch_raw(2, snap, link_ok));
    int has_thr_src = (link_ok && snap && snap->input_valid) || gimbal_connected[2];
    int thr_high = has_thr_src && (thr_pct > -70) && !armed;
    if (has_thr_src && !thr_high) {
        thr_warn_dismissed = 1;
        if (w_thr_warn_overlay) {
            lv_obj_del(w_thr_warn_overlay);
            w_thr_warn_overlay = NULL;
            w_thr_warn_bar = NULL;
            w_thr_warn_pct = NULL;
        }
    } else if (thr_high && !thr_warn_dismissed && !sleep_active && figma_page != FIGMA_PAGE_STICK_CAL) {
        if (!w_thr_warn_overlay) {
            w_thr_warn_overlay = f_rect(lv_layer_top(), 0, 0, 320, 240, 0x020617, 170, 0, 0, 0);
            lv_obj_add_flag(w_thr_warn_overlay, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_t *card = f_rect(w_thr_warn_overlay, 24, 24, 272, 192, 0xFFFFFF, LV_OPA_COVER, 16, 2, 0xDC2626);
            lv_obj_t *ico_bg = f_rect(card, 114, 12, 44, 44, 0xFEE2E2, LV_OPA_COVER, 22, 2, 0xDC2626);
            f_icon_centered(ico_bg, LV_SYMBOL_WARNING, &lv_font_montserrat_20, 0xDC2626);
            f_label(card, 12, 62, 248, os_lang_vi ? "CANH BAO CAN GA" : "THROTTLE WARNING",
                    &lv_font_montserrat_14, 0xDC2626, LV_TEXT_ALIGN_CENTER);
            f_label(card, 12, 82, 248,
                    os_lang_vi ? "Ha can ga ve muc thap nhat!" : "Throttle not at zero! Lower stick.",
                    &lv_font_montserrat_12, 0x475569, LV_TEXT_ALIGN_CENTER);
            lv_obj_t *trk = f_rect(card, 24, 108, 224, 14, 0xE2E8F0, LV_OPA_COVER, 7, 1, 0xCBD5E1);
            w_thr_warn_bar = f_rect(trk, 0, 0, 112, 14, 0xDC2626, LV_OPA_COVER, 7, 0, 0);
            w_thr_warn_pct = f_label(card, 24, 126, 224, "THR: 0%",
                                     &lv_font_montserrat_12, 0xDC2626, LV_TEXT_ALIGN_CENTER);
            lv_obj_t *btn = f_rect(card, 66, 146, 140, 34, 0xDC2626, LV_OPA_COVER, 10, 0, 0);
            f_icon_centered(btn, os_lang_vi ? "Bo qua" : "Dismiss", &lv_font_montserrat_14, 0xFFFFFF);
            lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_ext_click_area(btn, 24);
            lv_obj_add_event_cb(btn, on_thr_warn_dismiss_cb, LV_EVENT_CLICKED, NULL);
        }
        if (w_thr_warn_bar && w_thr_warn_pct) {
            int pct01 = (thr_pct + 100) / 2;
            if (pct01 < 0) pct01 = 0;
            if (pct01 > 100) pct01 = 100;
            lv_obj_set_width(w_thr_warn_bar, SX((pct01 * 224) / 100));
            char wbuf[24];
            snprintf(wbuf, sizeof(wbuf), "THR: %d%% (%d)", pct01, thr_pct);
            tyvor_ui321_text(w_thr_warn_pct, wbuf);
        }
    }
}

void app_main(void) {
    ESP_LOGI(TAG, "TYVOR Transmitter OS (ESP32-S3 + Gimbal ADC + Owl Sleep) starting... reset_reason=%d",
             (int)esp_reset_reason());
    ESP_LOGI(TAG, "PSRAM initialized=%d size=%u bytes",
             esp_psram_is_initialized(), (unsigned)esp_psram_get_size());

    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES || nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_err);
    (void)tyvor_storage_init();
    os_config_load();

    uint64_t now = millis();
    boot_epoch_ms = now;
    last_user_activity_ms = now;
    uint64_t id = fresh_boot_id();
    uart_ready = init_uart();
#if TYVOR_V2_HARDWARE
    /* TYVOR PRO V2: GPIO17 = ESP_HEARTBEAT LED (D17); gimbals come from STM32F407 over Protocol v2 */
    {
        gpio_config_t hb_io = {
            .pin_bit_mask = (1ULL << ESP_HEARTBEAT_GPIO),
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        gpio_config(&hb_io);
        gpio_set_level(ESP_HEARTBEAT_GPIO, 1);
    }
    (void)init_gimbal_adc;
#else
    init_gimbal_adc();
#endif
    tyvor_async_tx_init(&tx_queue, tx_start, tx_state, tx_abort, NULL);
    tyvor_bench_transport_init(&uart_transport, write_uart, NULL, uart_ready);
    if (tyvor_ui_endpoint_init(&ui_endpoint, id, tyvor_bench_transport_write, &uart_transport, now) != 0) {
        abort();
    }
    tyvor_ui_endpoint_set_ext_rx(&ui_endpoint, on_esp_ext_hw_rx, NULL);

    amoled_co5300_init();
    amoled_touch_init();

    lv_init();
    lv_tick_set_cb(lvgl_tick_cb);

    tyvor_ui321_port_t port = {NULL, UI_W, UI_H, tft_write_region, ui_micros_cb};
    if (tyvor_ui321_init(&oxbot_ui, port, lvgl_draw_buffer, sizeof(lvgl_draw_buffer)) != 0) {
        ESP_LOGE(TAG, "tyvor_ui321_init failed");
        abort();
    }

    /* Native 1:1 462x346 RGB565 Full-Frame Double Buffers in 8MB Octal PSRAM (2x 319.7 KB):
     * Zero upscaling, razor-sharp native curves & anti-aliased fonts! */
    size_t fast_buf_sz = (size_t)UI_W * (size_t)UI_H * 2u; /* 319,704 bytes = full native 462x346 frame */
    void *dma_b1 = heap_caps_malloc(fast_buf_sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    void *dma_b2 = heap_caps_malloc(fast_buf_sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!dma_b1 || !dma_b2) {
        if (dma_b1) heap_caps_free(dma_b1);
        if (dma_b2) heap_caps_free(dma_b2);
        fast_buf_sz = 320u * 48u * 2u;
        dma_b1 = heap_caps_malloc(fast_buf_sz, MALLOC_CAP_8BIT);
        dma_b2 = heap_caps_malloc(fast_buf_sz, MALLOC_CAP_8BIT);
    }
    amoled_start_core1_pipeline();
    lv_display_set_color_format(oxbot_ui.display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(oxbot_ui.display, fast_rgb565_flush_cb);
    lv_display_add_event_cb(oxbot_ui.display, amoled_rounder_cb, LV_EVENT_INVALIDATE_AREA, NULL);
    if (dma_b1 && dma_b2) {
        lv_display_set_buffers(oxbot_ui.display, dma_b1, dma_b2, fast_buf_sz,
                               LV_DISPLAY_RENDER_MODE_PARTIAL);
        ESP_LOGI(TAG, "CO5300 Full-Frame PSRAM Double-Buffer ready: 2x %u bytes", (unsigned)fast_buf_sz);
    } else {
        if (dma_b1) heap_caps_free(dma_b1);
        if (dma_b2) heap_caps_free(dma_b2);
        size_t half_buf = (sizeof(lvgl_draw_buffer) / 2u) & ~3u;
        lv_display_set_buffers(oxbot_ui.display, lvgl_draw_buffer, lvgl_draw_buffer + half_buf,
                               half_buf, LV_DISPLAY_RENDER_MODE_PARTIAL);
    }

    touch_indev = lv_indev_create();
    lv_indev_set_type(touch_indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_display(touch_indev, oxbot_ui.display);
    lv_indev_set_read_cb(touch_indev, lvgl_touch_read_cb);
    lv_indev_set_scroll_limit(touch_indev, 6);
    lv_indev_set_scroll_throw(touch_indev, 12);

    /* Allocate 6 Pre-Transposed Native 462x346 Page Snapshots in 8MB Octal PSRAM (1.92 MB total) */
    for (int i = 0; i < TYVOR_SNAP_SLOTS; ++i) {
        page_native_snap[i] = (uint16_t *)heap_caps_malloc((size_t)UI_W * (size_t)UI_H * 2u,
                                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        page_snap_valid[i] = 0;
    }
    ESP_LOGI(TAG, "PSRAM Native Snapshot Compositor ready: %d slots x %u B (%.2f MB)",
             TYVOR_SNAP_SLOTS, (unsigned)((size_t)UI_W * (size_t)UI_H * 2u),
             (double)(TYVOR_SNAP_SLOTS * UI_W * UI_H * 2u) / (1024.0 * 1024.0));

    /* Run Full Hardware Bus & Cable Benchmarks (Flash QIO 80MHz, Octal PSRAM 80MHz, SRAM DMA, QSPI 40MHz, I2C 400kHz) */
    {
        /* 0. Flash QIO 80MHz sequential read (512 KB via XIP mmap) */
        const uint32_t *flash_p = (const uint32_t *)0x3C080020;
        uint32_t f_acc = 0;
        int64_t tf0 = esp_timer_get_time();
        for (size_t i = 0; i < (512u * 1024u) / 4u; ++i) f_acc ^= flash_p[i];
        int64_t tf1 = esp_timer_get_time();
        uint32_t fl_mb_s = (tf1 > tf0) ? (uint32_t)((512ULL * 1024ULL * 1000000ULL) / ((uint64_t)(tf1 - tf0) * 1024ULL * 1024ULL)) : 0;
        ESP_LOGI(TAG, "BENCH FLASH(80MHz QIO 512KB): read=%u MB/s (%lld us) chk=0x%08" PRIX32,
                 (unsigned)fl_mb_s, (long long)(tf1 - tf0), f_acc);

        /* 1. Octal PSRAM 80MHz sequential write, read & PSRAM->SRAM DMA memcpy (512 KB) */
        const size_t bench_sz = 512u * 1024u;
        uint32_t *pbuf = (uint32_t *)heap_caps_malloc(bench_sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (pbuf) {
            size_t words = bench_sz / 4u;
            int64_t tw0 = esp_timer_get_time();
            for (size_t i = 0; i < words; ++i) pbuf[i] = (uint32_t)i ^ 0xA5A55A5Au;
            int64_t tw1 = esp_timer_get_time();
            uint32_t acc = 0;
            int64_t tr0 = esp_timer_get_time();
            for (size_t i = 0; i < words; ++i) acc ^= pbuf[i];
            int64_t tr1 = esp_timer_get_time();
            int64_t tm0 = esp_timer_get_time();
            for (size_t off = 0; off < bench_sz; off += AMOLED_DMA_BUF_BYTES) {
                memcpy(amoled_dma_buf[0], ((const uint8_t *)pbuf) + off, AMOLED_DMA_BUF_BYTES);
            }
            int64_t tm1 = esp_timer_get_time();
            uint32_t wr_mb_s = (tw1 > tw0) ? (uint32_t)((bench_sz * 1000000ULL) / ((uint64_t)(tw1 - tw0) * 1024ULL * 1024ULL)) : 0;
            uint32_t rd_mb_s = (tr1 > tr0) ? (uint32_t)((bench_sz * 1000000ULL) / ((uint64_t)(tr1 - tr0) * 1024ULL * 1024ULL)) : 0;
            uint32_t mc_mb_s = (tm1 > tm0) ? (uint32_t)((bench_sz * 1000000ULL) / ((uint64_t)(tm1 - tm0) * 1024ULL * 1024ULL)) : 0;
            ESP_LOGI(TAG, "BENCH PSRAM(80MHz Octal 512KB): write=%u MB/s read=%u MB/s dma_copy=%u MB/s (%lld us) chk=0x%08" PRIX32,
                     (unsigned)wr_mb_s, (unsigned)rd_mb_s, (unsigned)mc_mb_s, (long long)(tm1 - tm0), acc);
            heap_caps_free(pbuf);
        }

        /* 1b. Internal SRAM DMA-to-DMA memcpy (512 KB via 32KB chunks) */
        int64_t ts0 = esp_timer_get_time();
        for (int k = 0; k < 16; ++k) memcpy(amoled_dma_buf[1], amoled_dma_buf[0], AMOLED_DMA_BUF_BYTES);
        int64_t ts1 = esp_timer_get_time();
        uint32_t sr_mb_s = (ts1 > ts0) ? (uint32_t)((512ULL * 1024ULL * 1000000ULL) / ((uint64_t)(ts1 - ts0) * 1024ULL * 1024ULL)) : 0;
        ESP_LOGI(TAG, "BENCH SRAM-DMA(Internal 512KB): memcpy=%u MB/s (%lld us)", (unsigned)sr_mb_s, (long long)(ts1 - ts0));

        /* 2. QSPI 40MHz AMOLED Full Viewport Transfer (462x346x2B = 319,704 B) */
        int64_t tq0 = esp_timer_get_time();
        co5300_fill_native_rect_be(AMOLED_SAFE_Y0, AMOLED_SAFE_Y0 + AMOLED_SAFE_H - 1,
                                   AMOLED_SAFE_X0, AMOLED_SAFE_X0 + AMOLED_SAFE_W - 1, 0x0000u);
        int64_t tq1 = esp_timer_get_time();
        uint32_t q_us = (uint32_t)(tq1 - tq0);
        uint32_t q_bytes = (uint32_t)AMOLED_SAFE_W * (uint32_t)AMOLED_SAFE_H * 2u;
        uint32_t q_kbps = (q_us > 0) ? (uint32_t)(((uint64_t)q_bytes * 1000ULL) / q_us) : 0;
        ESP_LOGI(TAG, "BENCH QSPI(40MHz %dx%d=%uB): %u.%02u ms (%u.%02u MB/s, max %u FPS)",
                 AMOLED_SAFE_W, AMOLED_SAFE_H, (unsigned)q_bytes,
                 (unsigned)(q_us / 1000u), (unsigned)((q_us % 1000u) / 10u),
                 (unsigned)(q_kbps / 1024u), (unsigned)(((q_kbps % 1024u) * 100u) / 1024u),
                 (q_us > 0) ? (unsigned)(1000000u / q_us) : 0u);

        /* 3. I2C 400kHz Touch Latency (20x probes/reads, internal pull-up=OFF) */
        if (touch_i2c_bus && touch_i2c_addr != 0) {
            uint32_t i2c_ok = 0, i2c_fail = 0;
            int64_t ti0 = esp_timer_get_time();
            for (int k = 0; k < 20; ++k) {
                if (i2c_master_probe(touch_i2c_bus, touch_i2c_addr, 20) == ESP_OK) i2c_ok++;
                else i2c_fail++;
            }
            int64_t ti1 = esp_timer_get_time();
            ESP_LOGI(TAG, "BENCH I2C(400kHz HW-PU addr=0x%02X): 20x probe ok=%u fail=%u avg=%lld us",
                     touch_i2c_addr, (unsigned)i2c_ok, (unsigned)i2c_fail, (long long)((ti1 - ti0) / 20));
        }
    }

    /* 1. Show ONLY TYVOR Logo + Blinking Owl Eyes on Startup */
    ESP_LOGI(TAG, "DIAG TE edges after init (200ms): %d (level=%d)",
             amoled_count_te_edges(200), gpio_get_level(AMOLED_TE_GPIO));
    run_tyvor_boot_splash();

    /* 2. Open Figma Home Screen IMMEDIATELY smooth (all 6 secondary PSRAM snapshots already pre-warmed behind Owl!) */
    amoled_border_be = __builtin_bswap16(0xB6BEu);
    amoled_capture_only = 0;
    amoled_capture_slot = tyvor_page_to_snap_slot(FIGMA_PAGE_HOME);
    f_open_page(FIGMA_PAGE_HOME);
    f_apply_screen_brightness(os_brightness_pct);
    lv_timer_handler();
    if (amoled_flush_idle_sem) {
        xSemaphoreTake(amoled_flush_idle_sem, portMAX_DELAY);
        xSemaphoreGive(amoled_flush_idle_sem);
    }
    vTaskDelay(pdMS_TO_TICKS(50));
    ESP_LOGI(TAG, "DIAG TE edges after HOME (200ms): %d (level=%d) page=%u sleep=%d br=%d",
             amoled_count_te_edges(200), gpio_get_level(AMOLED_TE_GPIO),
             figma_page, sleep_active, os_brightness_pct);
#if !TYVOR_V2_HARDWARE
    (void)tyvor_usb_hid_init();
#else
    /* TYVOR PRO V2: USB HID is on STM32 PA11/PA12; ESP32 GPIO19/20 (J32) stays native USB Serial/JTAG */
    (void)tyvor_usb_hid_init;
#endif

    now = millis();
    last_user_activity_ms = now;
    uint64_t next_ui_ms = now;
    uint64_t next_usb_hid_ms = now;
    uint64_t next_log_ms = now + 1000;
    uint64_t last_pin_check_ms = now;
    uint32_t last_model_id = 0;
    uint32_t last_model_rev = 0;
    uint8_t last_safety_state = 0xFFu;
    active_non_sleep_page = FIGMA_PAGE_HOME;

    int boot_btn_prev = 0;
    uint64_t boot_btn_down_ms = 0;
    int boot_btn_long_handled = 0;
    int prev_link_ready = 0;

    for (;;) {
        service_uart_bridge();
        now = millis();
        int ui_motion_now = (touch_down || g_trans.state == TYVOR_TRANS_DRAGGING || g_snap_anim.active || lv_anim_count_running() > 0) ? 1 : 0;
        if (g_snap_anim.active) {
            tyvor_snap_anim_step(now);
        }
#if !TYVOR_V2_HARDWARE
        if (!ui_motion_now) {
            service_gimbal_adc(now);
        }
#else
        (void)service_gimbal_adc;
        /* TYVOR PRO V2 Heartbeat LED (D17 on GPIO17): double-pulse when STM32 link ready, 1Hz otherwise */
        {
            uint32_t tm = (uint32_t)(now % 1000u);
            int hb = ui_endpoint.link.ready
                     ? ((tm < 100u || (tm >= 200u && tm < 300u)) ? 1 : 0)
                     : (tm < 500u ? 1 : 0);
            gpio_set_level(ESP_HEARTBEAT_GPIO, hb);
        }
#endif

        if (ui_endpoint.link.ready && !prev_link_ready) {
            prev_link_ready = 1;
            os_sync_all_to_stm32();
        } else if (!ui_endpoint.link.ready) {
            prev_link_ready = 0;
            os_boot_sync_step = -1;
        }
        os_sync_poll(now);

#if !TYVOR_V2_HARDWARE
        /* Automatic UART TX/RX crossover detection (17/18 <-> 18/17) if no frames received */
        if (ui_endpoint.link.parser.stats.frames == 0 && now - last_pin_check_ms >= 1500) {
            last_pin_check_ms = now;
            uart_swapped = !uart_swapped;
            int tx_pin = uart_swapped ? 18 : 17;
            int rx_pin = uart_swapped ? 17 : 18;
            ESP_LOGW(TAG, "No Protocol v2 frames yet; probing UART1 TX=%d RX=%d", tx_pin, rx_pin);
            (void)uart_set_pin(BRIDGE_UART, tx_pin, rx_pin, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
            gpio_set_pull_mode(rx_pin, GPIO_PULLUP_ONLY);
        }
#else
        (void)last_pin_check_ms;
        (void)uart_swapped;
#endif

        /* Handle ESP32-S3 BOOT Button (GPIO0, active LOW):
         *  - Short press: Wake from Sleep or cycle to next Figma screen
         *  - Hold (>= 600ms): Enter Sleep / Screen Saver immediately
         */
        int boot_btn = (gpio_get_level(GPIO_NUM_0) == 0);
        if (boot_btn && !boot_btn_prev) {
            boot_btn_down_ms = now;
            boot_btn_long_handled = 0;
            last_user_activity_ms = now;
        } else if (boot_btn && !boot_btn_long_handled && (now - boot_btn_down_ms >= 600)) {
            boot_btn_long_handled = 1;
            sleep_active = 1;
            f_open_page(FIGMA_PAGE_SLEEP_SAVER);
        } else if (!boot_btn && boot_btn_prev) {
            last_user_activity_ms = now;
            if (!boot_btn_long_handled && (now - boot_btn_down_ms >= 25)) {
                if (sleep_active) {
                    sleep_active = 0;
                    f_open_page(active_non_sleep_page);
                } else {
                    unsigned next_p = (figma_page + 1u) % FIGMA_PAGE_COUNT;
                    if (next_p != FIGMA_PAGE_SLEEP_SAVER) {
                        active_non_sleep_page = next_p;
                    }
                    f_open_page(next_p);
                }
            }
        }
        boot_btn_prev = boot_btn;

        /* Wake from sleep if STM32 safety/arm state changes (never hijack active page on CH9/CH10 model_id updates) */
        if (ui_endpoint.state.valid) {
            uint8_t sstate = ui_endpoint.state.snapshot.safety_state;
            if (last_safety_state != 0xFFu && sstate != last_safety_state) {
                last_user_activity_ms = now;
                if (sleep_active) {
                    sleep_active = 0;
                    f_open_page(active_non_sleep_page);
                }
            }
            last_safety_state = sstate;
            (void)last_model_id;
            (void)last_model_rev;
        }

        /* Auto-Sleep Screen Saver after configurable inactivity timeout (never while interacting) */
        now = millis();
        if (tyvor_usb_hid_take_connect_event()) {
            last_user_activity_ms = now;
            if (sleep_active) {
                sleep_active = 0;
                f_open_page(active_non_sleep_page);
            }
            os_usb_mode = TYVOR_USB_MODE_PROMPT;
            f_usb_modal_open();
        }
        if (tyvor_usb_hid_take_disconnect_event()) {
            f_usb_select_mode(TYVOR_USB_MODE_NONE);
        }
        if (os_usb_mode == TYVOR_USB_MODE_SIM && now >= next_usb_hid_ms) {
            next_usb_hid_ms = now + 10; /* 100 Hz USB-HID Simulator joystick stream */
            const tyvor_core_snapshot_t *snap = &ui_endpoint.state.snapshot;
            int valid = ui_endpoint.state.valid;
            int16_t c1 = get_live_ch_raw(0, snap, valid);
            int16_t c2 = get_live_ch_raw(1, snap, valid);
            int16_t c3 = get_live_ch_raw(2, snap, valid);
            int16_t c4 = get_live_ch_raw(3, snap, valid);
            int16_t c5 = get_live_ch_raw(4, snap, valid);
            int16_t c6 = get_live_ch_raw(5, snap, valid);
            uint8_t btns = 0;
            if (c5 > 250)  btns |= (1u << 0); /* Btn 1: ARM HIGH */
            if (c5 < -250) btns |= (1u << 1); /* Btn 2: DISARM LOW */
            if (get_live_ch_raw(6, snap, valid) > 250) btns |= (1u << 2);
            if (get_live_ch_raw(7, snap, valid) > 250) btns |= (1u << 3);
            if (get_live_ch_raw(9, snap, valid) > 250) btns |= (1u << 4);
            tyvor_usb_hid_send(c1, c2, c3, c4, c5, c6, btns);
        }

        /* Physical BTN_EXIT (STM32 PC5 via TYVOR_HW_FLAG_BTN_EXIT): wake Sleep, close modal/keyboard, or Back */
        {
            static uint8_t btn_exit_prev = 0u;
            uint8_t btn_exit_now = (ui_endpoint.link.ready && g_esp_hw.valid &&
                                    (g_esp_hw.hw_flags & TYVOR_HW_FLAG_BTN_EXIT)) ? 1u : 0u;
            if (btn_exit_now && !btn_exit_prev) {
                last_user_activity_ms = now;
                if (sleep_active) {
                    sleep_active = 0;
                    f_open_page(active_non_sleep_page);
                } else if (tyvor_keyboard_is_open()) {
                    tyvor_keyboard_close();
                } else if (w_usb_modal_overlay != NULL) {
                    f_usb_modal_close();
                } else if (os_model_modal_open) {
                    f_close_model_confirm_modal();
                } else if (figma_page == FIGMA_PAGE_CHANNELS && os_ch_edit_idx >= 0) {
                    os_ch_edit_idx = -1;
                    f_invalidate_page(FIGMA_PAGE_CHANNELS);
                    f_open_page(FIGMA_PAGE_CHANNELS);
                } else if (figma_page != FIGMA_PAGE_HOME && figma_page != FIGMA_PAGE_CHARGING) {
                    f_navigate_back();
                }
            }
            btn_exit_prev = btn_exit_now;
        }

        /* Off-Mode USB-C Charging Mode sync from STM32 (TYVOR_HW_FLAG_OFF_CHARGE) */
        int off_chg_now = (ui_endpoint.link.ready && g_esp_hw.valid &&
                           (g_esp_hw.hw_flags & TYVOR_HW_FLAG_OFF_CHARGE)) ? 1 : 0;
        if (off_chg_now && !esp_off_charging_active) {
            esp_off_charging_active = 1u;
            last_user_activity_ms = now;
            co5300_set_brightness(0x55u);
            f_open_page(FIGMA_PAGE_CHARGING);
        } else if (!off_chg_now && esp_off_charging_active) {
            esp_off_charging_active = 0u;
            f_apply_screen_brightness(os_brightness_pct);
            f_open_page(FIGMA_PAGE_HOME);
        }
        if (esp_off_charging_active) {
            static uint8_t chg_dimmed = 0u;
            int should_dim = (now >= last_user_activity_ms && (now - last_user_activity_ms) >= 15000ULL) ? 1 : 0;
            if (should_dim && !chg_dimmed) {
                chg_dimmed = 1u;
                co5300_set_brightness(0x10u);
            } else if (!should_dim && chg_dimmed) {
                chg_dimmed = 0u;
                co5300_set_brightness(0x55u);
            }
        }

        if (!esp_off_charging_active && os_sleep_timeout_sec > 0 && !sleep_active &&
            !touch_down && qs_slider_drag == 0 &&
            g_trans.state == TYVOR_TRANS_IDLE &&
            !os_stick_cal_active && !os_bind_active && !os_finder_active &&
            w_usb_modal_overlay == NULL && !tyvor_keyboard_is_open() && os_usb_mode != TYVOR_USB_MODE_SIM &&
            figma_page != FIGMA_PAGE_SLEEP_SAVER && figma_page != FIGMA_PAGE_CHARGING &&
            now >= last_user_activity_ms &&
            (now - last_user_activity_ms >= (uint64_t)os_sleep_timeout_sec * 1000ULL)) {
            ESP_LOGI("SLEEP", "Auto-sleep after %us idle (page=%u)", (unsigned)os_sleep_timeout_sec, figma_page);
            sleep_active = 1;
            f_open_page(FIGMA_PAGE_SLEEP_SAVER);
        }

        if (ui_motion_now || now >= next_ui_ms) {
            next_ui_ms = now + (ui_motion_now ? 0u : 4u); /* Unthrottled during swipe/anim, 250 Hz idle */
            /* Always-fast 15.2ms LUT transpose (eliminates 40.9ms 2D Bilinear settle spikes & redundant redraws) */
            int motion_now = ui_motion_now;
            amoled_fast_motion = 1;
            amoled_border_be = (figma_page == FIGMA_PAGE_CHARGING) ? 0x0000u
                               : ((figma_page == 0xFFu || figma_page == FIGMA_PAGE_SLEEP_SAVER)
                                  ? __builtin_bswap16(0x0083u)
                                  : __builtin_bswap16(0xB6BEu));
            /* Mirror idle full/partial page renders into PSRAM native snapshot for 60Hz zero-render swipes */
            amoled_capture_slot = (!g_trans_using_snap && !g_snap_anim.active &&
                                   g_trans.state == TYVOR_TRANS_IDLE && lv_anim_count_running() == 0)
                                  ? tyvor_page_to_snap_slot(figma_page) : -1;
            if (!motion_now) {
                f_update_live_ui(now);
            }
            if (!g_trans_using_snap && !g_snap_anim.active) {
                in_lvgl_handler = 1;
                int64_t t_lv0 = esp_timer_get_time();
                uint32_t lv_wait = lv_timer_handler();
                uint32_t lv_us = (uint32_t)(esp_timer_get_time() - t_lv0);
                lvgl_last_handler_us = lv_us;
                if (lv_us > lvgl_max_handler_us) lvgl_max_handler_us = lv_us;
                in_lvgl_handler = 0;
                (void)lv_wait;
            } else {
                /* Still poll CST9217 touch at full 250Hz+ during zero-LVGL-render snapshot swipes! */
                lv_indev_read(touch_indev);
            }
            uint32_t lv_wait = (g_trans_using_snap || g_snap_anim.active) ? 0u : 1u;
            if (deferred_clean_invalidated) {
                f_clean_invalidated_pages();
            }
            if (deferred_open_page >= 0) {
                int dp = deferred_open_page;
                int dx = deferred_enter_x;
                int dy = deferred_enter_y;
                int mx = deferred_mod_track_x;
                deferred_open_page = -1;
                deferred_mod_track_x = 0;
                if (dp == (int)FIGMA_PAGE_MODELS && mx != 0) {
                    f_refresh_models_page_dir(mx);
                } else {
                    f_open_page_dir((unsigned)dp, dx, dy);
                }
            }
            static uint64_t next_wdt_yield_ms = 0;
            if ((lv_wait > 0 && !touch_down && g_trans.state == TYVOR_TRANS_IDLE) ||
                now >= next_wdt_yield_ms) {
                next_wdt_yield_ms = now + 30;
                vTaskDelay(pdMS_TO_TICKS(1));
            }
        } else {
            taskYIELD();
        }

        if (now >= next_log_ms) {
            next_log_ms = now + 1000;
            /* AMOLED TE Auto-Recovery Watchdog: ONLY trigger if TE was previously pulsing (ever_seen=1)
             * and suddenly died for >= 3s (true panel UVLO), with 10s cooldown so it NEVER loops! */
            static uint32_t last_te_cnt = 0;
            static uint32_t last_fps_cnt = 0;
            static int te_dead_secs = 0;
            static uint64_t te_recover_cooldown_ms = 0;
            uint32_t cur_te = amoled_te_count;
            uint32_t te_hz = cur_te - last_te_cnt;
            uint32_t cur_fps = amoled_flush_frames;
            uint32_t fps = cur_fps - last_fps_cnt;
            last_fps_cnt = cur_fps;
            if (te_hz >= 45u) {
                amoled_te_ever_seen = 1; /* Confirmed real 60Hz TE signal (ignores stray EMI edges) */
            }
            if (amoled_te_ever_seen && te_hz == 0) {
                if (++te_dead_secs >= 3 && now >= te_recover_cooldown_ms) {
                    te_dead_secs = 0;
                    te_recover_cooldown_ms = now + 10000;
                    ESP_LOGW(TAG, "AMOLED TE dropped 60Hz->0Hz -> auto-recovering CO5300AF-51!");
                    amoled_need_reinit = 1;
                    lv_obj_t *scr = lv_screen_active();
                    if (scr) lv_obj_invalidate(scr);
                }
            } else {
                te_dead_secs = 0;
                last_te_cnt = cur_te;
            }
            static uint32_t last_comp_cnt = 0;
            uint32_t cur_comp = amoled_comp_frames;
            uint32_t comp_fps = cur_comp - last_comp_cnt;
            last_comp_cnt = cur_comp;
            uint32_t max_fl_us = amoled_max_flush_us;
            amoled_max_flush_us = 0;
            uint32_t max_lv_us = lvgl_max_handler_us;
            lvgl_max_handler_us = 0;
            size_t free_iram_kb = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024u;
            size_t free_psram_kb = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) / 1024u;
            unsigned c1_stk = amoled_flush_task_handle ? (unsigned)uxTaskGetStackHighWaterMark(amoled_flush_task_handle) : 0u;
            const tyvor_telemetry_view_t *tv = &ui_endpoint.state.snapshot.telemetry;
            ESP_LOGI(TAG, "DISP te=%uHz fps=%u(snap=%u) flush=%u.%ums(max=%u.%ums) lvgl_max=%u.%ums | HEAP iram=%uKB psram=%uKB c1_stk=%uB",
                     (unsigned)te_hz, (unsigned)fps, (unsigned)comp_fps,
                     (unsigned)(amoled_last_flush_us / 1000u), (unsigned)((amoled_last_flush_us % 1000u) / 100u),
                     (unsigned)(max_fl_us / 1000u), (unsigned)((max_fl_us % 1000u) / 100u),
                     (unsigned)(max_lv_us / 1000u), (unsigned)((max_lv_us % 1000u) / 100u),
                     (unsigned)free_iram_kb, (unsigned)free_psram_kb, c1_stk);
            (void)tv;
        }
    }
}
