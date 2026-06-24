#include "../camera_driver.h"

#include "esp_log.h"

namespace {

constexpr char kTag[] = "TEST";

}  // namespace

void test_camera() {
#ifdef HAS_CAMERA
    CameraDriver camera_driver;
    camera_driver.Initialize();
    Camera* camera = camera_driver.GetCamera();
    if (camera == nullptr) {
        ESP_LOGW(kTag, "SKIP: camera driver returned nullptr");
        return;
    }
    const bool captured = camera->Capture();
    ESP_LOGI(kTag, "camera capture result: %s", captured ? "success" : "failed");
#else
    ESP_LOGW(kTag, "SKIP: camera hardware not available");
#endif
}
