#include "display_setup.h"

#include "config.h"
#include "display/lcd_display.h"
#include "i2c_device.h"

#include <driver/i2c_master.h>
#include <driver/spi_common.h>
#include <esp_err.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <vector>

namespace {

constexpr char kTag[] = "DisplaySetup";

constexpr spi_host_device_t kDisplaySpiHost = SPI2_HOST;
constexpr gpio_num_t kDisplayMosiPin = GPIO_NUM_11;
constexpr gpio_num_t kDisplayMisoPin = GPIO_NUM_13;
constexpr gpio_num_t kDisplaySclkPin = GPIO_NUM_12;
constexpr gpio_num_t kDisplayDcPin = GPIO_NUM_40;
constexpr gpio_num_t kDisplayCsPin = GPIO_NUM_21;

constexpr int kDisplayWidth = 320;
constexpr int kDisplayHeight = 240;
constexpr bool kDisplayMirrorX = true;
constexpr bool kDisplayMirrorY = false;
constexpr bool kDisplaySwapXy = true;
constexpr int kDisplayOffsetX = 0;
constexpr int kDisplayOffsetY = 0;

constexpr uint8_t kLcdBacklightBit = 8;
constexpr uint8_t kSpeakerEnableBit = 2;

class Xl9555Expander : public I2cDevice {
public:
    explicit Xl9555Expander(i2c_master_bus_handle_t i2c_bus)
        : I2cDevice(i2c_bus, XL9555_I2C_ADDRESS) {
        WriteReg(0x06, 0x03);
        WriteReg(0x07, 0xF0);
    }

    void SetOutputState(uint8_t bit, uint8_t level) {
        const uint8_t reg = bit < 8 ? 0x02 : 0x03;
        const uint8_t index = bit < 8 ? bit : (bit - 8);
        uint8_t data = ReadReg(reg);
        data = (data & ~(1U << index)) | (level << index);
        WriteReg(reg, data);
    }
};

Display* GetFallbackDisplay() {
    static NoDisplay display;
    return &display;
}

bool Check(esp_err_t err, const char* step) {
    if (err == ESP_OK) {
        return true;
    }
    if (err == ESP_ERR_INVALID_STATE) {
        ESP_LOGW(kTag, "%s already initialized", step);
        return true;
    }
    ESP_LOGE(kTag, "%s failed: %s", step, esp_err_to_name(err));
    return false;
}

}  // namespace

void DisplaySetup::Initialize(i2c_master_bus_handle_t i2c_bus) {
    if (initialized_) {
        return;
    }
    if (i2c_bus != nullptr) {
        i2c_bus_ = i2c_bus;
    }

    i2c_master_bus_handle_t effective_i2c_bus = i2c_bus_ != nullptr ? i2c_bus_ : i2c_bus;

    esp_err_t err = ESP_OK;
    if (effective_i2c_bus == nullptr) {
        i2c_master_bus_config_t i2c_bus_cfg = {
            .i2c_port = (i2c_port_t)I2C_NUM_0,
            .sda_io_num = AUDIO_CODEC_I2C_SDA_PIN,
            .scl_io_num = AUDIO_CODEC_I2C_SCL_PIN,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .intr_priority = 0,
            .trans_queue_depth = 0,
            .flags = {
                .enable_internal_pullup = 1,
            },
        };
        err = i2c_new_master_bus(&i2c_bus_cfg, &effective_i2c_bus);
        if (err != ESP_OK) {
            ESP_LOGE(kTag, "i2c_new_master_bus failed: %s", esp_err_to_name(err));
            return;
        }
        i2c_bus_ = effective_i2c_bus;
    }

    Xl9555Expander io_expander(effective_i2c_bus);
    io_expander.SetOutputState(kLcdBacklightBit, 0);
    io_expander.SetOutputState(kSpeakerEnableBit, 0);

    spi_bus_config_t buscfg = {};
    buscfg.mosi_io_num = kDisplayMosiPin;
    buscfg.miso_io_num = kDisplayMisoPin;
    buscfg.sclk_io_num = kDisplaySclkPin;
    buscfg.quadwp_io_num = GPIO_NUM_NC;
    buscfg.quadhd_io_num = GPIO_NUM_NC;
    buscfg.max_transfer_sz = kDisplayWidth * kDisplayHeight * sizeof(uint16_t);
    if (!Check(spi_bus_initialize(kDisplaySpiHost, &buscfg, SPI_DMA_CH_AUTO), "spi_bus_initialize")) {
        return;
    }

    esp_lcd_panel_io_spi_config_t io_config = {};
    io_config.cs_gpio_num = kDisplayCsPin;
    io_config.dc_gpio_num = kDisplayDcPin;
    io_config.spi_mode = 0;
    io_config.pclk_hz = 20 * 1000 * 1000;
    io_config.trans_queue_depth = 7;
    io_config.lcd_cmd_bits = 8;
    io_config.lcd_param_bits = 8;
    err = esp_lcd_new_panel_io_spi(kDisplaySpiHost, &io_config, &panel_io_);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "esp_lcd_new_panel_io_spi failed: %s", esp_err_to_name(err));
        return;
    }

    esp_lcd_panel_dev_config_t panel_config = {};
    panel_config.reset_gpio_num = GPIO_NUM_NC;
    panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
    panel_config.bits_per_pixel = 16;
    panel_config.data_endian = LCD_RGB_DATA_ENDIAN_BIG;
    err = esp_lcd_new_panel_st7789(panel_io_, &panel_config, &panel_);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "esp_lcd_new_panel_st7789 failed: %s", esp_err_to_name(err));
        return;
    }

    err = esp_lcd_panel_reset(panel_);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "esp_lcd_panel_reset failed: %s", esp_err_to_name(err));
        return;
    }
    io_expander.SetOutputState(kLcdBacklightBit, 1);
    io_expander.SetOutputState(kSpeakerEnableBit, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    err = esp_lcd_panel_init(panel_);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "esp_lcd_panel_init failed: %s", esp_err_to_name(err));
        return;
    }

    esp_lcd_panel_invert_color(panel_, true);
    esp_lcd_panel_swap_xy(panel_, kDisplaySwapXy);
    esp_lcd_panel_mirror(panel_, kDisplayMirrorX, kDisplayMirrorY);
    esp_lcd_panel_disp_on_off(panel_, true);

    display_ = new SpiLcdDisplay(
        panel_io_,
        panel_,
        kDisplayWidth,
        kDisplayHeight,
        kDisplayOffsetX,
        kDisplayOffsetY,
        kDisplayMirrorX,
        kDisplayMirrorY,
        kDisplaySwapXy);

    initialized_ = true;
    ESP_LOGI(kTag, "ST7789 display initialized on SPI2");
}

Display* DisplaySetup::GetDisplay() {
    if (!initialized_) {
        Initialize(i2c_bus_);
    }
    if (display_ == nullptr) {
        ESP_LOGW(kTag, "Display init not ready, using NoDisplay fallback");
    }
    return display_ != nullptr ? display_ : GetFallbackDisplay();
}

bool DisplaySetup::IsReady() const {
    return panel_ != nullptr;
}

void DisplaySetup::FillScreen(uint16_t color) {
    if (panel_ == nullptr) {
        ESP_LOGW(kTag, "FillScreen ignored because panel is not ready");
        return;
    }

    std::vector<uint16_t> line(kDisplayWidth, color);
    for (int y = 0; y < kDisplayHeight; ++y) {
        ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(panel_, 0, y, kDisplayWidth, y + 1, line.data()));
    }
}
