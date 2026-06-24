#include "../memory_injector.h"
#include "../tf_storage.h"

#include "esp_log.h"

void test_tf_storage() {
    TfStorage storage;
    if (!storage.Mount()) {
        ESP_LOGW("TEST", "TF 卡未挂载，跳过 tf_storage / memory_injector 硬件验证");
        return;
    }

    const char* profile =
        "{\n"
        "  \"name\": \"\",\n"
        "  \"age\": 0,\n"
        "  \"chronic_diseases\": [],\n"
        "  \"allergies\": [],\n"
        "  \"preferred_topics\": [],\n"
        "  \"emergency_contacts\": []\n"
        "}\n";

    storage.WriteFile("/sdcard/profile.json", profile);
    ESP_LOGI("TEST", "profile.json:\n%s", storage.ReadProfile().c_str());

    storage.Update("name", "\"张爷爷\"");
    storage.Update("age", "78");
    storage.Update("preferred_topics", "[\"京剧\", \"孙子\", \"种花\"]");
    ESP_LOGI("TEST", "updated profile.json:\n%s", storage.ReadProfile().c_str());

    storage.AppendLog("今天测试了TF卡");
    ESP_LOGI("TEST", "recent log:\n%s", storage.ReadLog(1).c_str());

    for (int i = 0; i < 100; ++i) {
        storage.Update("age", std::to_string(70 + (i % 10)));
        storage.ReadProfile();
    }

    MemoryInjector injector;
    injector.Initialize(&storage);
    ESP_LOGI("TEST", "memory prompt:\n%s", injector.BuildMemoryPrompt().c_str());
}
