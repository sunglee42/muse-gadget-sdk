/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/*
 * VIEWE SmartRing: 466x466 CO5300 QSPI AMOLED, I2C touch and a PDM mic.
 * Board wiring: VIEWE SmartRing V1.1 SPEC, sections 2.2 and 2.3, and
 * https://github.com/VIEWESMART/VIEWE-SMARTRING/tree/main/schematic
 * The V1.1 spec names CST9217; VIEWE's SmartRing demo uses CST816S at 0x15.
 */
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_pdm.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_co5300.h"
#include "esp_lcd_touch_cst816s.h"
#include "esp_lcd_touch_cst9217.h"
#include "esp_lv_adapter.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "muse_audio.h"
#include "muse_board.h"
#include "muse_lcd_bands.h"
#include "muse_mem.h"

static const char *TAG = "viewe_smartring";

#define LCD_HOST SPI2_HOST
#define LCD_RES 466
#define LCD_GAP_X 6  /* SmartRing vendor panel sequence starts CASET at column 6. */
#define LCD_CS GPIO_NUM_7
#define LCD_SCLK GPIO_NUM_13
#define LCD_D0 GPIO_NUM_12
#define LCD_D1 GPIO_NUM_8
#define LCD_D2 GPIO_NUM_14
#define LCD_D3 GPIO_NUM_9
#define LCD_RST GPIO_NUM_11
#define LCD_VCI_EN GPIO_NUM_40
#define TOUCH_SDA GPIO_NUM_41
#define TOUCH_SCL GPIO_NUM_45
#define TOUCH_RST GPIO_NUM_46
#define TOUCH_INT GPIO_NUM_42
#define MIC_CLK GPIO_NUM_48
#define MIC_DATA GPIO_NUM_47

#define DRAW_BUF_LINES 118
#define LCD_CHUNK_BYTES (LCD_RES * 8 * 2)

static esp_lcd_panel_handle_t s_panel;
static esp_lcd_panel_io_handle_t s_io;
static i2s_chan_handle_t s_mic;

static esp_err_t init(void)
{
    const gpio_config_t en_cfg = {
        .pin_bit_mask = 1ULL << LCD_VCI_EN,
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&en_cfg), TAG, "panel power GPIO");
    ESP_RETURN_ON_ERROR(gpio_set_level(LCD_VCI_EN, 1), TAG, "panel power on");
    vTaskDelay(pdMS_TO_TICKS(20));

    return ESP_OK;
}

/* The CO5300 needs even-aligned update windows. */
static void round_area(lv_event_t *e)
{
    lv_area_t *a = lv_event_get_param(e);
    a->x1 &= ~1;
    a->y1 &= ~1;
    a->x2 |= 1;
    a->y2 |= 1;
}

/* A CO5300 command over QSPI, sent between flush bands so it never lands in
 * the middle of a pixel write. */
static void send_brightness(void *level)
{
    esp_lcd_panel_co5300_set_brightness(s_panel, *(const uint8_t *)level);
}

static void send_sleep(void *sleep)
{
    const int command = *(const bool *)sleep ? 0x10 : 0x11;
    esp_lcd_panel_io_tx_param(s_io, (0x02 << 24) | (command << 8), NULL, 0);
}

static lv_indev_t *start_touch(lv_display_t *disp)
{
    const i2c_master_bus_config_t i2c_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = TOUCH_SDA,
        .scl_io_num = TOUCH_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus;
    const esp_err_t bus_err = i2c_new_master_bus(&i2c_cfg, &bus);
    if (bus_err != ESP_OK) {
        ESP_LOGW(TAG, "Touch I2C bus setup failed: %s", esp_err_to_name(bus_err));
        return NULL;
    }
    const gpio_config_t reset_cfg = {
        .pin_bit_mask = 1ULL << TOUCH_RST,
        .mode = GPIO_MODE_OUTPUT,
    };
    if (gpio_config(&reset_cfg) != ESP_OK || gpio_set_level(TOUCH_RST, 0) != ESP_OK) {
        ESP_LOGW(TAG, "Touch reset GPIO setup failed");
        i2c_del_master_bus(bus);
        return NULL;
    }
    vTaskDelay(pdMS_TO_TICKS(10));
    if (gpio_set_level(TOUCH_RST, 1) != ESP_OK) {
        ESP_LOGW(TAG, "Touch reset release failed");
        i2c_del_master_bus(bus);
        return NULL;
    }
    vTaskDelay(pdMS_TO_TICKS(100));

    const esp_lcd_panel_io_i2c_config_t cst816 = ESP_LCD_TOUCH_IO_I2C_CST816S_CONFIG();
    const esp_lcd_panel_io_i2c_config_t cst9217 = ESP_LCD_TOUCH_IO_I2C_CST9217_CONFIG();
    const esp_err_t probe816 = i2c_master_probe(bus, cst816.dev_addr, 50);
    const esp_err_t probe9217 = i2c_master_probe(bus, cst9217.dev_addr, 50);
    ESP_LOGI(TAG, "Touch I2C probe 0x%02x: %s, 0x%02x: %s",
             (unsigned)cst816.dev_addr, esp_err_to_name(probe816),
             (unsigned)cst9217.dev_addr, esp_err_to_name(probe9217));

    if (probe816 != ESP_OK && probe9217 != ESP_OK) {
        i2c_del_master_bus(bus);
        return NULL;
    }
    const bool use_cst816 = probe816 == ESP_OK;
    esp_lcd_panel_io_i2c_config_t io_cfg = use_cst816 ? cst816 : cst9217;
    io_cfg.scl_speed_hz = 400000;
    esp_lcd_panel_io_handle_t io;
    esp_err_t err = esp_lcd_new_panel_io_i2c(bus, &io_cfg, &io);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Touch I2C setup failed: %s", esp_err_to_name(err));
        i2c_del_master_bus(bus);
        return NULL;
    }

    const esp_lcd_touch_config_t tp_cfg = {
        .x_max = LCD_RES,
        .y_max = LCD_RES,
        .rst_gpio_num = GPIO_NUM_NC, /* already reset before probing */
        .int_gpio_num = TOUCH_INT,
        .levels.interrupt = 0,
    };
    esp_lcd_touch_handle_t tp;
    err = use_cst816 ? esp_lcd_touch_new_i2c_cst816s(io, &tp_cfg, &tp)
                     : esp_lcd_touch_new_i2c_cst9217(io, &tp_cfg, &tp);
    const char *driver = use_cst816 ? "CST816S" : "CST9217";
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "%s init failed: %s", driver, esp_err_to_name(err));
        esp_lcd_panel_io_del(io);
        i2c_del_master_bus(bus);
        return NULL;
    }

    const esp_lv_adapter_touch_config_t lvgl_cfg = ESP_LV_ADAPTER_TOUCH_DEFAULT_CONFIG(disp, tp);
    lv_indev_t *indev = esp_lv_adapter_register_touch(&lvgl_cfg);
    if (!indev) {
        ESP_LOGW(TAG, "%s LVGL registration failed", driver);
        esp_lcd_touch_del(tp);
        esp_lcd_panel_io_del(io);
        i2c_del_master_bus(bus);
        return NULL;
    }
    ESP_LOGI(TAG, "Touch ready: %s at 0x%02x", driver, (unsigned)io_cfg.dev_addr);
    return indev;
}

/* muse_lcd_bands_register takes over the panel IO's color-done callback and,
 * with the bands, needs the bus set up on the same core as the UI task. */
static lv_display_t *display_start(lv_indev_t **touch)
{
    const spi_bus_config_t bus =
        CO5300_PANEL_BUS_QSPI_CONFIG(LCD_SCLK, LCD_D0, LCD_D1, LCD_D2, LCD_D3, LCD_CHUNK_BYTES);
    if (spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) {
        ESP_LOGE(TAG, "spi bus");
        return NULL;
    }
    const esp_lcd_panel_io_spi_config_t io_cfg = CO5300_PANEL_IO_QSPI_CONFIG(LCD_CS, NULL, NULL);
    if (esp_lcd_new_panel_io_spi(LCD_HOST, &io_cfg, &s_io) != ESP_OK) {
        ESP_LOGE(TAG, "panel io");
        return NULL;
    }
    co5300_vendor_config_t vendor_cfg = { .flags.use_qspi_interface = 1 };
    const esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config = &vendor_cfg,
    };
    if (esp_lcd_new_panel_co5300(s_io, &panel_cfg, &s_panel) != ESP_OK) {
        ESP_LOGE(TAG, "co5300");
        return NULL;
    }
    if (esp_lcd_panel_reset(s_panel) != ESP_OK ||
        esp_lcd_panel_init(s_panel) != ESP_OK ||
        esp_lcd_panel_set_gap(s_panel, LCD_GAP_X, 0) != ESP_OK ||
        esp_lcd_panel_disp_on_off(s_panel, true) != ESP_OK) {
        ESP_LOGE(TAG, "panel initialization failed");
        return NULL;
    }
    esp_lcd_panel_co5300_set_brightness(s_panel, 63);

    esp_lv_adapter_config_t adapter_cfg = ESP_LV_ADAPTER_DEFAULT_CONFIG();
    adapter_cfg.task_core_id = MUSE_UI_CORE;
    adapter_cfg.task_priority = MUSE_UI_PRIORITY;
    if (esp_lv_adapter_init(&adapter_cfg) != ESP_OK) {
        return NULL;
    }
    const esp_lv_adapter_display_config_t disp_cfg = {
        .panel = s_panel,
        .panel_io = s_io,
        .profile = {
            .interface = ESP_LV_ADAPTER_PANEL_IF_OTHER,
            .rotation = ESP_LV_ADAPTER_ROTATE_0,
            .hor_res = LCD_RES,
            .ver_res = LCD_RES,
        },
        .tear_avoid_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_NONE,
    };
    lv_display_t *disp = muse_lcd_bands_register(disp_cfg, DRAW_BUF_LINES, LCD_CHUNK_BYTES);
    if (!disp) {
        return NULL;
    }
    muse_lcd_bands_set_gap(LCD_GAP_X, 0);
    lv_display_add_event_cb(disp, round_area, LV_EVENT_INVALIDATE_AREA, NULL);

    *touch = start_touch(disp);
    if (!*touch) {
        ESP_LOGW(TAG, "Touch unavailable; starting display without touch");
    }
    if (esp_lv_adapter_start() != ESP_OK) {
        ESP_LOGE(TAG, "LVGL adapter start failed");
        return NULL;
    }
    return disp;
}

static bool display_lock(int timeout_ms)
{
    return esp_lv_adapter_lock(timeout_ms) == ESP_OK;
}

/* AMOLED: no backlight pin, brightness is the panel's 0x51 command. */
static void set_brightness(int pct)
{
    uint8_t level = (uint8_t)pct;
    muse_lcd_bands_run(send_brightness, &level);
}

/* SLPIN/SLPOUT: GRAM is kept. */
static void panel_sleep(bool sleep)
{
    muse_lcd_bands_run(send_sleep, &sleep);
    vTaskDelay(pdMS_TO_TICKS(120));   /* settle before the next command */
}

static esp_err_t mic_init(void)
{
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    channel.dma_desc_num = 4;
    channel.dma_frame_num = MUSE_AUDIO_CHUNK;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&channel, NULL, &s_mic), TAG, "PDM microphone channel");

    /* The MSM261D4030H1CPM's L/R pin is grounded (VIEWE schematic 6_MIC).
     * The ESP32-S3's I2S0 converts the left-slot PDM signal to PCM. */
    const i2s_pdm_rx_config_t pdm = {
        .clk_cfg = I2S_PDM_RX_CLK_DEFAULT_CONFIG(MUSE_AUDIO_RATE),
        .slot_cfg = I2S_PDM_RX_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .clk = MIC_CLK,
            .din = MIC_DATA,
        },
    };
    esp_err_t err = i2s_channel_init_pdm_rx_mode(s_mic, &pdm);
    if (err != ESP_OK) {
        i2s_del_channel(s_mic);
        s_mic = NULL;
    }
    ESP_RETURN_ON_ERROR(err, TAG, "PDM microphone mode");
    return ESP_OK;
}

static esp_err_t mic_power(bool on)
{
    return on ? i2s_channel_enable(s_mic) : i2s_channel_disable(s_mic);
}

static esp_err_t mic_read(int16_t *mono, size_t frames)
{
    size_t bytes_read = 0;
    const size_t size = frames * sizeof(*mono);
    esp_err_t err = i2s_channel_read(s_mic, mono, size, &bytes_read, 100);
    if (err != ESP_OK) {
        return err;
    }
    return bytes_read == size ? ESP_OK : ESP_ERR_INVALID_SIZE;
}

static unsigned poll_buttons(void)
{
    /* This profile uses the touchscreen and exposes no physical keys. */
    return 0;
}

static const muse_board_t s_board = {
    .name = "VIEWE SmartRing",
    .width = LCD_RES,
    .height = LCD_RES,
    .round = true,
    .touch = true,
    .touch_talk = true,
    .pairing_on_screen = true,
    .diagonal_in = 1.75f,
    /* Match the Plus's relative position below the caption on this round panel. */
    .talk_hint = {LV_ALIGN_CENTER, 0, LCD_RES * 132 / 360},
    .frame_ms = 40,
    .init = init,
    .display_start = display_start,
    .display_lock = display_lock,
    .display_unlock = esp_lv_adapter_unlock,
    .set_brightness = set_brightness,
    .panel_sleep = panel_sleep,
    .poll_buttons = poll_buttons,
    .mic_init = mic_init,
    .mic_power = mic_power,
    .mic_read = mic_read,
};

const muse_board_t *muse_board_get(void)
{
    return &s_board;
}
