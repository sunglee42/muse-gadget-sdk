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
 * Waveshare ESP32-S3-RLCD-4.2: ESP32-S3-WROOM-1-N16R8 (16 MB flash, 8 MB
 * octal PSRAM, native USB), 4.2" 400x300 reflective LCD with an ST7305 on SPI
 * (no backlight, no touch; its TE line on GPIO6 is unused), ES8311 speaker
 * codec (amp enable on GPIO46) and ES7210 dual mic on one I2S bus, I2C on
 * GPIO13/14. BOOT (GPIO0) is the talk button; PWR switches the board on and
 * off in hardware, so there is no software power-off (power_off NULL). Not
 * used here: the KEY button (GPIO18), the 18650 holder's voltage divider
 * (GPIO4), the PCF85063 RTC, the SHTC3 sensor and the TF slot.
 *
 * Pins, the panel's init sequence (waveshare_s3_rlcd42_init.h) and its
 * landscape packed-pixel layout are from Waveshare's Apache-2.0 examples for
 * the board (waveshareteam/ESP32-S3-RLCD-4.2 at
 * 53d236e9e34da88e90733a863b818aad2f7ced87): examples/esp-idf/09_LVGL_V9_Test
 * (main/user_config.h; components/port_bsp/display_bsp.cpp, RLCD_Init() and
 * RLCD_SetLandscapePixel()). The codec pins are its 07_Audio_Test
 * codec_board/board_cfg.txt entry S3_RLCD_4_2.
 */
#include <string.h>

#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#if CONFIG_MUSE_RLCD42_EXTRA
#include "driver/i2s_tdm.h"
#include "driver/usb_serial_jtag.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#endif
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_codec_dev_defaults.h"
#include "esp_heap_caps.h"
#include "esp_lcd_io_spi.h"
#include "esp_lcd_panel_io.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "muse_audio.h"
#include "muse_audio_dma.h"
#include "muse_board.h"
#include "muse_mem.h"
#include "waveshare_s3_rlcd42_init.h"

#define LCD_HOST SPI2_HOST
#define LCD_PIN_SCLK 11
#define LCD_PIN_MOSI 12
#define LCD_PIN_CS 40
#define LCD_PIN_DC 5
#define LCD_PIN_RST 41
#define LCD_PCLK_HZ (24 * 1000 * 1000)
#define LCD_H_RES 400
#define LCD_V_RES 300
#define LCD_FB_SIZE (LCD_H_RES * LCD_V_RES / 8)
#define DRAW_ROWS 24
#define PA_GPIO 46
#define I2S_MCLK 16
#define I2S_BCLK 9
#define I2S_WS 45
#define I2S_DOUT 8
#define I2S_DIN 10

static const char *TAG = "rlcd42";
static esp_lcd_panel_io_handle_t s_io;
static uint8_t *s_fb;
static i2c_master_bus_handle_t s_i2c;
static muse_gpio_button_t s_boot;
#if CONFIG_MUSE_RLCD42_EXTRA
#define TALK_GPIO GPIO_NUM_18
static muse_gpio_button_t s_talk;
#endif
static SemaphoreHandle_t s_lv_lock;
static SemaphoreHandle_t s_started;
static lv_display_t *s_display;

static esp_err_t panel_init(void)
{
    gpio_config_t rst_cfg = {
        .pin_bit_mask = 1ULL << LCD_PIN_RST,
        .mode = GPIO_MODE_OUTPUT,
    };
    esp_err_t err = gpio_config(&rst_cfg);
    if (err == ESP_OK) {
        gpio_set_level(LCD_PIN_RST, 1);
        vTaskDelay(pdMS_TO_TICKS(50));
        gpio_set_level(LCD_PIN_RST, 0);
        vTaskDelay(pdMS_TO_TICKS(20));
        gpio_set_level(LCD_PIN_RST, 1);
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    spi_bus_config_t bus_cfg = {
        .sclk_io_num = LCD_PIN_SCLK,
        .mosi_io_num = LCD_PIN_MOSI,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = LCD_FB_SIZE,
    };
    if (err == ESP_OK) err = spi_bus_initialize(LCD_HOST, &bus_cfg, SPI_DMA_CH_AUTO);
    esp_lcd_panel_io_spi_config_t io_cfg = {
        .cs_gpio_num = LCD_PIN_CS,
        .dc_gpio_num = LCD_PIN_DC,
        .spi_mode = 0,
        .pclk_hz = LCD_PCLK_HZ,
        .trans_queue_depth = 4,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    if (err == ESP_OK) {
        err = esp_lcd_new_panel_io_spi(LCD_HOST, &io_cfg, &s_io);
    }
    for (size_t i = 0; err == ESP_OK && i < sizeof(s_st7305_init) / sizeof(s_st7305_init[0]); i++) {
        const st7305_cmd_t *c = &s_st7305_init[i];
        err = esp_lcd_panel_io_tx_param(s_io, c->cmd, c->data, c->len);
        if (err == ESP_OK && c->delay_ms) vTaskDelay(pdMS_TO_TICKS(c->delay_ms));
    }
    if (err != ESP_OK) return err;
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(s_io, 0x38, NULL, 0), TAG, "mono mode");
    return esp_lcd_panel_io_tx_param(s_io, 0x29, NULL, 0);
}

static const uint8_t s_bayer[64] = {
     0, 32,  8, 40,  2, 34, 10, 42,
    48, 16, 56, 24, 50, 18, 58, 26,
    12, 44,  4, 36, 14, 46,  6, 38,
    60, 28, 52, 20, 62, 30, 54, 22,
     3, 35, 11, 43,  1, 33,  9, 41,
    51, 19, 59, 27, 49, 17, 57, 25,
    15, 47,  7, 39, 13, 45,  5, 37,
    63, 31, 55, 23, 61, 29, 53, 21,
};

static void rlcd_set_pixel(int x, int y, uint16_t px)
{
    if (x < 0 || x >= LCD_H_RES || y < 0 || y >= LCD_V_RES) return;
    int r = (px >> 11) & 0x1F, g = (px >> 5) & 0x3F, b = px & 0x1F;
    int lum = (r * 255 / 31) * 299 / 1000 + (g * 255 / 63) * 587 / 1000 +
              (b * 255 / 31) * 114 / 1000;
    bool black = lum < s_bayer[(y & 7) * 8 + (x & 7)] * 4 + 2;
    int inv_y = LCD_V_RES - 1 - y;
    int idx = (x >> 1) * (LCD_V_RES >> 2) + (inv_y >> 2);
    uint8_t bit = (uint8_t)(1 << (7 - (((inv_y & 3) << 1) | (x & 1))));
    if (black) s_fb[idx] &= (uint8_t)~bit;
    else s_fb[idx] |= bit;
}

static void flush(lv_display_t *disp, const lv_area_t *area, uint8_t *data)
{
    const uint16_t *pixels = (const uint16_t *)data;
    const uint32_t stride = lv_draw_buf_width_to_stride(lv_area_get_width(area),
                                                        LV_COLOR_FORMAT_RGB565) / sizeof(*pixels);
    for (int y = area->y1; y <= area->y2; ++y) {
        for (int x = area->x1; x <= area->x2; ++x) {
            rlcd_set_pixel(x, y, pixels[x - area->x1]);
        }
        pixels += stride;
    }
    /* The panel needs a full packed frame. Send once per LVGL refresh, after
     * all dirty strips are merged. tx_param is synchronous. */
    if (lv_display_flush_is_last(disp)) {
        esp_err_t err = esp_lcd_panel_io_tx_param(s_io, 0x2A, (const uint8_t[]){0x12, 0x2A}, 2);
        if (err == ESP_OK) err = esp_lcd_panel_io_tx_param(s_io, 0x2B, (const uint8_t[]){0, 0xC7}, 2);
        if (err == ESP_OK) err = esp_lcd_panel_io_tx_param(s_io, 0x2C, s_fb, LCD_FB_SIZE);
        if (err != ESP_OK) ESP_LOGW(TAG, "flush: %s", esp_err_to_name(err));
    }
    lv_display_flush_ready(disp);
}

static uint32_t tick_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static esp_err_t start_panel(void)
{
    s_fb = heap_caps_malloc(LCD_FB_SIZE, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    const uint32_t draw_size = LCD_H_RES * DRAW_ROWS * sizeof(uint16_t);
    void *draw = heap_caps_malloc(draw_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_RETURN_ON_FALSE(s_fb && draw, ESP_ERR_NO_MEM, TAG, "display buffers");
    memset(s_fb, 0xFF, LCD_FB_SIZE);
    ESP_RETURN_ON_ERROR(panel_init(), TAG, "panel init");
    lv_init();
    lv_tick_set_cb(tick_ms);
    s_display = lv_display_create(LCD_H_RES, LCD_V_RES);
    ESP_RETURN_ON_FALSE(s_display, ESP_ERR_NO_MEM, TAG, "LVGL display");
    lv_display_set_color_format(s_display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(s_display, draw, NULL, draw_size, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(s_display, flush);
    ESP_LOGI(TAG, "ST7305 400x300 LVGL display ready");
    return ESP_OK;
}

static void lvgl_task(void *arg)
{
    (void)arg;
    const esp_err_t err = start_panel();
    xSemaphoreGive(s_started);
    if (err != ESP_OK) {
        vTaskDelete(NULL);
        return;
    }
    for (;;) {
        xSemaphoreTakeRecursive(s_lv_lock, portMAX_DELAY);
        uint32_t ms = lv_timer_handler();
        xSemaphoreGiveRecursive(s_lv_lock);
        ms = ms < 5 ? 5 : ms > 50 ? 50 : ms;
        vTaskDelay(pdMS_TO_TICKS(ms) ? pdMS_TO_TICKS(ms) : 1);
    }
}

static lv_display_t *display_start(lv_indev_t **touch)
{
    *touch = NULL;
    s_lv_lock = xSemaphoreCreateRecursiveMutex();
    s_started = xSemaphoreCreateBinary();
    if (!s_lv_lock || !s_started ||
        xTaskCreatePinnedToCoreWithCaps(lvgl_task, "lvgl", 8192, NULL, MUSE_UI_PRIORITY,
                                        NULL, MUSE_UI_CORE, MUSE_BIG_CAPS) != pdPASS) {
        return NULL;
    }
    xSemaphoreTake(s_started, portMAX_DELAY);
    return s_display;
}

static bool display_lock(int timeout_ms)
{
    return xSemaphoreTakeRecursive(s_lv_lock, timeout_ms < 0 ? portMAX_DELAY :
                                   pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

static void display_unlock(void)
{
    xSemaphoreGiveRecursive(s_lv_lock);
}

#if CONFIG_MUSE_RLCD42_EXTRA
/* Waveshare's 03_ADC_Test measures VBAT on ADC1 channel 3 through a 3:1 divider. */
#define BAT_ADC ADC_CHANNEL_3
static adc_oneshot_unit_handle_t s_battery_adc;
static adc_cali_handle_t s_battery_cali;

static esp_err_t battery_init(void)
{
    const adc_oneshot_unit_init_cfg_t unit = { .unit_id = ADC_UNIT_1 };
    const adc_oneshot_chan_cfg_t channel = {
        .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12,
    };
    const adc_cali_curve_fitting_config_t cali = {
        .unit_id = ADC_UNIT_1, .chan = BAT_ADC,
        .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12,
    };
    ESP_RETURN_ON_ERROR(adc_oneshot_new_unit(&unit, &s_battery_adc), TAG, "battery ADC");
    ESP_RETURN_ON_ERROR(adc_oneshot_config_channel(s_battery_adc, BAT_ADC, &channel), TAG, "battery channel");
    return adc_cali_create_scheme_curve_fitting(&cali, &s_battery_cali);
}

static esp_err_t read_power(muse_power_t *out)
{
    *out = (muse_power_t){ .battery_pct = -1, .usb = usb_serial_jtag_is_connected() };
    if (!s_battery_cali) return ESP_OK;

    int sum = 0;
    for (int i = 0; i < 8; ++i) {
        int raw;
        ESP_RETURN_ON_ERROR(adc_oneshot_read(s_battery_adc, BAT_ADC, &raw), TAG, "battery ADC read");
        sum += raw;
    }
    int mv;
    ESP_RETURN_ON_ERROR(adc_cali_raw_to_voltage(s_battery_cali, sum / 8, &mv), TAG, "battery calibration");
    mv *= 3;
    if (mv >= 2500 && mv <= 4350) {
        out->battery_mv = mv;
        /* Use the same voltage-to-percent endpoints as the factory demo. */
        out->battery_pct = mv <= 3000 ? 0 : mv >= 4120 ? 100 : (mv - 3000) * 100 / 1120;
    }
    return ESP_OK;
}
#endif

static esp_err_t init(void)
{
    ESP_RETURN_ON_ERROR(muse_gpio_button_init(&s_boot, GPIO_NUM_0), TAG, "BOOT button");
    s_boot.pressed = gpio_get_level(GPIO_NUM_0) == 0;
#if CONFIG_MUSE_RLCD42_EXTRA
    ESP_RETURN_ON_ERROR(muse_gpio_button_init(&s_talk, TALK_GPIO), TAG, "KEY button");
    s_talk.pressed = gpio_get_level(TALK_GPIO) == 0;
    ESP_ERROR_CHECK_WITHOUT_ABORT(battery_init());
#endif
    const i2c_master_bus_config_t bus = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = 13,
        .scl_io_num = 14,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    return i2c_new_master_bus(&bus, &s_i2c);
}

/*
 * ES8311 plays and ES7210 records, over one duplex I2S bus clocked from MCLK.
 * A BLE gadget profile: live reply audio wants 3 x 160 frames of DMA each way
 * (30 ms, muse_audio_dma.h), not ESP-IDF's 6 x 240 (90 ms), and the channels
 * are made in the format muse_audio opens them in (16-bit stereo at 16 kHz),
 * so opening never reallocates their buffers.
 */
static esp_err_t audio_init(esp_codec_dev_handle_t *spk, esp_codec_dev_handle_t *mic)
{
    i2s_chan_handle_t tx, rx;
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.auto_clear = true;
#if CONFIG_MUSE_RLCD42_EXTRA
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, &tx, &rx), TAG, "i2s chan");
    i2s_tdm_config_t tdm_cfg = {
        .clk_cfg = I2S_TDM_CLK_DEFAULT_CONFIG(MUSE_AUDIO_RATE),
        .slot_cfg = I2S_TDM_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO,
            I2S_TDM_SLOT0 | I2S_TDM_SLOT1 | I2S_TDM_SLOT2 | I2S_TDM_SLOT3),
        .gpio_cfg = {
            .mclk = I2S_MCLK,
            .bclk = I2S_BCLK,
            .ws = I2S_WS,
            .dout = I2S_DOUT,
            .din = I2S_DIN,
        },
    };
    tdm_cfg.slot_cfg.total_slot = 4;
    ESP_RETURN_ON_ERROR(i2s_channel_init_tdm_mode(tx, &tdm_cfg), TAG, "i2s tx");
    ESP_RETURN_ON_ERROR(i2s_channel_init_tdm_mode(rx, &tdm_cfg), TAG, "i2s rx");
#else
    chan_cfg.dma_desc_num = MUSE_AUDIO_DMA_LIVE_DESC;
    chan_cfg.dma_frame_num = MUSE_AUDIO_DMA_LIVE_FRAMES;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, &tx, &rx), TAG, "i2s channel");
    const i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(MUSE_AUDIO_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_MCLK,
            .bclk = I2S_BCLK,
            .ws = I2S_WS,
            .dout = I2S_DOUT,
            .din = I2S_DIN,
        },
    };
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(tx, &std_cfg), TAG, "i2s tx");
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(rx, &std_cfg), TAG, "i2s rx");
#endif
#if !CONFIG_MUSE_RLCD42_EXTRA
    muse_audio_attach_tx(tx);   /* a barge-in clears its DMA (muse_audio_tx.h); before enable, or ESP-IDF refuses */
#endif
    ESP_RETURN_ON_ERROR(i2s_channel_enable(tx), TAG, "i2s tx on");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(rx), TAG, "i2s rx on");

    audio_codec_i2s_cfg_t i2s_cfg = { .port = I2S_NUM_0, .rx_handle = rx, .tx_handle = tx };
    const audio_codec_data_if_t *data_if = audio_codec_new_i2s_data(&i2s_cfg);
    audio_codec_i2c_cfg_t spk_i2c = { .port = I2C_NUM_0, .addr = ES8311_CODEC_DEFAULT_ADDR, .bus_handle = s_i2c };
    audio_codec_i2c_cfg_t mic_i2c = { .port = I2C_NUM_0, .addr = ES7210_CODEC_DEFAULT_ADDR, .bus_handle = s_i2c };
    const audio_codec_ctrl_if_t *spk_ctrl = audio_codec_new_i2c_ctrl(&spk_i2c);
    const audio_codec_ctrl_if_t *mic_ctrl = audio_codec_new_i2c_ctrl(&mic_i2c);
    const audio_codec_gpio_if_t *gpio_if = audio_codec_new_gpio();
    ESP_RETURN_ON_FALSE(data_if && spk_ctrl && mic_ctrl && gpio_if, ESP_ERR_NO_MEM, TAG, "codec interfaces");

    es8311_codec_cfg_t es8311_cfg = {
        .ctrl_if = spk_ctrl,
        .gpio_if = gpio_if,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
        .pa_pin = PA_GPIO,
        .use_mclk = true,
#if CONFIG_MUSE_RLCD42_EXTRA
        .hw_gain.pa_gain = 6,
#else
        .hw_gain = { .pa_voltage = 5.0, .codec_dac_voltage = 3.3 },
#endif
    };
    const audio_codec_if_t *es8311 = es8311_codec_new(&es8311_cfg);
    ESP_RETURN_ON_FALSE(es8311, ESP_FAIL, TAG, "ES8311 not responding");
    es7210_codec_cfg_t es7210_cfg = {
        .ctrl_if = mic_ctrl,
        .mic_selected = ES7210_SEL_MIC1 | ES7210_SEL_MIC3
#if CONFIG_MUSE_RLCD42_EXTRA
                        | ES7210_SEL_MIC2 | ES7210_SEL_MIC4
#endif
                        ,
    };
    const audio_codec_if_t *es7210 = es7210_codec_new(&es7210_cfg);
    ESP_RETURN_ON_FALSE(es7210, ESP_FAIL, TAG, "ES7210 not responding");

    esp_codec_dev_cfg_t out_cfg = { .dev_type = ESP_CODEC_DEV_TYPE_OUT, .codec_if = es8311, .data_if = data_if };
    esp_codec_dev_cfg_t in_cfg = { .dev_type = ESP_CODEC_DEV_TYPE_IN, .codec_if = es7210, .data_if = data_if };
    *spk = esp_codec_dev_new(&out_cfg);
    *mic = esp_codec_dev_new(&in_cfg);
    return *spk && *mic ? ESP_OK : ESP_FAIL;
}

/* The reflective panel has no backlight to dim. */
static void set_brightness(int pct)
{
    (void)pct;
}

static unsigned poll_buttons(void)
{
#if CONFIG_MUSE_RLCD42_EXTRA
    return muse_gpio_button_poll(&s_talk) | (muse_gpio_button_poll(&s_boot) << 2);
#else
    return muse_gpio_button_poll(&s_boot);
#endif
}

#if CONFIG_MUSE_RLCD42_EXTRA
static void wait_buttons(int ms)
{
    muse_gpio_buttons_wait((muse_gpio_button_t *const[]){&s_talk, &s_boot}, 2, ms);
}
#endif

/* Read the profile's talk key directly during setup and SAFE recovery. */
static bool safe_key(void)
{
#if CONFIG_MUSE_RLCD42_EXTRA
    return muse_gpio_safe_key(TALK_GPIO, true);
#else
    return muse_gpio_safe_key(GPIO_NUM_0, true);
#endif
}

static const muse_board_t s_board = {
    .name = "Waveshare ESP32-S3-RLCD-4.2",
    .width = LCD_H_RES,
    .height = LCD_V_RES,
    .diagonal_in = 4.2f,
#if CONFIG_MUSE_RLCD42_EXTRA
    .talk_button = "KEY",
    .aux_button = "BOOT",
    .talk_hint = { LV_ALIGN_TOP_LEFT, 12, 12 },
    .aux_hint = { LV_ALIGN_TOP_RIGHT, -12, 12 },
    .frame_ms = 100,
#else
    .talk_button = "boot",
    .talk_hint = { LV_ALIGN_BOTTOM_MID, 0, -8 },
    .frame_ms = 50,
#endif
    .init = init,
    .safe_key = safe_key,
    .display_start = display_start,
    .display_lock = display_lock,
    .display_unlock = display_unlock,
    .set_brightness = set_brightness,
    .audio_init = audio_init,
#if !CONFIG_MUSE_RLCD42_EXTRA
    .i2s_dma_desc = MUSE_AUDIO_DMA_LIVE_DESC,   /* the channels as audio_init makes them */
    .i2s_dma_frames = MUSE_AUDIO_DMA_LIVE_FRAMES,
    .i2s_ready_at_init = true,   /* audio_init: 16-bit stereo, the DMA sizes above, as muse_audio opens */
#endif
    .mic_slot = 0,
    .poll_buttons = poll_buttons,
#if CONFIG_MUSE_RLCD42_EXTRA
    .wait_buttons = wait_buttons,
    .read_power = read_power,
#endif
};

const muse_board_t *muse_board_get(void)
{
    return &s_board;
}

#if CONFIG_MUSE_RLCD_SELFTEST
#include <math.h>
#include <stdio.h>
static lv_obj_t *s_test_label;
static void test_status(const char *text)
{
    ESP_LOGI(TAG, "%s", text);
    display_lock(-1);
    lv_label_set_text(s_test_label, text);
    display_unlock();
}

/* Isolated from Muse/radios: recording exists only while KEY is held, and
 * the buffer is erased after playback. No files, tokens or pairing needed. */
void muse_rlcd_selftest_run(void)
{
    ESP_ERROR_CHECK(init());
    lv_indev_t *touch;
    ESP_ERROR_CHECK(display_start(&touch) ? ESP_OK : ESP_FAIL);
    display_lock(-1);
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_white(), 0);
    s_test_label = lv_label_create(scr);
    lv_obj_set_width(s_test_label, 360);
    lv_obj_set_style_text_color(s_test_label, lv_color_black(), 0);
    lv_obj_center(s_test_label);
    display_unlock();
    esp_codec_dev_handle_t spk = NULL, mic = NULL;
    ESP_ERROR_CHECK(audio_init(&spk, &mic));
    esp_codec_dev_sample_info_t fmt = {.sample_rate = MUSE_AUDIO_RATE, .channel = 2, .bits_per_sample = 16};
    ESP_ERROR_CHECK(esp_codec_dev_open(spk, &fmt));
    ESP_ERROR_CHECK(esp_codec_dev_open(mic, &fmt));
    ESP_ERROR_CHECK(esp_codec_dev_set_out_vol(spk, 90));
    ESP_ERROR_CHECK(esp_codec_dev_set_in_gain(mic, 35));
    enum { FRAMES = 160, MAX_FRAMES = MUSE_AUDIO_RATE * 3 };
    int16_t *record = heap_caps_calloc(MAX_FRAMES, sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_ERROR_CHECK(record ? ESP_OK : ESP_ERR_NO_MEM);
    int16_t stereo[FRAMES * 2];
    test_status("Muse RLCD audio v2\nHold KEY: record (max 3s)\nRelease: playback\nBOOT: speaker tone\nWi-Fi / BLE OFF");
    for (;;) {
        unsigned ev = poll_buttons();
        if (ev & MUSE_BTN_TALK_PRESS) {
            test_status("RECORDING\nRelease KEY to play back");
            size_t count = 0;
            int peak = 0;
            /* Drop old DMA frames before measuring this press. */
            ESP_ERROR_CHECK(esp_codec_dev_read(mic, stereo, sizeof(stereo)));
            do {
                ESP_ERROR_CHECK(esp_codec_dev_read(mic, stereo, sizeof(stereo)));
                for (int i = 0; i < FRAMES; ++i) {
                    int sample = stereo[2 * i];
                    record[count++] = sample;
                    int magnitude = sample < 0 ? -sample : sample;
                    if (magnitude > peak) peak = magnitude;
                }
                ev = poll_buttons();
            } while (s_talk.pressed && count + FRAMES <= MAX_FRAMES);
            test_status("PLAYBACK\nMicrophone is not being saved");
            for (size_t pos = 0; pos < count; pos += FRAMES) {
                for (int i = 0; i < FRAMES; ++i) stereo[2*i] = stereo[2*i+1] = record[pos+i];
                ESP_ERROR_CHECK(esp_codec_dev_write(spk, stereo, sizeof(stereo)));
            }
            memset(record, 0, MAX_FRAMES * sizeof(int16_t));
            char result[80];
            snprintf(result, sizeof(result), "Mic peak: %d / 32768\nHold KEY to repeat", peak);
            test_status(result);
        } else if (ev & MUSE_BTN_AUX_PRESS) {
            test_status("SPEAKER TEST: 440 Hz");
            for (int pos = 0; pos < MUSE_AUDIO_RATE / 2; pos += FRAMES) {
                for (int i = 0; i < FRAMES; ++i) {
                    int16_t v = (int16_t)(6000 * sinf(2 * 3.14159265f * 440 * (pos+i) / MUSE_AUDIO_RATE));
                    stereo[2*i] = stereo[2*i+1] = v;
                }
                ESP_ERROR_CHECK(esp_codec_dev_write(spk, stereo, sizeof(stereo)));
            }
            test_status("Done. Hold KEY to record.\nBOOT: speaker tone");
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
#endif
