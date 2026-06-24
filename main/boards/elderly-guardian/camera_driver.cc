#include "camera_driver.h"

#include "config.h"
#include "esp_video.h"
#include "i2c_device.h"

#include <driver/i2c_master.h>
#include <esp_err.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_video_init.h>

namespace {

constexpr char kTag[] = "CameraDriver";
constexpr bool kEnableCameraHardware = false;

constexpr gpio_num_t kCamPinPwdn = GPIO_NUM_NC;
constexpr gpio_num_t kCamPinReset = GPIO_NUM_NC;
constexpr gpio_num_t kCamPinXclk = GPIO_NUM_NC;
constexpr gpio_num_t kCamPinSiod = GPIO_NUM_39;
constexpr gpio_num_t kCamPinSioc = GPIO_NUM_38;
constexpr gpio_num_t kCamPinD0 = GPIO_NUM_4;
constexpr gpio_num_t kCamPinD1 = GPIO_NUM_5;
constexpr gpio_num_t kCamPinD2 = GPIO_NUM_6;
constexpr gpio_num_t kCamPinD3 = GPIO_NUM_7;
constexpr gpio_num_t kCamPinD4 = GPIO_NUM_15;
constexpr gpio_num_t kCamPinD5 = GPIO_NUM_16;
constexpr gpio_num_t kCamPinD6 = GPIO_NUM_17;
constexpr gpio_num_t kCamPinD7 = GPIO_NUM_18;
constexpr gpio_num_t kCamPinVsync = GPIO_NUM_47;
constexpr gpio_num_t kCamPinHref = GPIO_NUM_48;
constexpr gpio_num_t kCamPinPclk = GPIO_NUM_45;

constexpr uint8_t kOvPwdnBit = 4;
constexpr uint8_t kOvResetBit = 5;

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

}  // namespace

void CameraDriver::Initialize(i2c_master_bus_handle_t i2c_bus) {
    if (initialized_) {
        return;
    }
    initialized_ = true;

    if (!kEnableCameraHardware) {
        ESP_LOGW(kTag, "Camera hardware is not enabled in this stage; skipping board camera registration");
        return;
    }

    if (i2c_bus == nullptr) {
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
        esp_err_t err = i2c_new_master_bus(&i2c_bus_cfg, &i2c_bus);
        if (err != ESP_OK) {
            ESP_LOGE(kTag, "i2c_new_master_bus failed: %s", esp_err_to_name(err));
            return;
        }
    }

    Xl9555Expander io_expander(i2c_bus);
    io_expander.SetOutputState(kOvPwdnBit, 0);
    io_expander.SetOutputState(kOvResetBit, 0);
    vTaskDelay(pdMS_TO_TICKS(50));
    io_expander.SetOutputState(kOvResetBit, 1);
    vTaskDelay(pdMS_TO_TICKS(50));

    static esp_cam_ctlr_dvp_pin_config_t dvp_pin_config = {
        .data_width = CAM_CTLR_DATA_WIDTH_8,
        .data_io = {
            [0] = kCamPinD0,
            [1] = kCamPinD1,
            [2] = kCamPinD2,
            [3] = kCamPinD3,
            [4] = kCamPinD4,
            [5] = kCamPinD5,
            [6] = kCamPinD6,
            [7] = kCamPinD7,
        },
        .vsync_io = kCamPinVsync,
        .de_io = kCamPinHref,
        .pclk_io = kCamPinPclk,
        .xclk_io = kCamPinXclk,
    };

    esp_video_init_sccb_config_t sccb_config = {
        .init_sccb = true,
        .i2c_config = {
            .port = 1,
            .scl_pin = kCamPinSioc,
            .sda_pin = kCamPinSiod,
        },
        .freq = 100000,
    };

    esp_video_init_dvp_config_t dvp_config = {
        .sccb_config = sccb_config,
        .reset_pin = kCamPinReset,
        .pwdn_pin = kCamPinPwdn,
        .dvp_pin = dvp_pin_config,
        .xclk_freq = 20000000,
    };

    esp_video_init_config_t video_config = {
        .dvp = &dvp_config,
    };

    camera_ = new EspVideo(video_config);
    ESP_LOGI(kTag, "Camera driver initialized with vendor-aligned DVP pins");
}

Camera* CameraDriver::GetCamera() {
    if (camera_ == nullptr) {
        Initialize(nullptr);
    }
    return camera_;
}
