#pragma once

#include "display/display.h"

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <memory>
#include <mutex>

// The elderly-guardian board shares SPI2 between the ST7789 display and TF card.
// Serialize TF access and briefly wait for in-flight display transfers to finish
// before touching the SD SPI stack, otherwise the ESP-IDF SPI HAL may assert.
class SharedSpiAccessGuard {
public:
    static void RegisterDisplay(Display* display) {
        GetDisplaySlot() = display;
    }

    explicit SharedSpiAccessGuard(int settle_ms = 20)
        : bus_lock_(GetMutex()) {
        auto* display = GetDisplaySlot();
        if (display != nullptr && display->IsSetupUICalled()) {
            display_lock_ = std::make_unique<DisplayLockGuard>(display);
            if (settle_ms > 0) {
                vTaskDelay(pdMS_TO_TICKS(settle_ms));
            }
        }
    }

private:
    static std::mutex& GetMutex() {
        static std::mutex mutex;
        return mutex;
    }

    static Display*& GetDisplaySlot() {
        static Display* display = nullptr;
        return display;
    }

    std::unique_lock<std::mutex> bus_lock_;
    std::unique_ptr<DisplayLockGuard> display_lock_;
};
