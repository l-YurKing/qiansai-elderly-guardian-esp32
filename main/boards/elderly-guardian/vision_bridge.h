#ifndef VISION_BRIDGE_H
#define VISION_BRIDGE_H

#include "config.h"

#include <driver/i2c_master.h>
#include <freertos/FreeRTOS.h>

#include <cstddef>
#include <cstdint>
#include <mutex>

struct VisionFaceFrame {
    uint8_t center_x = 0;
    uint8_t center_y = 0;
    uint8_t width = 0;
    uint8_t height = 0;
};

struct VisionIdentityFrame {
    uint8_t status = 0;
    uint8_t slot_id = 0;
    uint8_t confidence = 0;
    uint8_t aux = 0;
};

struct VisionEnrollmentFrame {
    uint8_t active = 0;
    uint8_t slot_id = 0;
    uint8_t captured_samples = 0;
    uint8_t target_samples = 0;
};

struct VisionPresenceFrame {
    uint8_t status = 0;
    uint8_t confidence = 0;
    uint8_t aux = 0;
    uint8_t reserved = 0;
};

struct VisionTrackingFrame {
    int8_t yaw_step = 0;
    int8_t pitch_step = 0;
    uint8_t target_status = 0;
    uint8_t sequence = 0;
};

struct VisionFaceRosterFrame {
    uint8_t slot1_state = 0;
    uint8_t slot2_state = 0;
    uint8_t reserved1 = 0;
    uint8_t reserved2 = 0;
};

struct VisionCommandStatusFrame {
    uint8_t command = 0;
    uint8_t status = 0;
    uint8_t sequence = 0;
    uint8_t detail = 0;
};

static constexpr uint8_t kVisionPresenceUnknown = 0;
static constexpr uint8_t kVisionPresenceNone = 1;
static constexpr uint8_t kVisionPresencePerson = 2;
static constexpr uint8_t kVisionIdentityNone = 0;
static constexpr uint8_t kVisionIdentityUnknown = 1;
static constexpr uint8_t kVisionIdentityKnown = 2;
static constexpr uint8_t kVisionIdentityEnrolling = 3;
static constexpr uint8_t kVisionTrackingNone = 0;
static constexpr uint8_t kVisionTrackingPersonOnly = 1;
static constexpr uint8_t kVisionTrackingFaceUnknown = 2;
static constexpr uint8_t kVisionTrackingFaceKnown = 3;
static constexpr uint8_t kVisionTrackingFaceEnrolling = 4;
static constexpr uint8_t kVisionTrackingManualControl = VISION_TRACKING_TARGET_MANUAL_CONTROL;
static constexpr uint8_t kVisionTrackingManualCenter = VISION_TRACKING_TARGET_MANUAL_CENTER;
static constexpr uint8_t kVisionTrackingManualStop = VISION_TRACKING_TARGET_MANUAL_STOP;
static constexpr size_t kVisionFaceRosterSlotCount = 2;
static constexpr size_t kVisionFaceNameBytes = 32;

struct VisionBridgeSnapshot {
    bool online = false;
    uint32_t updated_at_ms = 0;
    VisionPresenceFrame presence{};
    VisionFaceFrame face{};
    VisionIdentityFrame identity{};
    VisionEnrollmentFrame enrollment{};
    VisionTrackingFrame tracking{};
    VisionFaceRosterFrame roster{};
    char face_names[kVisionFaceRosterSlotCount][kVisionFaceNameBytes] = {};
};

struct VisionBridgeUpdate {
    VisionBridgeSnapshot snapshot{};
    bool ui_refresh_needed = false;
    bool enrollment_ui_changed = false;
    bool went_offline = false;
};

static_assert(sizeof(VisionTrackingFrame) == 4, "vision tracking frame must stay 4 bytes");
static_assert(sizeof(VisionFaceRosterFrame) == 4, "vision face roster frame must stay 4 bytes");
static_assert(sizeof(VisionCommandStatusFrame) == 4, "vision command status frame must stay 4 bytes");

class VisionBridgeService {
public:
    using UpdateCallback = void (*)(void* context, const VisionBridgeUpdate& update);

    bool Start(UpdateCallback callback, void* context);
    VisionBridgeSnapshot GetSnapshot() const;
    bool ClearFaceEnrollments();

private:
    struct PollState {
        bool last_online = false;
        bool last_detected = false;
        VisionFaceFrame last_frame{};
        VisionIdentityFrame last_identity{};
        VisionEnrollmentFrame last_enrollment{};
        VisionPresenceFrame last_presence{};
        VisionTrackingFrame last_tracking{};
        VisionFaceRosterFrame last_roster{};
        char last_face_names[kVisionFaceRosterSlotCount][kVisionFaceNameBytes] = {};
        int consecutive_failures = 0;
    };

    bool EnsureDevice();
    void ResetDevice();
    void UpdateSnapshot(const VisionBridgeSnapshot& snapshot);
    void Notify(const VisionBridgeUpdate& update);
    void ResetCachedFrames(PollState& state);
    void PublishOffline(PollState& state);
    void HandleProbeFailure(PollState& state);
    void HandleFaceReadFailure(PollState& state, esp_err_t err);
    esp_err_t ReadFaceFrame(PollState& state,
                            VisionBridgeSnapshot& snapshot,
                            bool& ui_refresh_needed,
                            bool& detected);
    void ReadIdentityFrame(PollState& state,
                           VisionBridgeSnapshot& snapshot,
                           bool detected,
                           bool& ui_refresh_needed);
    void ReadEnrollmentFrame(PollState& state,
                             VisionBridgeSnapshot& snapshot,
                             bool& ui_refresh_needed,
                             bool& enrollment_ui_changed);
    void ReadPresenceFrame(PollState& state,
                           VisionBridgeSnapshot& snapshot,
                           bool& ui_refresh_needed);
    void ReadTrackingFrame(PollState& state,
                           VisionBridgeSnapshot& snapshot);
    void ReadRosterFrame(PollState& state,
                         VisionBridgeSnapshot& snapshot,
                         bool& ui_refresh_needed);
    void RunTask();
    static void TaskEntry(void* arg);
    esp_err_t ReadRegister(uint8_t reg, void* buffer, size_t size);
    esp_err_t WriteCommand(uint8_t command, uint8_t arg);

    i2c_master_bus_handle_t i2c_bus_ = nullptr;
    i2c_master_dev_handle_t i2c_device_ = nullptr;
    std::mutex device_mutex_;
    mutable portMUX_TYPE lock_ = portMUX_INITIALIZER_UNLOCKED;
    VisionBridgeSnapshot snapshot_{};
    UpdateCallback callback_ = nullptr;
    void* callback_context_ = nullptr;
};

#endif  // VISION_BRIDGE_H
