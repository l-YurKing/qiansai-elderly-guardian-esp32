#pragma once

#include "display.h"

#include <cstdint>

#include <driver/i2c_master.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>

class DisplaySetup {
public:
    void Initialize(i2c_master_bus_handle_t i2c_bus = nullptr);
    Display* GetDisplay();
    bool IsReady() const;
    void FillScreen(uint16_t color);

private:
    Display* display_ = nullptr;
    esp_lcd_panel_io_handle_t panel_io_ = nullptr;
    esp_lcd_panel_handle_t panel_ = nullptr;
    i2c_master_bus_handle_t i2c_bus_ = nullptr;
    bool initialized_ = false;
};
