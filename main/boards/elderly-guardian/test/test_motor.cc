#include "../motor_controller.h"

#include "esp_log.h"

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace {

constexpr char kTag[] = "TEST";

}  // namespace

void test_motor() {
#ifdef HAS_MOTOR
    MotorController motor;
    motor.Initialize();
    motor.SetAngle(0, 0);
    vTaskDelay(pdMS_TO_TICKS(1000));
    motor.SetAngle(45, 0);
    vTaskDelay(pdMS_TO_TICKS(1000));
    motor.SetAngle(-45, 0);
    vTaskDelay(pdMS_TO_TICKS(1000));
    motor.SetAngle(0, 20);
    vTaskDelay(pdMS_TO_TICKS(1000));
    motor.SetAngle(0, 0);
    ESP_LOGI(kTag, "PASS: motor sweep commands issued");
#else
    ESP_LOGW(kTag, "SKIP: motor hardware not available");
#endif
}
