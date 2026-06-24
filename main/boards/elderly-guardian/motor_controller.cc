#include "motor_controller.h"

#include "config.h"

#include <driver/gpio.h>
#include <driver/ledc.h>
#include <esp_log.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace {

constexpr char kTag[] = "ElderlyMotor";

constexpr gpio_num_t kYawServoPin = MOTOR_YAW_SERVO_PIN;
constexpr gpio_num_t kPitchServoPin = MOTOR_PITCH_SERVO_PIN;

constexpr ledc_timer_t kServoTimer = LEDC_TIMER_1;
constexpr ledc_mode_t kServoSpeedMode = LEDC_LOW_SPEED_MODE;
constexpr ledc_timer_bit_t kServoDutyResolution = LEDC_TIMER_13_BIT;
constexpr uint32_t kServoFrequencyHz = 50;
constexpr uint32_t kServoPeriodUs = 20000;
constexpr uint32_t kServoMinPulseUs = 500;
constexpr uint32_t kServoMaxPulseUs = 2500;

constexpr ledc_channel_t kYawChannel = LEDC_CHANNEL_1;
constexpr ledc_channel_t kPitchChannel = LEDC_CHANNEL_2;

uint32_t MaxDuty() {
    return (1U << 13) - 1;
}

uint32_t PulseWidthToDuty(uint32_t pulse_us) {
    return pulse_us * MaxDuty() / kServoPeriodUs;
}

uint32_t DegreesToDuty(int degrees_0_to_180) {
    const int clamped = std::clamp(degrees_0_to_180, 0, 180);
    const uint32_t pulse_us =
        kServoMinPulseUs +
        (kServoMaxPulseUs - kServoMinPulseUs) * static_cast<uint32_t>(clamped) / 180U;
    return PulseWidthToDuty(pulse_us);
}

void ConfigureChannel(gpio_num_t pin, ledc_channel_t channel) {
    if (pin == GPIO_NUM_NC) {
        return;
    }

    ledc_channel_config_t channel_config = {
        .gpio_num = pin,
        .speed_mode = kServoSpeedMode,
        .channel = channel,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = kServoTimer,
        .duty = 0,
        .hpoint = 0,
        .flags = {
            .output_invert = 0,
        },
    };
    ESP_ERROR_CHECK(ledc_channel_config(&channel_config));
}

void WriteServoAngle(ledc_channel_t channel, int degrees_0_to_180) {
    const uint32_t duty = DegreesToDuty(degrees_0_to_180);
    ESP_ERROR_CHECK(ledc_set_duty(kServoSpeedMode, channel, duty));
    ESP_ERROR_CHECK(ledc_update_duty(kServoSpeedMode, channel));
}

}  // namespace

void MotorController::Initialize() {
    if (initialized_) {
        return;
    }
    initialized_ = true;

    if (kYawServoPin == GPIO_NUM_NC && kPitchServoPin == GPIO_NUM_NC) {
        ESP_LOGW(kTag, "Motor pins are not assigned yet; keeping servo control in software-only mode");
        return;
    }

    ledc_timer_config_t timer_config = {
        .speed_mode = kServoSpeedMode,
        .duty_resolution = kServoDutyResolution,
        .timer_num = kServoTimer,
        .freq_hz = static_cast<int>(kServoFrequencyHz),
        .clk_cfg = LEDC_AUTO_CLK,
        .deconfigure = false,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&timer_config));

    ConfigureChannel(kYawServoPin, kYawChannel);
    ConfigureChannel(kPitchServoPin, kPitchChannel);
    hardware_ready_ = true;
    ESP_LOGI(kTag, "Motor controller ready yaw_pin=%d pitch_pin=%d", kYawServoPin, kPitchServoPin);
    SetAngle(0, 0);
}

void MotorController::SetAngle(int yaw, int pitch) {
    if (!initialized_) {
        Initialize();
    }

    current_yaw_ = std::clamp(yaw, -90, 90);
    current_pitch_ = std::clamp(pitch, -30, 30);

    if (!hardware_ready_) {
        return;
    }

    if (kYawServoPin != GPIO_NUM_NC) {
        WriteServoAngle(kYawChannel, 90 + current_yaw_);
    }
    if (kPitchServoPin != GPIO_NUM_NC) {
        WriteServoAngle(kPitchChannel, 90 + current_pitch_);
    }

    ESP_LOGD(kTag, "Motor angle updated yaw=%d pitch=%d", current_yaw_, current_pitch_);
}

int MotorController::GetYaw() const {
    return current_yaw_;
}

int MotorController::GetPitch() const {
    return current_pitch_;
}

void MotorController::StartTracking() {
    tracking_enabled_ = true;
    ESP_LOGI(kTag, "Tracking enabled");
}

void MotorController::StopTracking() {
    tracking_enabled_ = false;
    ESP_LOGI(kTag, "Tracking disabled");
}

bool MotorController::IsTracking() const {
    return tracking_enabled_;
}
