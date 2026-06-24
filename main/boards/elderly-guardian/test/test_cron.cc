#include "../cron_service.h"

#include "esp_log.h"

#include <ctime>

void test_cron() {
    CronService cron;
    cron.SetCallback([](const std::string& message) {
        ESP_LOGI("TEST", "Cron triggered: %s", message.c_str());
    });

    cron.Start();

    const std::string every_id = cron.AddJob("test5s", "every", 5, 0, "5秒一次");
    if (every_id.empty()) {
        ESP_LOGW("TEST", "AddJob(test5s) failed, likely because /sdcard/cron.json is unavailable");
    } else {
        ESP_LOGI("TEST", "Added every job: %s", every_id.c_str());
    }

    const int64_t now = static_cast<int64_t>(time(nullptr));
    const std::string once_id = cron.AddJob("test_once", "at", 0, now + 10, "一次性任务");
    if (!once_id.empty()) {
        ESP_LOGI("TEST", "Added at job: %s", once_id.c_str());
    }

    ESP_LOGI("TEST", "Current jobs:\n%s", cron.ListJobs().c_str());
}
