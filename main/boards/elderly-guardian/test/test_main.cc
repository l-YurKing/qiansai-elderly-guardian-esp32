#include "esp_log.h"

void test_display();
void test_camera();
void test_motor();
void test_tf_storage();
void test_cron();

extern "C" void app_main(void) {
    ESP_LOGI("TEST", "=== Elderly Guardian 模块测试 ===");
#if defined(TEST_DISPLAY)
    test_display();
#elif defined(TEST_CAMERA)
    test_camera();
#elif defined(TEST_MOTOR)
    test_motor();
#elif defined(TEST_TF_STORAGE)
    test_tf_storage();
#elif defined(TEST_CRON)
    test_cron();
#else
    ESP_LOGE("TEST", "请在 test/CMakeLists.txt 中定义 TEST_DISPLAY / TEST_CAMERA / TEST_MOTOR / TEST_TF_STORAGE / TEST_CRON");
#endif
}
