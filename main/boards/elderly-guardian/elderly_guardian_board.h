#ifndef ELDERLY_GUARDIAN_BOARD_H
#define ELDERLY_GUARDIAN_BOARD_H

#include "care_service.h"
#include "camera_driver.h"
#include "cron_service.h"
#include "display_setup.h"
#include "memory_injector.h"
#include "motor_controller.h"
#include "schedule_service.h"
#include "tf_storage.h"
#include "vision_bridge.h"
#include "button.h"
#include "wifi_board.h"

#include <driver/i2c_master.h>
#include <freertos/FreeRTOS.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

class Xl9555Expander;
class ReminderAlertController;
struct cJSON;

class ElderlyGuardianBoard : public WifiBoard {
public:
    ElderlyGuardianBoard();

    AudioCodec* GetAudioCodec() override;
    Display* GetDisplay() override;
    Camera* GetCamera() override;
    Backlight* GetBacklight() override { return nullptr; }
    Led* GetLed() override;
    std::string GetSystemPrompt() override;
    void OnCloudStatusMessage(const cJSON* root) override;
    void OnPriorityAlertMessage(const std::string& text, const std::string& source) override;
    BoardRuntimeConfig GetRuntimeConfig() const override;
    VisionBridgeSnapshot GetVisionBridgeSnapshot() const;

private:
    struct CloudAutomationItem {
        std::string name;
        std::string focus;
        std::string interval_text;
        std::string end_text;
        std::string notify_text;
        std::string report_policy_text;
    };

    struct CloudFamilyMessageItem {
        std::string id;
        std::string text;
        std::string created_at;
    };

    struct CloudStatusCache {
        bool received = false;
        bool server_online = false;
        bool feishu_enabled = false;
        bool feishu_connected = false;
        bool privacy_quiet = false;
        int automation_count = 0;
        int family_message_unread_count = 0;
        int64_t updated_at_ms = 0;
        std::string mode_label;
        std::vector<CloudAutomationItem> automations;
        std::vector<CloudFamilyMessageItem> family_messages;
    };

    enum class SettingsConfirmAction : uint8_t {
        kNone = 0,
        kFactoryReset,
        kClearVisionFaces,
    };

    void ApplyLocalDevelopmentProfile();
    bool IsLocalDevelopmentProfileEnabled() const;
    bool IsStartupDiagnosticsEnabled() const;
    void InitializeI2c();
    void InitializeButtons();
    void InitializeAudioPath();
    void InitializeDisplay();
    void ShowStartupMarker();
    void InitializeCamera();
    void InitializeStorage();
    void StartStorageServices();
    void StartReminderStartupCleanup();
    void RequestSpeechAnnouncement(const std::string& text, const char* source);
    void StartReminderAlertSequence(const std::string& text, const char* source);
    void RunReminderAlertSequence(uint32_t generation, const std::string& text, const std::string& source);
    bool WaitForReminderSpeechCycle(uint32_t generation);
    bool RunStorageSelfTest();
    void LogMemoryDiagnostics();
    void ScheduleCronSelfTest();
    void InitializeTools();
    void InitializeVisionBridge();
    void StartSettingsKeyTask();
    void HandleVisionBridgeUpdate(const VisionBridgeUpdate& update);
    static void OnVisionBridgeUpdate(void* context, const VisionBridgeUpdate& update);
    void HandleBootButtonClick();
    void HandleSettingsKey(uint8_t key);
    bool HandleSettingsKeyLongPress(uint8_t key);
    void HandleFamilyCallKey();
    void EnterFamilyMessagesPage(bool direct_entry);
    void MoveFamilyMessageSelection(int delta);
    void ActivateFamilyMessageSelection();
    void MarkSelectedFamilyMessageRead();
    void RequestFamilyMessageRead(const std::string& message_id, bool mark_all);
    void EnterSettingsPage();
    void ExitSettingsPage();
    void MoveSettingsSelection(int delta);
    void OpenSettingsSection();
    void HandleSettingsConfirmAction(SettingsConfirmAction action);
    void HandleFactoryResetAction();
    void HandleClearVisionFacesAction();
    bool ResetApplicationDataToFactoryDefaults();
    bool ClearVisionFaceEnrollments();
    void RenderSettingsPage();
    std::string BuildSettingsMenuText() const;
    std::string BuildSettingsSectionText();
    CloudStatusCache GetCloudStatusCache() const;
    void MaybeRefreshSettingsCloudStatusPage();
    void MaybeRefreshSettingsVisionPage();
    void MaybeUpdateVisionFaceStatus(const VisionBridgeSnapshot& snapshot);
    void MaybeShowVisionEnrollmentProgress(const VisionBridgeSnapshot& snapshot);
    void MaybeApplyTrackingCommand(const VisionTrackingFrame& tracking);

    i2c_master_bus_handle_t i2c_bus_ = nullptr;
    uint8_t last_applied_tracking_sequence_ = 0;
    bool tracking_sequence_initialized_ = false;
    Button boot_button_;
    Xl9555Expander* io_expander_ = nullptr;
    ReminderAlertController* reminder_alert_controller_ = nullptr;
    std::atomic<uint32_t> reminder_sequence_generation_{0};
    mutable std::mutex settings_mutex_;
    mutable std::mutex cloud_status_mutex_;
    bool settings_page_active_ = false;
    bool settings_section_open_ = false;
    SettingsConfirmAction settings_confirm_action_ = SettingsConfirmAction::kNone;
    size_t settings_menu_index_ = 0;
    size_t family_message_index_ = 0;
    bool family_messages_direct_entry_ = false;
    DisplaySetup display_setup_;
    CameraDriver camera_driver_;
    MotorController motor_controller_;
    VisionBridgeService vision_bridge_;
    CloudStatusCache cloud_status_;
    TfStorage tf_storage_;
    MemoryInjector memory_injector_;
    CronService cron_service_;
    ScheduleService schedule_service_;
    CareService care_service_;
};

#endif  // ELDERLY_GUARDIAN_BOARD_H
