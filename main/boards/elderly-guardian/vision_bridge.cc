#include "vision_bridge.h"

#include "config.h"

#include <driver/i2c_master.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/task.h>

#include <algorithm>
#include <cstring>

#define TAG "VisionBridgeService"

namespace {

uint8_t GetRosterSlotState(const VisionFaceRosterFrame& roster, size_t slot_index) {
    switch (slot_index) {
        case 0:
            return roster.slot1_state;
        case 1:
            return roster.slot2_state;
        default:
            return 0;
    }
}

}  // namespace

bool VisionBridgeService::Start(UpdateCallback callback, void* context) {
    callback_ = callback;
    callback_context_ = context;

    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = (i2c_port_t)I2C_NUM_1,
        .sda_io_num = VISION_BRIDGE_I2C_SDA_PIN,
        .scl_io_num = VISION_BRIDGE_I2C_SCL_PIN,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .intr_priority = 0,
        .trans_queue_depth = 0,
        .flags = {
            .enable_internal_pullup = 1,
        },
    };

    esp_err_t err = i2c_new_master_bus(&bus_cfg, &i2c_bus_);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Vision bridge bus init failed on GPIO%d/GPIO%d: %s",
                 VISION_BRIDGE_I2C_SDA_PIN,
                 VISION_BRIDGE_I2C_SCL_PIN,
                 esp_err_to_name(err));
        i2c_bus_ = nullptr;
        return false;
    }

    ESP_LOGI(TAG, "Vision bridge bus configured on GPIO%d/GPIO%d addr=0x%02X reg=0x%02X",
             VISION_BRIDGE_I2C_SDA_PIN,
             VISION_BRIDGE_I2C_SCL_PIN,
             VISION_BRIDGE_I2C_ADDRESS,
             VISION_BRIDGE_FACE_REG);

    BaseType_t ok = xTaskCreate(
        &VisionBridgeService::TaskEntry,
        "eg_vision_face",
        4096,
        this,
        1,
        nullptr);
    if (ok != pdPASS) {
        ESP_LOGW(TAG, "Failed to start vision bridge task");
        return false;
    }
    return true;
}

VisionBridgeSnapshot VisionBridgeService::GetSnapshot() const {
    portENTER_CRITICAL(&lock_);
    VisionBridgeSnapshot snapshot = snapshot_;
    portEXIT_CRITICAL(&lock_);
    return snapshot;
}

bool VisionBridgeService::ClearFaceEnrollments() {
    if (!EnsureDevice()) {
        ESP_LOGW(TAG, "Vision face clear skipped: camera bridge offline");
        return false;
    }

    esp_err_t err = WriteCommand(VISION_BRIDGE_COMMAND_CLEAR_FACES, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Vision face clear command write failed: %s", esp_err_to_name(err));
        ResetDevice();
        return false;
    }

    for (int attempt = 0; attempt < 20; ++attempt) {
        vTaskDelay(pdMS_TO_TICKS(50));
        VisionCommandStatusFrame status{};
        err = ReadRegister(
            VISION_BRIDGE_COMMAND_STATUS_REG,
            reinterpret_cast<uint8_t*>(&status),
            sizeof(status));
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Vision face clear status read failed: %s", esp_err_to_name(err));
            ResetDevice();
            return false;
        }

        if (status.command != VISION_BRIDGE_COMMAND_CLEAR_FACES) {
            continue;
        }
        if (status.status == VISION_BRIDGE_COMMAND_STATUS_OK) {
            ESP_LOGI(TAG,
                     "Vision face enrollments cleared sequence=%u detail=%u",
                     status.sequence,
                     status.detail);
            return true;
        }
        if (status.status == VISION_BRIDGE_COMMAND_STATUS_FAILED) {
            ESP_LOGW(TAG,
                     "Vision face clear failed sequence=%u detail=%u",
                     status.sequence,
                     status.detail);
            return false;
        }
    }

    ESP_LOGW(TAG, "Vision face clear timed out waiting for command result");
    return false;
}

bool VisionBridgeService::EnsureDevice() {
    std::lock_guard<std::mutex> lock(device_mutex_);
    if (i2c_bus_ == nullptr) {
        return false;
    }

    if (i2c_device_ != nullptr) {
        return true;
    }

    esp_err_t err = i2c_master_probe(i2c_bus_, VISION_BRIDGE_I2C_ADDRESS, 200);
    if (err != ESP_OK) {
        return false;
    }

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = VISION_BRIDGE_I2C_ADDRESS,
        .scl_speed_hz = 100000,
        .scl_wait_us = 0,
        .flags = {
            .disable_ack_check = 0,
        },
    };

    err = i2c_master_bus_add_device(i2c_bus_, &dev_cfg, &i2c_device_);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Vision bridge device add failed addr=0x%02X: %s",
                 VISION_BRIDGE_I2C_ADDRESS,
                 esp_err_to_name(err));
        i2c_device_ = nullptr;
        return false;
    }

    ESP_LOGI(TAG, "Vision bridge device detected at 0x%02X", VISION_BRIDGE_I2C_ADDRESS);
    return true;
}

void VisionBridgeService::ResetDevice() {
    std::lock_guard<std::mutex> lock(device_mutex_);
    if (i2c_device_ == nullptr) {
        return;
    }
    esp_err_t err = i2c_master_bus_rm_device(i2c_device_);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Vision bridge device remove failed addr=0x%02X: %s",
                 VISION_BRIDGE_I2C_ADDRESS,
                 esp_err_to_name(err));
    }
    i2c_device_ = nullptr;
}

void VisionBridgeService::UpdateSnapshot(const VisionBridgeSnapshot& snapshot) {
    portENTER_CRITICAL(&lock_);
    snapshot_ = snapshot;
    portEXIT_CRITICAL(&lock_);
}

void VisionBridgeService::Notify(const VisionBridgeUpdate& update) {
    if (callback_ != nullptr) {
        callback_(callback_context_, update);
    }
}

void VisionBridgeService::TaskEntry(void* arg) {
    auto* service = static_cast<VisionBridgeService*>(arg);
    service->RunTask();
    vTaskDelete(nullptr);
}

esp_err_t VisionBridgeService::ReadRegister(uint8_t reg, void* buffer, size_t size) {
    std::lock_guard<std::mutex> lock(device_mutex_);
    if (i2c_device_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = i2c_master_transmit(i2c_device_, &reg, 1, 200);
    if (err != ESP_OK) {
        return err;
    }
    vTaskDelay(pdMS_TO_TICKS(1));
    return i2c_master_receive(i2c_device_, reinterpret_cast<uint8_t*>(buffer), size, 200);
}

esp_err_t VisionBridgeService::WriteCommand(uint8_t command, uint8_t arg) {
    std::lock_guard<std::mutex> lock(device_mutex_);
    if (i2c_device_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t payload[] = {
        VISION_BRIDGE_COMMAND_REG,
        command,
        arg,
    };
    return i2c_master_transmit(i2c_device_, payload, sizeof(payload), 200);
}

void VisionBridgeService::ResetCachedFrames(PollState& state) {
    state.last_detected = false;
    state.last_frame = {};
    state.last_identity = {};
    state.last_enrollment = {};
    state.last_presence = {};
    state.last_tracking = {};
    state.last_roster = {};
    std::memset(state.last_face_names, 0, sizeof(state.last_face_names));
}

void VisionBridgeService::PublishOffline(PollState& state) {
    if (!state.last_online) {
        state.last_detected = false;
        return;
    }

    VisionBridgeSnapshot offline{};
    UpdateSnapshot(offline);
    Notify(VisionBridgeUpdate{
        .snapshot = offline,
        .ui_refresh_needed = true,
        .enrollment_ui_changed = state.last_enrollment.active != 0,
        .went_offline = true,
    });
    state.last_online = false;
    ResetCachedFrames(state);
}

void VisionBridgeService::HandleProbeFailure(PollState& state) {
    state.consecutive_failures++;
    if (state.consecutive_failures == 1 || (state.consecutive_failures % 20) == 0) {
        ESP_LOGW(TAG, "Vision bridge probe failed addr=0x%02X failures=%d",
                 VISION_BRIDGE_I2C_ADDRESS,
                 state.consecutive_failures);
    }
    PublishOffline(state);
    vTaskDelay(pdMS_TO_TICKS(500));
}

void VisionBridgeService::HandleFaceReadFailure(PollState& state, esp_err_t err) {
    state.consecutive_failures++;
    if (state.consecutive_failures == 1 || (state.consecutive_failures % 20) == 0) {
        ESP_LOGW(TAG, "Vision bridge read failed addr=0x%02X reg=0x%02X err=%s failures=%d",
                 VISION_BRIDGE_I2C_ADDRESS,
                 VISION_BRIDGE_FACE_REG,
                 esp_err_to_name(err),
                 state.consecutive_failures);
    }
    if (err == ESP_ERR_INVALID_STATE || err == ESP_ERR_TIMEOUT || err == ESP_ERR_INVALID_RESPONSE) {
        ResetDevice();
    }
    PublishOffline(state);
    vTaskDelay(pdMS_TO_TICKS(200));
}

esp_err_t VisionBridgeService::ReadFaceFrame(PollState& state,
                                             VisionBridgeSnapshot& snapshot,
                                             bool& ui_refresh_needed,
                                             bool& detected) {
    VisionFaceFrame frame{};
    esp_err_t err = ReadRegister(
        VISION_BRIDGE_FACE_REG,
        reinterpret_cast<uint8_t*>(&frame),
        sizeof(frame));
    if (err != ESP_OK) {
        return err;
    }

    state.consecutive_failures = 0;
    snapshot.online = true;
    snapshot.updated_at_ms = esp_log_timestamp();
    snapshot.presence = state.last_presence;
    snapshot.face = frame;
    snapshot.identity = state.last_identity;
    snapshot.enrollment = state.last_enrollment;
    ui_refresh_needed = !state.last_online;

    detected = frame.width > 0 && frame.height > 0;
    const bool changed = frame.center_x != state.last_frame.center_x ||
                         frame.center_y != state.last_frame.center_y ||
                         frame.width != state.last_frame.width ||
                         frame.height != state.last_frame.height;

    if (detected && (!state.last_detected || changed)) {
        ESP_LOGI(TAG, "Vision face x=%u y=%u w=%u h=%u",
                 frame.center_x,
                 frame.center_y,
                 frame.width,
                 frame.height);
    } else if (!detected && state.last_detected) {
        ESP_LOGI(TAG, "Vision face lost");
    }

    if (detected != state.last_detected) {
        ui_refresh_needed = true;
    }
    state.last_detected = detected;
    state.last_frame = frame;
    return ESP_OK;
}

void VisionBridgeService::ReadIdentityFrame(PollState& state,
                                            VisionBridgeSnapshot& snapshot,
                                            bool detected,
                                            bool& ui_refresh_needed) {
    VisionIdentityFrame identity{};
    esp_err_t err = ReadRegister(
        VISION_BRIDGE_IDENTITY_REG,
        reinterpret_cast<uint8_t*>(&identity),
        sizeof(identity));
    if (err != ESP_OK) {
        return;
    }

    if (!detected && identity.status != kVisionIdentityEnrolling) {
        identity = {};
    }
    snapshot.identity = identity;
    const bool identity_changed =
        identity.status != state.last_identity.status ||
        identity.slot_id != state.last_identity.slot_id ||
        identity.confidence != state.last_identity.confidence ||
        identity.aux != state.last_identity.aux;
    if (identity_changed) {
        ui_refresh_needed = true;
        if (identity.status == kVisionIdentityKnown) {
            ESP_LOGI(TAG, "Vision identity known slot=%u confidence=%u aux=%u",
                     identity.slot_id,
                     identity.confidence,
                     identity.aux);
        } else if (identity.status == kVisionIdentityUnknown) {
            ESP_LOGI(TAG, "Vision identity unknown");
        } else if (identity.status == kVisionIdentityEnrolling) {
            ESP_LOGI(TAG, "Vision identity enrolling slot=%u progress=%u",
                     identity.slot_id,
                     identity.aux);
        } else if (state.last_identity.status != kVisionIdentityNone) {
            ESP_LOGI(TAG, "Vision identity cleared");
        }
    }
    state.last_identity = identity;
}

void VisionBridgeService::ReadEnrollmentFrame(PollState& state,
                                              VisionBridgeSnapshot& snapshot,
                                              bool& ui_refresh_needed,
                                              bool& enrollment_ui_changed) {
    VisionEnrollmentFrame enrollment{};
    esp_err_t err = ReadRegister(
        VISION_BRIDGE_ENROLLMENT_REG,
        reinterpret_cast<uint8_t*>(&enrollment),
        sizeof(enrollment));
    if (err != ESP_OK) {
        return;
    }

    snapshot.enrollment = enrollment;
    const bool enrollment_changed =
        enrollment.active != state.last_enrollment.active ||
        enrollment.slot_id != state.last_enrollment.slot_id ||
        enrollment.captured_samples != state.last_enrollment.captured_samples ||
        enrollment.target_samples != state.last_enrollment.target_samples;
    if (enrollment_changed) {
        ui_refresh_needed = true;
        enrollment_ui_changed = true;
        if (enrollment.active) {
            ESP_LOGI(TAG, "Vision enroll slot=%u progress=%u/%u",
                     enrollment.slot_id,
                     enrollment.captured_samples,
                     enrollment.target_samples);
        } else if (state.last_enrollment.active) {
            ESP_LOGI(TAG, "Vision enroll idle");
        }
    }
    state.last_enrollment = enrollment;
}

void VisionBridgeService::ReadPresenceFrame(PollState& state,
                                            VisionBridgeSnapshot& snapshot,
                                            bool& ui_refresh_needed) {
    VisionPresenceFrame presence{};
    esp_err_t err = ReadRegister(
        VISION_BRIDGE_PRESENCE_REG,
        reinterpret_cast<uint8_t*>(&presence),
        sizeof(presence));
    if (err != ESP_OK) {
        return;
    }

    snapshot.presence = presence;
    const bool presence_changed =
        presence.status != state.last_presence.status ||
        presence.confidence != state.last_presence.confidence ||
        presence.aux != state.last_presence.aux;
    if (presence_changed) {
        ui_refresh_needed = true;
        if (presence.status == kVisionPresencePerson) {
            ESP_LOGI(TAG, "Vision presence person confidence=%u aux=%u",
                     presence.confidence,
                     presence.aux);
        } else if (presence.status == kVisionPresenceNone) {
            ESP_LOGI(TAG, "Vision presence none");
        } else if (state.last_presence.status != kVisionPresenceUnknown) {
            ESP_LOGI(TAG, "Vision presence unknown");
        }
    }
    state.last_presence = presence;
}

void VisionBridgeService::ReadTrackingFrame(PollState& state, VisionBridgeSnapshot& snapshot) {
    VisionTrackingFrame tracking{};
    esp_err_t err = ReadRegister(
        VISION_BRIDGE_TRACKING_REG,
        reinterpret_cast<uint8_t*>(&tracking),
        sizeof(tracking));
    if (err != ESP_OK) {
        return;
    }

    snapshot.tracking = tracking;
    const bool tracking_changed =
        tracking.target_status != state.last_tracking.target_status ||
        tracking.yaw_step != state.last_tracking.yaw_step ||
        tracking.pitch_step != state.last_tracking.pitch_step ||
        tracking.sequence != state.last_tracking.sequence;
    if (tracking_changed) {
        if (tracking.target_status == kVisionTrackingFaceKnown ||
            tracking.target_status == kVisionTrackingFaceUnknown ||
            tracking.target_status == kVisionTrackingFaceEnrolling) {
            ESP_LOGI(TAG, "Vision tracking target=%u yaw_step=%d pitch_step=%d seq=%u",
                     tracking.target_status,
                     tracking.yaw_step,
                     tracking.pitch_step,
                     tracking.sequence);
        } else if (tracking.target_status == kVisionTrackingPersonOnly) {
            ESP_LOGI(TAG, "Vision tracking person-only seq=%u", tracking.sequence);
        } else if (tracking.target_status == kVisionTrackingManualControl) {
            ESP_LOGI(TAG, "Vision manual control yaw_step=%d pitch_step=%d seq=%u",
                     tracking.yaw_step,
                     tracking.pitch_step,
                     tracking.sequence);
        } else if (state.last_tracking.target_status != kVisionTrackingNone) {
            ESP_LOGI(TAG, "Vision tracking idle");
        }
    }
    state.last_tracking = tracking;
}

void VisionBridgeService::ReadRosterFrame(PollState& state,
                                          VisionBridgeSnapshot& snapshot,
                                          bool& ui_refresh_needed) {
    VisionFaceRosterFrame roster{};
    esp_err_t err = ReadRegister(
        VISION_BRIDGE_FACE_ROSTER_REG,
        reinterpret_cast<uint8_t*>(&roster),
        sizeof(roster));
    if (err != ESP_OK) {
        return;
    }

    snapshot.roster = roster;
    if (std::memcmp(&roster, &state.last_roster, sizeof(roster)) != 0) {
        ui_refresh_needed = true;
        state.last_roster = roster;
    }
    for (size_t slot = 0; slot < kVisionFaceRosterSlotCount; ++slot) {
        if (GetRosterSlotState(roster, slot) == 0) {
            continue;
        }
        const uint8_t name_reg = static_cast<uint8_t>(VISION_BRIDGE_FACE_NAME_REG_BASE + slot);
        char name[kVisionFaceNameBytes] = {};
        esp_err_t name_err = ReadRegister(name_reg, name, sizeof(name));
        if (name_err == ESP_OK) {
            if (std::memcmp(name, state.last_face_names[slot], sizeof(name)) != 0) {
                ui_refresh_needed = true;
                std::copy(name, name + sizeof(name), state.last_face_names[slot]);
            }
            std::copy(name, name + sizeof(name), snapshot.face_names[slot]);
        }
    }
}

void VisionBridgeService::RunTask() {
    PollState state{};

    vTaskDelay(pdMS_TO_TICKS(3000));

    while (true) {
        if (!EnsureDevice()) {
            HandleProbeFailure(state);
            continue;
        }

        VisionBridgeSnapshot snapshot{};
        bool ui_refresh_needed = false;
        bool enrollment_ui_changed = false;
        bool detected = false;

        esp_err_t err = ReadFaceFrame(state, snapshot, ui_refresh_needed, detected);
        if (err != ESP_OK) {
            HandleFaceReadFailure(state, err);
            continue;
        }

        ReadIdentityFrame(state, snapshot, detected, ui_refresh_needed);
        ReadEnrollmentFrame(state, snapshot, ui_refresh_needed, enrollment_ui_changed);
        ReadPresenceFrame(state, snapshot, ui_refresh_needed);
        ReadTrackingFrame(state, snapshot);
        ReadRosterFrame(state, snapshot, ui_refresh_needed);

        UpdateSnapshot(snapshot);
        Notify(VisionBridgeUpdate{
            .snapshot = snapshot,
            .ui_refresh_needed = ui_refresh_needed,
            .enrollment_ui_changed = enrollment_ui_changed,
            .went_offline = false,
        });
        state.last_online = true;

        vTaskDelay(pdMS_TO_TICKS(100));
    }
}
