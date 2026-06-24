#pragma once

class MotorController {
public:
    void Initialize();
    void SetAngle(int yaw, int pitch);
    int GetYaw() const;
    int GetPitch() const;

    void StartTracking();
    void StopTracking();
    bool IsTracking() const;

private:
    int current_yaw_ = 0;
    int current_pitch_ = 0;
    bool initialized_ = false;
    bool hardware_ready_ = false;
    bool tracking_enabled_ = false;
};
