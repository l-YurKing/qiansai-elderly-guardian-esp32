#pragma once

#include "camera.h"

#include <driver/i2c_master.h>

class CameraDriver {
public:
    void Initialize(i2c_master_bus_handle_t i2c_bus = nullptr);
    Camera* GetCamera();
    bool IsReady() const { return camera_ != nullptr; }

private:
    bool initialized_ = false;
    Camera* camera_ = nullptr;
};
