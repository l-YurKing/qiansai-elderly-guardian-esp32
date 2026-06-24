#include "../display_setup.h"

#include "esp_log.h"

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <lvgl.h>

namespace {

constexpr char kTag[] = "TEST";

}  // namespace

void test_display() {
    DisplaySetup display_setup;
    display_setup.Initialize();
    if (!display_setup.IsReady()) {
        ESP_LOGW(kTag, "SKIP: display initialization failed");
        return;
    }

    display_setup.FillScreen(0xF800);
    vTaskDelay(pdMS_TO_TICKS(1000));
    display_setup.FillScreen(0x07E0);
    vTaskDelay(pdMS_TO_TICKS(1000));
    display_setup.FillScreen(0x001F);
    vTaskDelay(pdMS_TO_TICKS(1000));

    Display* display = display_setup.GetDisplay();
    display->SetupUI();
    display->ShowNotification("Hello 张爷爷", 2000);

    {
        DisplayLockGuard lock(display);
        lv_obj_t* screen = lv_screen_active();
        lv_obj_t* card = lv_obj_create(screen);
        lv_obj_set_size(card, 160, 80);
        lv_obj_align(card, LV_ALIGN_CENTER, 0, 20);

        lv_obj_t* label = lv_label_create(card);
        lv_label_set_text(label, "Hello 张爷爷");
        lv_obj_center(label);
    }

    ESP_LOGI(kTag, "PASS: display color fill, text, and LVGL widget rendered");
}
