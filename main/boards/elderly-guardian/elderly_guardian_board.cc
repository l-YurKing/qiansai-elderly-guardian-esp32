#include "elderly_guardian_board.h"

#include "application.h"
#include "assets/lang_config.h"
#include "codecs/es8388_audio_codec.h"
#include "config.h"
#include "i2c_device.h"
#include "led/single_led.h"
#include "mcp_server.h"
#include "settings.h"
#include "ssid_manager.h"
#include "system_info.h"
#include "wifi_manager.h"
#include "xl9555_expander.h"

#include <cJSON.h>
#include <driver/i2c_master.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <stdexcept>

#define TAG "ElderlyGuardianBoard"

enum SettingsKey : uint8_t {
    kSettingsKeyNone = kXl9555KeyNone,
    kSettingsKey0 = kXl9555Key0,
    kSettingsKey1 = kXl9555Key1,
    kSettingsKey2 = kXl9555Key2,
    kSettingsKey3 = kXl9555Key3,
};

class ReminderAlertController {
public:
    explicit ReminderAlertController(Xl9555Expander* expander) : expander_(expander) {
        SetBuzzer(false);
    }

    void StartReminderAlert(uint32_t duration_ms = REMINDER_BUZZER_DURATION_MS) {
        if (expander_ == nullptr || duration_ms == 0) {
            return;
        }

        const uint32_t generation = generation_.fetch_add(1) + 1;
        stop_requested_.store(false);

        auto* context = new TaskContext{
            .controller = this,
            .generation = generation,
            .duration_ms = duration_ms,
        };

        BaseType_t ok = xTaskCreate(
            &ReminderAlertController::TaskEntry,
            "eg_buzzer",
            3072,
            context,
            2,
            nullptr);

        if (ok != pdPASS) {
            delete context;
            ESP_LOGW(TAG, "Failed to start reminder buzzer task");
            if (generation_.load() == generation) {
                SetBuzzer(false);
            }
        }
    }

    void Stop() {
        stop_requested_.store(true);
        generation_.fetch_add(1);
        SetBuzzer(false);
    }

private:
    struct TaskContext {
        ReminderAlertController* controller;
        uint32_t generation;
        uint32_t duration_ms;
    };

    static void TaskEntry(void* arg) {
        auto* context = static_cast<TaskContext*>(arg);
        context->controller->Run(context->generation, context->duration_ms);
        delete context;
        vTaskDelete(nullptr);
    }

    bool IsCurrent(uint32_t generation) const {
        return !stop_requested_.load() && generation_.load() == generation;
    }

    void Run(uint32_t generation, uint32_t duration_ms) {
        uint32_t elapsed_ms = 0;

        while (elapsed_ms < duration_ms && IsCurrent(generation)) {
            SetBuzzer(true);
            const uint32_t on_ms = std::min<uint32_t>(REMINDER_BUZZER_ON_MS, duration_ms - elapsed_ms);
            vTaskDelay(pdMS_TO_TICKS(on_ms));
            elapsed_ms += on_ms;

            if (!IsCurrent(generation) || elapsed_ms >= duration_ms) {
                break;
            }

            SetBuzzer(false);
            const uint32_t off_ms = std::min<uint32_t>(REMINDER_BUZZER_OFF_MS, duration_ms - elapsed_ms);
            vTaskDelay(pdMS_TO_TICKS(off_ms));
            elapsed_ms += off_ms;
        }

        if (generation_.load() == generation) {
            SetBuzzer(false);
        }
    }

    void SetBuzzer(bool enabled) {
        if (expander_ == nullptr) {
            return;
        }
        // The vendor example uses BEEP_IO active-low: 0 = on, 1 = off.
        expander_->SetOutputState(XL9555_BEEP_BIT, enabled ? 0 : 1);
    }

    Xl9555Expander* expander_ = nullptr;
    std::atomic<bool> stop_requested_{false};
    std::atomic<uint32_t> generation_{0};
};

namespace {

constexpr const char* kProfilePath = "/sdcard/profile.json";
constexpr const char* kMedicationPath = "/sdcard/medication.json";
constexpr const char* kBehaviorPath = "/sdcard/behavior.json";
constexpr const char* kCarePlanPath = "/sdcard/care_plan.json";
constexpr const char* kCronPath = "/sdcard/cron.json";
constexpr const char* kSoulPath = "/sdcard/config/SOUL.md";
constexpr const char* kUserPath = "/sdcard/config/USER.md";
constexpr const char* kCronSelfTestMessage = "[EG-CRON] cron self-test";
constexpr const char* kSettingsSections[] = {
    "首页状态",
    "老人档案",
    "定时任务",
    "家属留言",
    "摄像头状态",
    "删除人脸录入",
    "恢复出厂设置",
};
constexpr size_t kSettingsSectionCount = sizeof(kSettingsSections) / sizeof(kSettingsSections[0]);
constexpr size_t kFamilyMessagesSectionIndex = 3;
constexpr size_t kVisionStatusSectionIndex = 4;
constexpr size_t kClearVisionFacesSectionIndex = 5;
constexpr size_t kFactoryResetSectionIndex = kSettingsSectionCount - 1;

struct MotorCommandResult {
    bool ok = true;
    std::string command;
    std::string status;
    std::string response;
    std::string limit = "none";
    int yaw = 0;
    int pitch = 0;
    bool moved = false;
};

#ifdef CONFIG_ELDERLY_GUARDIAN_DEV_WIFI_SSID
constexpr const char* kDevWifiSsid = CONFIG_ELDERLY_GUARDIAN_DEV_WIFI_SSID;
#else
constexpr const char* kDevWifiSsid = "";
#endif

#ifdef CONFIG_ELDERLY_GUARDIAN_DEV_WIFI_PASSWORD
constexpr const char* kDevWifiPassword = CONFIG_ELDERLY_GUARDIAN_DEV_WIFI_PASSWORD;
#else
constexpr const char* kDevWifiPassword = "";
#endif

#ifdef CONFIG_ELDERLY_GUARDIAN_DEV_OTA_URL
constexpr const char* kDevOtaUrl = CONFIG_ELDERLY_GUARDIAN_DEV_OTA_URL;
#else
constexpr const char* kDevOtaUrl = "";
#endif

#ifdef CONFIG_ELDERLY_GUARDIAN_DEV_WEBSOCKET_URL
constexpr const char* kDevWebsocketUrl = CONFIG_ELDERLY_GUARDIAN_DEV_WEBSOCKET_URL;
#else
constexpr const char* kDevWebsocketUrl = "";
#endif

std::string MakeLogPreview(const std::string& text, size_t limit = 160) {
    std::string preview = text.substr(0, std::min(limit, text.size()));
    for (char& ch : preview) {
        if (ch == '\r' || ch == '\n' || ch == '\t') {
            ch = ' ';
        }
    }
    return preview;
}

void EnsureManualMotorControl(MotorController& motor_controller) {
    if (motor_controller.IsTracking()) {
        motor_controller.StopTracking();
    }
}

MotorCommandResult ApplyMotorAbsolute(MotorController& motor_controller,
                                      const std::string& command,
                                      int requested_yaw,
                                      int requested_pitch,
                                      const std::string& moved_response,
                                      const std::string& unchanged_response,
                                      const std::string& limit_name = "angle") {
    EnsureManualMotorControl(motor_controller);

    const int before_yaw = motor_controller.GetYaw();
    const int before_pitch = motor_controller.GetPitch();
    motor_controller.SetAngle(requested_yaw, requested_pitch);

    MotorCommandResult result{};
    result.command = command;
    result.yaw = motor_controller.GetYaw();
    result.pitch = motor_controller.GetPitch();
    result.moved = result.yaw != before_yaw || result.pitch != before_pitch;

    const bool limited = result.yaw != requested_yaw || result.pitch != requested_pitch;
    if (limited) {
        result.status = "limit_reached";
        result.response = "云台已移动到可达边界。";
        result.limit = limit_name;
    } else {
        result.status = result.moved ? "moved" : "unchanged";
        result.response = result.moved ? moved_response : unchanged_response;
    }
    return result;
}

MotorCommandResult ApplyMotorDelta(MotorController& motor_controller,
                                   const std::string& command,
                                   int yaw_delta,
                                   int pitch_delta,
                                   const std::string& moved_response,
                                   const std::string& limit_name) {
    return ApplyMotorAbsolute(
        motor_controller,
        command,
        motor_controller.GetYaw() + yaw_delta,
        motor_controller.GetPitch() + pitch_delta,
        moved_response,
        "云台已经在这个位置。",
        limit_name);
}

MotorCommandResult ApplyMotorMoveAction(MotorController& motor_controller,
                                        const std::string& action,
                                        int yaw_step,
                                        int pitch_step) {
    if (action == "stop") {
        EnsureManualMotorControl(motor_controller);
        MotorCommandResult result{};
        result.command = "stop";
        result.status = "stopped";
        result.response = "云台已停止。";
        result.yaw = motor_controller.GetYaw();
        result.pitch = motor_controller.GetPitch();
        return result;
    }

    if (action == "center") {
        return ApplyMotorAbsolute(
            motor_controller,
            "center",
            0,
            0,
            "云台已回中。",
            "云台已经在中间。");
    }

    if (action == "left") {
        return ApplyMotorDelta(motor_controller, "left", yaw_step, 0, "已左转。", "left");
    }
    if (action == "right") {
        return ApplyMotorDelta(motor_controller, "right", -yaw_step, 0, "已右转。", "right");
    }
    if (action == "up") {
        return ApplyMotorDelta(motor_controller, "up", 0, pitch_step, "已抬头。", "up");
    }
    if (action == "down") {
        return ApplyMotorDelta(motor_controller, "down", 0, -pitch_step, "已低头。", "down");
    }

    MotorCommandResult result{};
    result.ok = false;
    result.command = action;
    result.status = "invalid_action";
    result.response = "不支持这个云台动作。";
    result.yaw = motor_controller.GetYaw();
    result.pitch = motor_controller.GetPitch();
    return result;
}

[[maybe_unused]] cJSON* BuildMotorResponseJson(const MotorCommandResult& result) {
    cJSON* json = cJSON_CreateObject();
    cJSON_AddStringToObject(json, "action", result.ok ? "RESPONSE" : "ERROR");
    cJSON_AddStringToObject(json, "response", result.response.c_str());
    cJSON_AddBoolToObject(json, "ok", result.ok);
    cJSON_AddStringToObject(json, "status", result.status.c_str());
    cJSON_AddStringToObject(json, "command", result.command.c_str());
    cJSON_AddStringToObject(json, "control_source", "main_board_mcp");
    cJSON_AddNumberToObject(json, "yaw", result.yaw);
    cJSON_AddNumberToObject(json, "pitch", result.pitch);
    cJSON_AddBoolToObject(json, "moved", result.moved);
    cJSON_AddStringToObject(json, "limit", result.limit.c_str());
    return json;
}

const char* DeviceStateLabel(DeviceState state) {
    switch (state) {
        case kDeviceStateStarting:
            return "设备正在联网";
        case kDeviceStateWifiConfiguring:
            return "当前处于配网模式";
        case kDeviceStateIdle:
            return "设备待命中";
        case kDeviceStateConnecting:
            return "正在连接本地服务";
        case kDeviceStateListening:
            return "正在聆听";
        case kDeviceStateSpeaking:
            return "正在播报";
        case kDeviceStateUpgrading:
            return "正在升级";
        case kDeviceStateActivating:
            return "正在初始化服务";
        case kDeviceStateAudioTesting:
            return "当前处于音频测试";
        case kDeviceStateFatalError:
            return "设备异常";
        case kDeviceStateUnknown:
        default:
            return "设备状态未知";
    }
}

const char* VisionPresenceLabel(uint8_t status) {
    switch (status) {
        case kVisionPresenceNone:
            return "未发现人";
        case kVisionPresencePerson:
            return "发现有人";
        case kVisionPresenceUnknown:
        default:
            return "状态未知";
    }
}

const char* VisionIdentityLabel(uint8_t status) {
    switch (status) {
        case 1:
            return "未知人脸";
        case 2:
            return "已识别人脸";
        case 3:
            return "录入中";
        default:
            return "未识别人脸";
    }
}

std::string FormatElapsedAge(int64_t updated_at_ms) {
    if (updated_at_ms == 0) {
        return "暂无数据";
    }
    const int64_t now_ms = esp_timer_get_time() / 1000;
    const int64_t age_ms = now_ms >= updated_at_ms ? now_ms - updated_at_ms : 0;
    if (age_ms < 1000) {
        return "刚刚";
    }
    if (age_ms < 60000) {
        return std::to_string(age_ms / 1000) + "秒前";
    }
    return std::to_string(age_ms / 60000) + "分钟前";
}

std::string FormatSnapshotAge(uint32_t updated_at_ms) {
    return FormatElapsedAge(updated_at_ms);
}

std::string FormatCloudSyncAge(int64_t updated_at_ms) {
    if (updated_at_ms == 0) {
        return "等待同步";
    }
    std::string text = FormatElapsedAge(updated_at_ms);
    const int64_t now_ms = esp_timer_get_time() / 1000;
    const int64_t age_ms = now_ms >= updated_at_ms ? now_ms - updated_at_ms : 0;
    if (age_ms > 120000) {
        text += "，可能过期";
    }
    return text;
}

uint8_t GetFaceRosterSlotState(const VisionFaceRosterFrame& roster, size_t slot_index) {
    switch (slot_index) {
        case 0:
            return roster.slot1_state;
        case 1:
            return roster.slot2_state;
        default:
            return 0;
    }
}

int HexDigitValue(char ch) {
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return ch - 'a' + 10;
    }
    if (ch >= 'A' && ch <= 'F') {
        return ch - 'A' + 10;
    }
    return -1;
}

bool AppendUtf8Codepoint(std::string& output, uint32_t codepoint) {
    if (codepoint == 0 || codepoint > 0x10FFFF ||
        (codepoint >= 0xD800 && codepoint <= 0xDFFF)) {
        return false;
    }
    if (codepoint <= 0x7F) {
        output.push_back(static_cast<char>(codepoint));
    } else if (codepoint <= 0x7FF) {
        output.push_back(static_cast<char>(0xC0 | (codepoint >> 6)));
        output.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    } else if (codepoint <= 0xFFFF) {
        output.push_back(static_cast<char>(0xE0 | (codepoint >> 12)));
        output.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
        output.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    } else {
        output.push_back(static_cast<char>(0xF0 | (codepoint >> 18)));
        output.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F)));
        output.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
        output.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    }
    return true;
}

std::string DecodeCameraLabelKey(const std::string& raw) {
    if (raw.size() < 2 || raw[0] != 'u') {
        return raw;
    }

    std::string decoded;
    size_t token_start = 1;
    while (token_start < raw.size()) {
        const size_t token_end = raw.find('_', token_start);
        const size_t end = token_end == std::string::npos ? raw.size() : token_end;
        if (end == token_start || end - token_start > 6) {
            return raw;
        }

        uint32_t codepoint = 0;
        for (size_t i = token_start; i < end; ++i) {
            const int digit = HexDigitValue(raw[i]);
            if (digit < 0) {
                return raw;
            }
            codepoint = (codepoint << 4) | static_cast<uint32_t>(digit);
        }
        if (!AppendUtf8Codepoint(decoded, codepoint)) {
            return raw;
        }

        if (token_end == std::string::npos) {
            break;
        }
        token_start = token_end + 1;
    }
    return decoded.empty() ? raw : decoded;
}

std::string CleanVisionFaceName(const char* name) {
    std::string result;
    for (size_t i = 0; i < kVisionFaceNameBytes && name[i] != '\0'; ++i) {
        result.push_back(name[i]);
    }
    return DecodeCameraLabelKey(result);
}

std::string BuildVisionEnrollmentProgress(const VisionEnrollmentFrame& enrollment) {
    const int target = enrollment.target_samples > 0 ? enrollment.target_samples : 20;
    const int captured = std::min<int>(enrollment.captured_samples, target);
    constexpr int kBarWidth = 12;
    const int filled = target > 0 ? (captured * kBarWidth + target / 2) / target : 0;

    std::string bar = "[";
    for (int i = 0; i < kBarWidth; ++i) {
        bar += i < filled ? "#" : "-";
    }
    bar += "] ";
    bar += std::to_string(captured);
    bar += "/";
    bar += std::to_string(target);
    return bar;
}

std::string GetVisionFaceSlotName(const VisionBridgeSnapshot& vision, size_t slot_index) {
    if (slot_index >= kVisionFaceRosterSlotCount) {
        return "";
    }

    std::string name = CleanVisionFaceName(vision.face_names[slot_index]);
    if (!name.empty()) {
        return name;
    }
    return "未命名人脸" + std::to_string(slot_index + 1);
}

std::string BuildKnownFaceRosterSummary(const VisionBridgeSnapshot& vision) {
    std::string summary;
    for (size_t slot = 0; slot < kVisionFaceRosterSlotCount; ++slot) {
        const uint8_t state = GetFaceRosterSlotState(vision.roster, slot);
        if (state == 0) {
            continue;
        }
        if (!summary.empty()) {
            summary += "、";
        }
        summary += GetVisionFaceSlotName(vision, slot);
    }
    return summary.empty() ? "暂无已录入人脸" : summary;
}

std::string BuildCurrentFaceIdentitySummary(const VisionBridgeSnapshot& vision) {
    if (vision.identity.status != kVisionIdentityKnown || vision.identity.slot_id == 0) {
        return "";
    }
    const size_t slot_index = static_cast<size_t>(vision.identity.slot_id - 1);
    if (slot_index >= kVisionFaceRosterSlotCount ||
        GetFaceRosterSlotState(vision.roster, slot_index) == 0) {
        return "已识别录入对象";
    }
    return "当前是" + GetVisionFaceSlotName(vision, slot_index);
}

std::string BuildFaceRecognitionUiStatus(const VisionBridgeSnapshot& vision) {
    if (!vision.online) {
        return "离线";
    }
    if (vision.enrollment.active != 0 || vision.identity.status == kVisionIdentityEnrolling) {
        return "录入中";
    }
    if (vision.identity.status == kVisionIdentityKnown && vision.identity.slot_id > 0) {
        const size_t slot_index = static_cast<size_t>(vision.identity.slot_id - 1);
        if (slot_index < kVisionFaceRosterSlotCount) {
            return GetVisionFaceSlotName(vision, slot_index);
        }
        return "已录入";
    }

    const bool face_detected = vision.face.width > 0 && vision.face.height > 0;
    if (face_detected || vision.presence.status == kVisionPresencePerson) {
        return "有人";
    }
    return "无人";
}

int CountJsonArrayItems(const std::string& json, const char* key) {
    cJSON* root = cJSON_Parse(json.c_str());
    if (root == nullptr) {
        return 0;
    }

    cJSON* items = cJSON_GetObjectItemCaseSensitive(root, key);
    const int count = cJSON_IsArray(items) ? cJSON_GetArraySize(items) : 0;
    cJSON_Delete(root);
    return count;
}

std::string JsonObjectBrief(cJSON* object) {
    static constexpr const char* kPreferredKeys[] = {
        "name",
        "role",
        "relation",
        "face_label",
        "phone",
        "title",
        "condition",
        "disease",
        "medication",
        "content",
        "text",
        "note",
        "notes",
    };

    std::string text;
    for (const char* key : kPreferredKeys) {
        cJSON* value = cJSON_GetObjectItemCaseSensitive(object, key);
        if (cJSON_IsString(value) && value->valuestring != nullptr && value->valuestring[0] != '\0') {
            if (!text.empty()) {
                text += "/";
            }
            text += value->valuestring;
        } else if (cJSON_IsNumber(value)) {
            if (!text.empty()) {
                text += "/";
            }
            text += std::to_string(value->valueint);
        }
    }

    if (!text.empty()) {
        return text;
    }

    char* printed = cJSON_PrintUnformatted(object);
    if (printed == nullptr) {
        return "已填写";
    }
    text = printed;
    cJSON_free(printed);
    return text.empty() ? "已填写" : text;
}

std::string JsonValueBrief(cJSON* value) {
    if (cJSON_IsString(value)) {
        return (value->valuestring != nullptr && value->valuestring[0] != '\0') ? value->valuestring : "未填写";
    }
    if (cJSON_IsNumber(value)) {
        if (value->valuedouble == static_cast<double>(value->valueint)) {
            return std::to_string(value->valueint);
        }
        char buffer[32] = {0};
        std::snprintf(buffer, sizeof(buffer), "%.1f", value->valuedouble);
        return buffer;
    }
    if (cJSON_IsBool(value)) {
        return cJSON_IsTrue(value) ? "是" : "否";
    }
    if (cJSON_IsObject(value)) {
        return JsonObjectBrief(value);
    }
    return "已填写";
}

std::string JsonArraySummary(cJSON* array, int max_items = 4) {
    if (!cJSON_IsArray(array) || cJSON_GetArraySize(array) == 0) {
        return "未填写";
    }

    std::string text;
    int shown = 0;
    cJSON* item = nullptr;
    cJSON_ArrayForEach(item, array) {
        if (shown >= max_items) {
            break;
        }
        const std::string item_text = JsonValueBrief(item);
        if (item_text.empty() || item_text == "未填写") {
            continue;
        }
        if (!text.empty()) {
            text += "、";
        }
        text += item_text;
        ++shown;
    }

    const int total = cJSON_GetArraySize(array);
    if (text.empty()) {
        return "未填写";
    }
    if (total > shown) {
        text += " 等";
        text += std::to_string(total);
        text += "项";
    }
    return text;
}

std::string JsonFieldSummary(cJSON* root, const char* key) {
    cJSON* value = cJSON_GetObjectItemCaseSensitive(root, key);
    if (value == nullptr || cJSON_IsNull(value)) {
        return "未填写";
    }
    if (cJSON_IsArray(value)) {
        return JsonArraySummary(value);
    }
    return JsonValueBrief(value);
}

void AppendSettingsLine(std::string& text, const char* label, const std::string& value) {
    text += label;
    text += "  ";
    text += value.empty() ? "未填写" : value;
    text += "\n";
}

std::string JsonStringField(cJSON* object, const char* key) {
    cJSON* value = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!cJSON_IsString(value) || value->valuestring == nullptr) {
        return {};
    }
    return value->valuestring;
}

int64_t JsonInt64Field(cJSON* object, const char* key, int64_t default_value = 0) {
    cJSON* value = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!cJSON_IsNumber(value)) {
        return default_value;
    }
    return static_cast<int64_t>(value->valuedouble);
}

bool JsonBoolField(cJSON* object, const char* key, bool default_value = true) {
    cJSON* value = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!cJSON_IsBool(value)) {
        return default_value;
    }
    return cJSON_IsTrue(value);
}

const char* RepeatRuleLabel(const std::string& rule) {
    if (rule == "once") {
        return "单次";
    }
    if (rule == "daily") {
        return "每天";
    }
    if (rule == "weekly") {
        return "每周";
    }
    return rule.empty() ? "未设置" : rule.c_str();
}

const char* WeekdayLabel(int weekday) {
    static constexpr const char* kWeekdays[] = {
        "周一", "周二", "周三", "周四", "周五", "周六", "周日",
    };
    if (weekday < 0 || weekday >= static_cast<int>(sizeof(kWeekdays) / sizeof(kWeekdays[0]))) {
        return "";
    }
    return kWeekdays[weekday];
}

std::string FormatDurationSeconds(int64_t seconds) {
    if (seconds <= 0) {
        return "未设置";
    }
    if (seconds < 60) {
        return std::to_string(seconds) + "秒";
    }
    const int64_t minutes = seconds / 60;
    const int64_t remain_seconds = seconds % 60;
    if (minutes < 60) {
        return remain_seconds == 0
            ? std::to_string(minutes) + "分钟"
            : std::to_string(minutes) + "分" + std::to_string(remain_seconds) + "秒";
    }
    const int64_t hours = minutes / 60;
    const int64_t remain_minutes = minutes % 60;
    return remain_minutes == 0
        ? std::to_string(hours) + "小时"
        : std::to_string(hours) + "小时" + std::to_string(remain_minutes) + "分";
}

std::string FormatEpochMinute(int64_t epoch) {
    if (epoch <= 1000000000) {
        return "未设置";
    }
    std::tm timeinfo = {};
    time_t raw_time = static_cast<time_t>(epoch);
    localtime_r(&raw_time, &timeinfo);

    char buffer[32] = {0};
    std::snprintf(buffer, sizeof(buffer), "%02d-%02d %02d:%02d",
                  timeinfo.tm_mon + 1,
                  timeinfo.tm_mday,
                  timeinfo.tm_hour,
                  timeinfo.tm_min);
    return buffer;
}

std::string BuildReminderWhen(cJSON* item) {
    const std::string type = JsonStringField(item, "type");
    const std::string repeat_rule = JsonStringField(item, "repeat_rule");
    const std::string time_hhmm = JsonStringField(item, "time_hhmm");
    const int64_t at_epoch = JsonInt64Field(item, "at_epoch");
    const int64_t duration_s = JsonInt64Field(item, "duration_s");
    const int weekday = static_cast<int>(JsonInt64Field(item, "weekday", -1));

    if (type == "countdown") {
        return "倒计时 " + FormatDurationSeconds(duration_s);
    }
    if (repeat_rule == "daily") {
        return std::string("每天 ") + (time_hhmm.empty() ? "未设置" : time_hhmm);
    }
    if (repeat_rule == "weekly") {
        std::string text = "每周";
        const char* weekday_label = WeekdayLabel(weekday);
        if (weekday_label[0] != '\0') {
            text = std::string("每") + weekday_label;
        }
        text += " ";
        text += time_hhmm.empty() ? "未设置" : time_hhmm;
        return text;
    }
    if (repeat_rule == "once") {
        return "单次 " + FormatEpochMinute(at_epoch);
    }
    if (!time_hhmm.empty()) {
        return std::string(RepeatRuleLabel(repeat_rule)) + " " + time_hhmm;
    }
    return FormatEpochMinute(at_epoch);
}

std::string ReminderTypeLabel(cJSON* item, bool care_item) {
    const std::string type = JsonStringField(item, "type");
    if (care_item && type == "medication") {
        return "用药";
    }
    if (care_item) {
        return "照护";
    }
    if (type == "countdown") {
        return "倒计时";
    }
    if (type == "alarm") {
        return "闹钟";
    }
    return "提醒";
}

void AppendReminderItems(std::string& text, const char* section_title, const std::string& json, bool care_item) {
    cJSON* root = cJSON_Parse(json.c_str());
    cJSON* items = root != nullptr ? cJSON_GetObjectItemCaseSensitive(root, "items") : nullptr;
    const int count = cJSON_IsArray(items) ? cJSON_GetArraySize(items) : 0;

    text += section_title;
    text += "  ";
    text += std::to_string(count);
    text += "项\n";
    if (count == 0) {
        text += "  暂无\n";
        if (root != nullptr) {
            cJSON_Delete(root);
        }
        return;
    }

    for (int i = 0; i < count; ++i) {
        cJSON* item = cJSON_GetArrayItem(items, i);
        if (!cJSON_IsObject(item)) {
            continue;
        }

        const std::string title = JsonStringField(item, "title");
        const std::string message = JsonStringField(item, "message");
        const std::string medicine_name = JsonStringField(item, "medicine_name");
        const std::string dosage = JsonStringField(item, "dosage");
        const std::string notes = JsonStringField(item, "notes");
        const std::string spoken_message = JsonStringField(item, "spoken_message");
        const bool enabled = JsonBoolField(item, "enabled", true);
        const int64_t last_trigger_epoch = JsonInt64Field(item, "last_trigger_epoch");
        const int64_t last_ack_epoch = JsonInt64Field(item, "last_ack_epoch");

        text += "\n";
        text += std::to_string(i + 1);
        text += ". ";
        text += ReminderTypeLabel(item, care_item);
        text += enabled ? " 已启用" : " 已停用";
        text += "\n";
        AppendSettingsLine(text, "标题      ", title.empty() ? message : title);
        AppendSettingsLine(text, "时间      ", BuildReminderWhen(item));
        if (care_item && !medicine_name.empty()) {
            AppendSettingsLine(text, "药品      ", dosage.empty() ? medicine_name : medicine_name + " " + dosage);
        }
        if (!message.empty() && message != title) {
            AppendSettingsLine(text, "内容      ", message);
        }
        if (!notes.empty()) {
            AppendSettingsLine(text, "备注      ", notes);
        }
        if (!spoken_message.empty()) {
            AppendSettingsLine(text, "播报      ", spoken_message);
        }
        if (last_trigger_epoch > 1000000000) {
            AppendSettingsLine(text, "上次触发  ", FormatEpochMinute(last_trigger_epoch));
        }
        if (care_item && last_ack_epoch > 1000000000) {
            AppendSettingsLine(text, "上次确认  ", FormatEpochMinute(last_ack_epoch));
        }
    }

    if (root != nullptr) {
        cJSON_Delete(root);
    }
}

std::string FormatUptime() {
    const int64_t total_seconds = esp_timer_get_time() / 1000000;
    const int hours = static_cast<int>(total_seconds / 3600);
    const int minutes = static_cast<int>((total_seconds % 3600) / 60);
    const int seconds = static_cast<int>(total_seconds % 60);

    char buffer[32] = {0};
    if (hours > 0) {
        std::snprintf(buffer, sizeof(buffer), "%d小时%02d分", hours, minutes);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%d分%02d秒", minutes, seconds);
    }
    return buffer;
}

}  // namespace

VisionBridgeSnapshot ElderlyGuardianBoard::GetVisionBridgeSnapshot() const {
    return vision_bridge_.GetSnapshot();
}

void ElderlyGuardianBoard::OnCloudStatusMessage(const cJSON* root) {
    const cJSON* payload = cJSON_GetObjectItemCaseSensitive(root, "payload");
    if (!cJSON_IsObject(payload)) {
        return;
    }

    CloudStatusCache next;
    next.received = true;
    next.updated_at_ms = esp_timer_get_time() / 1000;

    const cJSON* server = cJSON_GetObjectItemCaseSensitive(payload, "server");
    next.server_online = !cJSON_IsObject(server) ||
                         cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(server, "online"));

    const cJSON* feishu = cJSON_GetObjectItemCaseSensitive(payload, "feishu");
    if (cJSON_IsObject(feishu)) {
        next.feishu_enabled = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(feishu, "enabled"));
        next.feishu_connected = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(feishu, "connected"));
    }

    const cJSON* mode = cJSON_GetObjectItemCaseSensitive(payload, "mode");
    if (cJSON_IsObject(mode)) {
        next.mode_label = JsonStringField(const_cast<cJSON*>(mode), "label");
        next.privacy_quiet = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(mode, "privacy_quiet"));
    }
    if (next.mode_label.empty()) {
        next.mode_label = next.privacy_quiet ? "安静" : "正常";
    }

    const cJSON* automation = cJSON_GetObjectItemCaseSensitive(payload, "automation");
    if (cJSON_IsObject(automation)) {
        const cJSON* count = cJSON_GetObjectItemCaseSensitive(automation, "count");
        next.automation_count = cJSON_IsNumber(count) ? count->valueint : 0;
        const cJSON* items = cJSON_GetObjectItemCaseSensitive(automation, "items");
        if (cJSON_IsArray(items)) {
            const int item_count = cJSON_GetArraySize(items);
            for (int i = 0; i < item_count; ++i) {
                cJSON* item = cJSON_GetArrayItem(items, i);
                if (!cJSON_IsObject(item)) {
                    continue;
                }
                CloudAutomationItem summary;
                summary.name = JsonStringField(item, "name");
                summary.focus = JsonStringField(item, "focus");
                summary.interval_text = JsonStringField(item, "interval_text");
                summary.end_text = JsonStringField(item, "end_text");
                summary.notify_text = JsonStringField(item, "notify_text");
                summary.report_policy_text = JsonStringField(item, "report_policy_text");
                next.automations.push_back(summary);
            }
            if (next.automation_count <= 0) {
                next.automation_count = static_cast<int>(next.automations.size());
            }
        }
    }

    const cJSON* family_messages = cJSON_GetObjectItemCaseSensitive(payload, "family_messages");
    if (cJSON_IsObject(family_messages)) {
        const cJSON* unread_count = cJSON_GetObjectItemCaseSensitive(family_messages, "unread_count");
        next.family_message_unread_count = cJSON_IsNumber(unread_count) ? unread_count->valueint : 0;
        const cJSON* items = cJSON_GetObjectItemCaseSensitive(family_messages, "items");
        if (cJSON_IsArray(items)) {
            const int item_count = std::min(cJSON_GetArraySize(items), 10);
            for (int i = 0; i < item_count; ++i) {
                cJSON* item = cJSON_GetArrayItem(items, i);
                if (!cJSON_IsObject(item)) {
                    continue;
                }
                CloudFamilyMessageItem message;
                message.id = JsonStringField(item, "id");
                message.text = JsonStringField(item, "text");
                message.created_at = JsonStringField(item, "created_at");
                if (!message.text.empty()) {
                    next.family_messages.push_back(std::move(message));
                }
            }
            if (next.family_message_unread_count <= 0) {
                next.family_message_unread_count = static_cast<int>(next.family_messages.size());
            }
        }
    }

    {
        std::lock_guard<std::mutex> lock(cloud_status_mutex_);
        cloud_status_ = next;
    }
    const int family_message_count = next.family_message_unread_count;
    Application::GetInstance().Schedule([this, family_message_count]() {
        auto* display = GetDisplay();
        if (display != nullptr) {
            display->SetFamilyMessageCount(family_message_count);
        }
    });
    MaybeRefreshSettingsCloudStatusPage();
}

ElderlyGuardianBoard::CloudStatusCache ElderlyGuardianBoard::GetCloudStatusCache() const {
    std::lock_guard<std::mutex> lock(cloud_status_mutex_);
    return cloud_status_;
}

void ElderlyGuardianBoard::MaybeRefreshSettingsCloudStatusPage() {
    bool should_refresh = false;
    {
        std::lock_guard<std::mutex> lock(settings_mutex_);
        should_refresh = settings_page_active_ &&
                         settings_section_open_ &&
                         settings_confirm_action_ == SettingsConfirmAction::kNone &&
                         (settings_menu_index_ == 0 || settings_menu_index_ == 2 ||
                          settings_menu_index_ == kFamilyMessagesSectionIndex);
    }
    if (!should_refresh) {
        return;
    }
    Application::GetInstance().Schedule([this]() {
        bool should_render = false;
        {
            std::lock_guard<std::mutex> lock(settings_mutex_);
            should_render = settings_page_active_ &&
                            settings_section_open_ &&
                            settings_confirm_action_ == SettingsConfirmAction::kNone &&
                             (settings_menu_index_ == 0 || settings_menu_index_ == 2 ||
                              settings_menu_index_ == kFamilyMessagesSectionIndex);
        }
        if (should_render) {
            RenderSettingsPage();
        }
    });
}

void ElderlyGuardianBoard::MaybeRefreshSettingsVisionPage() {
    bool should_refresh = false;
    {
        std::lock_guard<std::mutex> lock(settings_mutex_);
        should_refresh = settings_page_active_ &&
                         settings_section_open_ &&
                         settings_confirm_action_ == SettingsConfirmAction::kNone &&
                         settings_menu_index_ == kVisionStatusSectionIndex;
    }
    if (!should_refresh) {
        return;
    }

    Application::GetInstance().Schedule([this]() {
        bool should_render = false;
        {
            std::lock_guard<std::mutex> lock(settings_mutex_);
            should_render = settings_page_active_ &&
                            settings_section_open_ &&
                            settings_confirm_action_ == SettingsConfirmAction::kNone &&
                            settings_menu_index_ == kVisionStatusSectionIndex;
        }
        if (should_render) {
            RenderSettingsPage();
        }
    });
}

void ElderlyGuardianBoard::MaybeUpdateVisionFaceStatus(const VisionBridgeSnapshot& snapshot) {
    const std::string status = BuildFaceRecognitionUiStatus(snapshot);
    Application::GetInstance().Schedule([this, status]() {
        auto* display = GetDisplay();
        if (display == nullptr) {
            return;
        }
        display->SetFaceRecognitionStatus(status.c_str());
    });
}

void ElderlyGuardianBoard::MaybeShowVisionEnrollmentProgress(const VisionBridgeSnapshot& snapshot) {
    bool settings_active = false;
    {
        std::lock_guard<std::mutex> lock(settings_mutex_);
        settings_active = settings_page_active_;
    }
    if (settings_active) {
        return;
    }

    const bool active = snapshot.enrollment.active != 0;
    const int captured = static_cast<int>(snapshot.enrollment.captured_samples);
    const int target = snapshot.enrollment.target_samples > 0
        ? static_cast<int>(snapshot.enrollment.target_samples)
        : 20;

    Application::GetInstance().Schedule([this, active, captured, target]() {
        bool settings_active = false;
        {
            std::lock_guard<std::mutex> lock(settings_mutex_);
            settings_active = settings_page_active_;
        }
        if (settings_active) {
            return;
        }

        auto* display = GetDisplay();
        if (display == nullptr) {
            return;
        }

        if (!active) {
            display->HideCountdown();
            return;
        }

        display->SetStatus("人脸录入中");
        display->ShowTaskProgress(
            "人脸录入",
            "请保持正脸，不要转头",
            captured,
            target);
    });
}

ElderlyGuardianBoard::ElderlyGuardianBoard() : boot_button_(BOOT_BUTTON_GPIO) {
    if (IsLocalDevelopmentProfileEnabled()) {
        ApplyLocalDevelopmentProfile();
    }
    InitializeI2c();
    InitializeAudioPath();
    InitializeDisplay();
    InitializeCamera();
    InitializeStorage();
    InitializeButtons();
    motor_controller_.Initialize();
#if MOTOR_TRACK_BOOT_ENABLED
    motor_controller_.StartTracking();
#endif
    InitializeTools();
    InitializeVisionBridge();
}

void ElderlyGuardianBoard::ApplyLocalDevelopmentProfile() {
    const std::string wifi_ssid = kDevWifiSsid;
    const std::string wifi_password = kDevWifiPassword;
    const std::string ota_url = kDevOtaUrl;
    const std::string websocket_url = kDevWebsocketUrl;

    if (ota_url.empty() || websocket_url.empty()) {
        ESP_LOGW(TAG, "Elderly Guardian dev mode enabled but startup overrides are incomplete");
        return;
    }

    if (!wifi_ssid.empty()) {
        auto& ssid_manager = SsidManager::GetInstance();
        ssid_manager.AddSsid(wifi_ssid, wifi_password);

        const auto& ssid_list = ssid_manager.GetSsidList();
        for (size_t i = 0; i < ssid_list.size(); ++i) {
            if (ssid_list[i].ssid == wifi_ssid) {
                ssid_manager.SetDefaultSsid(static_cast<int>(i));
                break;
            }
        }
    }

    Settings wifi_settings("wifi", true);
    wifi_settings.SetString("ota_url", ota_url);

    Settings websocket_settings("websocket", true);
    websocket_settings.SetString("url", websocket_url);
    if (websocket_settings.GetInt("version", 0) == 0) {
        websocket_settings.SetInt("version", 1);
    }

    ESP_LOGI(TAG,
             "Applied local development profile: ssid=%s ota=%s websocket=%s",
             wifi_ssid.c_str(),
             ota_url.c_str(),
             websocket_url.c_str());
}

bool ElderlyGuardianBoard::IsLocalDevelopmentProfileEnabled() const {
#if CONFIG_ELDERLY_GUARDIAN_DEV_MODE
    return true;
#else
    return false;
#endif
}

bool ElderlyGuardianBoard::IsStartupDiagnosticsEnabled() const {
#if CONFIG_ELDERLY_GUARDIAN_STARTUP_DIAGNOSTICS
    return true;
#else
    return false;
#endif
}

void ElderlyGuardianBoard::InitializeI2c() {
    i2c_master_bus_config_t i2c_bus_cfg = {
        .i2c_port = (i2c_port_t)I2C_NUM_0,
        .sda_io_num = AUDIO_CODEC_I2C_SDA_PIN,
        .scl_io_num = AUDIO_CODEC_I2C_SCL_PIN,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .intr_priority = 0,
        .trans_queue_depth = 0,
        .flags = {
            .enable_internal_pullup = 1,
        },
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_bus_cfg, &i2c_bus_));
}

void ElderlyGuardianBoard::InitializeAudioPath() {
    io_expander_ = new Xl9555Expander(i2c_bus_);
    io_expander_->SetOutputState(XL9555_BEEP_BIT, 1);
    io_expander_->SetOutputState(XL9555_SPK_EN_BIT, 0);
    reminder_alert_controller_ = new ReminderAlertController(io_expander_);
    ESP_LOGI(TAG, "Audio path ready, speaker enabled through XL9555");
}

void ElderlyGuardianBoard::InitializeButtons() {
    boot_button_.OnClick([this]() {
        HandleBootButtonClick();
    });
    boot_button_.OnLongPress([this]() {
        auto* display = GetDisplay();
        if (display != nullptr) {
            display->ShowNotification("进入配网模式", 3000);
            display->SetChatMessage("system", "长按 BOOT，切换到配网模式");
        }
        EnterWifiConfigMode();
    });
    StartSettingsKeyTask();
}

void ElderlyGuardianBoard::HandleBootButtonClick() {
    bool settings_active = false;
    {
        std::lock_guard<std::mutex> lock(settings_mutex_);
        settings_active = settings_page_active_;
    }

    if (settings_active) {
        ExitSettingsPage();
        return;
    }

    EnterSettingsPage();
}

void ElderlyGuardianBoard::StartSettingsKeyTask() {
    if (io_expander_ == nullptr) {
        ESP_LOGW(TAG, "Settings keys unavailable: XL9555 is not ready");
        return;
    }

    xTaskCreate([](void* arg) {
        auto* board = static_cast<ElderlyGuardianBoard*>(arg);
        uint8_t last_key = kSettingsKeyNone;
        int64_t confirm_pressed_at_us = 0;
        bool confirm_long_handled = false;
        bool confirm_long_attempted = false;
        constexpr int64_t kConfirmLongPressUs = 1000LL * 1000LL;

        while (true) {
            const uint8_t key = board->io_expander_->ScanKey();
            if (key == kSettingsKey2) {
                if (last_key != kSettingsKey2) {
                    confirm_pressed_at_us = esp_timer_get_time();
                    confirm_long_handled = false;
                    confirm_long_attempted = false;
                } else if (!confirm_long_attempted &&
                           esp_timer_get_time() - confirm_pressed_at_us >= kConfirmLongPressUs) {
                    confirm_long_attempted = true;
                    confirm_long_handled = board->HandleSettingsKeyLongPress(kSettingsKey2);
                }
            } else if (last_key == kSettingsKey2) {
                if (!confirm_long_handled) {
                    board->HandleSettingsKey(kSettingsKey2);
                }
                confirm_pressed_at_us = 0;
                confirm_long_handled = false;
                confirm_long_attempted = false;
            } else if (key != kSettingsKeyNone && last_key == kSettingsKeyNone) {
                board->HandleSettingsKey(key);
            }
            last_key = key;
            vTaskDelay(pdMS_TO_TICKS(80));
        }
    }, "eg_settings_keys", 4 * 1024, this, 1, nullptr);
}

void ElderlyGuardianBoard::HandleSettingsKey(uint8_t key) {
    bool section_open = false;
    SettingsConfirmAction confirm_action = SettingsConfirmAction::kNone;
    bool settings_active = false;
    {
        std::lock_guard<std::mutex> lock(settings_mutex_);
        settings_active = settings_page_active_;
        section_open = settings_section_open_;
        confirm_action = settings_confirm_action_;
    }

    if (!settings_active) {
        if (key == kSettingsKey0) {
            HandleFamilyCallKey();
        } else if (key == kSettingsKey3) {
            EnterFamilyMessagesPage(true);
        }
        return;
    }

    if (confirm_action != SettingsConfirmAction::kNone) {
        if (key == kSettingsKey2) {
            HandleSettingsConfirmAction(confirm_action);
        } else if (key == kSettingsKey0) {
            {
                std::lock_guard<std::mutex> lock(settings_mutex_);
                settings_confirm_action_ = SettingsConfirmAction::kNone;
                settings_section_open_ = false;
            }
            RenderSettingsPage();
        }
        return;
    }

    switch (key) {
        case kSettingsKey3:
            if (section_open && settings_menu_index_ == kFamilyMessagesSectionIndex) {
                MoveFamilyMessageSelection(-1);
            } else if (section_open) {
                auto* display = GetDisplay();
                if (display != nullptr) {
                    display->ScrollSettingsDetail(-1);
                }
            } else {
                MoveSettingsSelection(-1);
            }
            break;
        case kSettingsKey1:
            if (section_open && settings_menu_index_ == kFamilyMessagesSectionIndex) {
                MoveFamilyMessageSelection(1);
            } else if (section_open) {
                auto* display = GetDisplay();
                if (display != nullptr) {
                    display->ScrollSettingsDetail(1);
                }
            } else {
                MoveSettingsSelection(1);
            }
            break;
        case kSettingsKey2:
            if (section_open && settings_menu_index_ == kFamilyMessagesSectionIndex) {
                ActivateFamilyMessageSelection();
            } else {
                OpenSettingsSection();
            }
            break;
        case kSettingsKey0:
            {
                bool exit_page = false;
                {
                    std::lock_guard<std::mutex> lock(settings_mutex_);
                    if (settings_section_open_ && family_messages_direct_entry_) {
                        exit_page = true;
                    } else if (settings_section_open_) {
                        settings_section_open_ = false;
                        settings_confirm_action_ = SettingsConfirmAction::kNone;
                    } else {
                        exit_page = true;
                    }
                }
                if (exit_page) {
                    ExitSettingsPage();
                } else {
                    RenderSettingsPage();
                }
            }
            break;
        default:
            break;
    }
}

bool ElderlyGuardianBoard::HandleSettingsKeyLongPress(uint8_t key) {
    if (key != kSettingsKey2) {
        return false;
    }

    bool family_messages_open = false;
    {
        std::lock_guard<std::mutex> lock(settings_mutex_);
        family_messages_open = settings_page_active_ &&
                               settings_section_open_ &&
                               settings_confirm_action_ == SettingsConfirmAction::kNone &&
                               settings_menu_index_ == kFamilyMessagesSectionIndex;
    }
    if (!family_messages_open) {
        return false;
    }

    MarkSelectedFamilyMessageRead();
    return true;
}

void ElderlyGuardianBoard::HandleFamilyCallKey() {
    auto& app = Application::GetInstance();
    if (app.GetDeviceState() != kDeviceStateIdle || app.IsAudioInputBlocked()) {
        auto* display = GetDisplay();
        if (display != nullptr) {
            display->ShowNotification("当前无法呼叫家属", 2000);
        }
        return;
    }
    app.RequestFamilyCall();
}

void ElderlyGuardianBoard::EnterFamilyMessagesPage(bool direct_entry) {
    auto& app = Application::GetInstance();
    if (direct_entry && (app.GetDeviceState() != kDeviceStateIdle || app.IsAudioInputBlocked())) {
        auto* display = GetDisplay();
        if (display != nullptr) {
            display->ShowNotification("当前无法查看家属留言", 2000);
        }
        return;
    }

    {
        std::lock_guard<std::mutex> lock(settings_mutex_);
        settings_page_active_ = true;
        settings_section_open_ = true;
        settings_confirm_action_ = SettingsConfirmAction::kNone;
        settings_menu_index_ = kFamilyMessagesSectionIndex;
        family_message_index_ = 0;
        family_messages_direct_entry_ = direct_entry;
    }
    RenderSettingsPage();
}

void ElderlyGuardianBoard::MoveFamilyMessageSelection(int delta) {
    const CloudStatusCache cloud = GetCloudStatusCache();
    {
        std::lock_guard<std::mutex> lock(settings_mutex_);
        const int count = static_cast<int>(cloud.family_messages.size()) + 1;
        int next = static_cast<int>(family_message_index_) + delta;
        if (next < 0) {
            next = count - 1;
        } else if (next >= count) {
            next = 0;
        }
        family_message_index_ = static_cast<size_t>(next);
    }
    RenderSettingsPage();
}

void ElderlyGuardianBoard::ActivateFamilyMessageSelection() {
    const CloudStatusCache cloud = GetCloudStatusCache();
    size_t selected_index = 0;
    {
        std::lock_guard<std::mutex> lock(settings_mutex_);
        selected_index = family_message_index_;
    }

    if (selected_index == 0) {
        RequestFamilyMessageRead("", true);
        return;
    }

    const size_t message_index = selected_index - 1;
    if (message_index >= cloud.family_messages.size()) {
        auto* display = GetDisplay();
        if (display != nullptr) {
            display->ShowNotification("暂无家属留言", 1800);
        }
        return;
    }

    const std::string spoken_text = "家属转告您：" + cloud.family_messages[message_index].text;
    RequestSpeechAnnouncement(spoken_text, "family_message");
    auto* display = GetDisplay();
    if (display != nullptr) {
        display->ShowNotification("正在播报家属留言", 1800);
    }
}

void ElderlyGuardianBoard::MarkSelectedFamilyMessageRead() {
    const CloudStatusCache cloud = GetCloudStatusCache();
    size_t selected_index = 0;
    {
        std::lock_guard<std::mutex> lock(settings_mutex_);
        selected_index = family_message_index_;
    }

    if (selected_index == 0) {
        RequestFamilyMessageRead("", true);
        return;
    }

    const size_t message_index = selected_index - 1;
    if (message_index >= cloud.family_messages.size() ||
        cloud.family_messages[message_index].id.empty()) {
        auto* display = GetDisplay();
        if (display != nullptr) {
            display->ShowNotification("留言已更新，请重试", 1800);
        }
        return;
    }
    RequestFamilyMessageRead(cloud.family_messages[message_index].id, false);
}

void ElderlyGuardianBoard::RequestFamilyMessageRead(const std::string& message_id, bool mark_all) {
    cJSON* payload = cJSON_CreateObject();
    cJSON_AddStringToObject(payload, "jsonrpc", "2.0");
    cJSON_AddStringToObject(payload, "method", "notifications/family_messages/mark_read");
    cJSON* params = cJSON_AddObjectToObject(payload, "params");
    cJSON_AddBoolToObject(params, "all", mark_all);
    if (!mark_all) {
        cJSON_AddStringToObject(params, "message_id", message_id.c_str());
    }

    char* payload_str = cJSON_PrintUnformatted(payload);
    std::string payload_json = payload_str ? payload_str : "";
    if (payload_str != nullptr) {
        cJSON_free(payload_str);
    }
    cJSON_Delete(payload);

    if (payload_json.empty()) {
        ESP_LOGW(TAG, "Failed to build family message read payload");
        return;
    }

    Application::GetInstance().SendMcpMessage(payload_json);
    auto* display = GetDisplay();
    if (display != nullptr) {
        display->ShowNotification(mark_all ? "正在标记全部已读" : "正在标记已读", 1500);
    }
}

void ElderlyGuardianBoard::EnterSettingsPage() {
    {
        std::lock_guard<std::mutex> lock(settings_mutex_);
        settings_page_active_ = true;
        settings_section_open_ = false;
        settings_confirm_action_ = SettingsConfirmAction::kNone;
        settings_menu_index_ = 0;
        family_message_index_ = 0;
        family_messages_direct_entry_ = false;
    }
    RenderSettingsPage();
}

void ElderlyGuardianBoard::ExitSettingsPage() {
    {
        std::lock_guard<std::mutex> lock(settings_mutex_);
        settings_page_active_ = false;
        settings_section_open_ = false;
        settings_confirm_action_ = SettingsConfirmAction::kNone;
        family_messages_direct_entry_ = false;
    }

    auto* display = GetDisplay();
    if (display != nullptr) {
        display->HideSettingsPage();
        display->SetStatus("待命中");
        display->ShowNotification("已退出设置", 1500);
    }
}

void ElderlyGuardianBoard::MoveSettingsSelection(int delta) {
    {
        std::lock_guard<std::mutex> lock(settings_mutex_);
        if (!settings_page_active_) {
            return;
        }
        const int count = static_cast<int>(kSettingsSectionCount);
        int next = static_cast<int>(settings_menu_index_) + delta;
        if (next < 0) {
            next = count - 1;
        } else if (next >= count) {
            next = 0;
        }
        settings_menu_index_ = static_cast<size_t>(next);
    }
    RenderSettingsPage();
}

void ElderlyGuardianBoard::OpenSettingsSection() {
    bool already_open = false;
    bool factory_reset_section = false;
    bool clear_faces_section = false;
    {
        std::lock_guard<std::mutex> lock(settings_mutex_);
        if (!settings_page_active_) {
            return;
        }
        already_open = settings_section_open_;
        settings_section_open_ = true;
        settings_confirm_action_ = SettingsConfirmAction::kNone;
        factory_reset_section = settings_menu_index_ == kFactoryResetSectionIndex;
        clear_faces_section = settings_menu_index_ == kClearVisionFacesSectionIndex;
        if (factory_reset_section) {
            settings_confirm_action_ = SettingsConfirmAction::kFactoryReset;
        } else if (clear_faces_section) {
            settings_confirm_action_ = SettingsConfirmAction::kClearVisionFaces;
        }
    }

    RenderSettingsPage();
    if (already_open && !factory_reset_section && !clear_faces_section) {
        auto* display = GetDisplay();
        if (display != nullptr) {
            display->ShowNotification("该设置项后续接入", 1500);
        }
    }
}

void ElderlyGuardianBoard::HandleSettingsConfirmAction(SettingsConfirmAction action) {
    switch (action) {
        case SettingsConfirmAction::kFactoryReset:
            HandleFactoryResetAction();
            break;
        case SettingsConfirmAction::kClearVisionFaces:
            HandleClearVisionFacesAction();
            break;
        case SettingsConfirmAction::kNone:
        default:
            break;
    }
}

void ElderlyGuardianBoard::HandleFactoryResetAction() {
    {
        std::lock_guard<std::mutex> lock(settings_mutex_);
        if (!settings_page_active_ ||
            !settings_section_open_ ||
            settings_menu_index_ != kFactoryResetSectionIndex ||
            settings_confirm_action_ != SettingsConfirmAction::kFactoryReset) {
            return;
        }
    }

    auto* display = GetDisplay();
    if (display != nullptr) {
        display->ShowNotification("正在恢复初始状态", 2000);
    }

    const bool ok = ResetApplicationDataToFactoryDefaults();

    {
        std::lock_guard<std::mutex> lock(settings_mutex_);
        settings_section_open_ = false;
        settings_confirm_action_ = SettingsConfirmAction::kNone;
    }

    RenderSettingsPage();
    if (display != nullptr) {
        display->ShowNotification(ok ? "已恢复初始状态" : "恢复失败，请检查TF卡/摄像头", ok ? 2500 : 3500);
    }
}

void ElderlyGuardianBoard::HandleClearVisionFacesAction() {
    {
        std::lock_guard<std::mutex> lock(settings_mutex_);
        if (!settings_page_active_ ||
            !settings_section_open_ ||
            settings_menu_index_ != kClearVisionFacesSectionIndex ||
            settings_confirm_action_ != SettingsConfirmAction::kClearVisionFaces) {
            return;
        }
    }

    auto* display = GetDisplay();
    if (display != nullptr) {
        display->ShowNotification("正在清空摄像头人脸录入", 2000);
    }

    const bool ok = ClearVisionFaceEnrollments();

    {
        std::lock_guard<std::mutex> lock(settings_mutex_);
        settings_confirm_action_ = SettingsConfirmAction::kNone;
        settings_section_open_ = false;
        settings_menu_index_ = kClearVisionFacesSectionIndex;
    }

    RenderSettingsPage();
    if (display != nullptr) {
        display->ShowNotification(ok ? "已清空摄像头人脸录入" : "清空失败，请检查摄像头连接", ok ? 2500 : 3500);
    }
}

bool ElderlyGuardianBoard::ResetApplicationDataToFactoryDefaults() {
    if (reminder_alert_controller_ != nullptr) {
        reminder_alert_controller_->Stop();
    }

    const bool schedule_ok = schedule_service_.ClearAll();
    const bool care_ok = care_service_.ClearAll();
    const bool cron_ok = cron_service_.ClearAll();
    const bool storage_ok = tf_storage_.ResetApplicationData();
    const bool vision_ok = ClearVisionFaceEnrollments();

    ESP_LOGI(TAG,
             "Factory reset application data: schedule=%s care=%s cron=%s storage=%s vision=%s",
             schedule_ok ? "ok" : "fail",
             care_ok ? "ok" : "fail",
             cron_ok ? "ok" : "fail",
             storage_ok ? "ok" : "fail",
             vision_ok ? "ok" : "fail");

    return schedule_ok && care_ok && cron_ok && storage_ok && vision_ok;
}

bool ElderlyGuardianBoard::ClearVisionFaceEnrollments() {
    return vision_bridge_.ClearFaceEnrollments();
}

void ElderlyGuardianBoard::RenderSettingsPage() {
    bool section_open = false;
    size_t selected_index = 0;
    SettingsConfirmAction confirm_action = SettingsConfirmAction::kNone;
    {
        std::lock_guard<std::mutex> lock(settings_mutex_);
        if (!settings_page_active_) {
            return;
        }
        section_open = settings_section_open_;
        selected_index = settings_menu_index_;
        confirm_action = settings_confirm_action_;
    }

    auto* display = GetDisplay();
    if (display != nullptr) {
        if (section_open) {
            if (selected_index == kFamilyMessagesSectionIndex) {
                const CloudStatusCache cloud = GetCloudStatusCache();
                size_t message_index = 0;
                {
                    std::lock_guard<std::mutex> lock(settings_mutex_);
                    if (family_message_index_ > cloud.family_messages.size()) {
                        family_message_index_ = 0;
                    }
                    message_index = family_message_index_;
                }
                std::vector<const char*> message_labels;
                message_labels.reserve(cloud.family_messages.size());
                for (const auto& message : cloud.family_messages) {
                    message_labels.push_back(message.text.c_str());
                }
                display->ShowSettingsActionMenu("家属留言",
                                                "全部已读",
                                                message_labels.data(),
                                                message_labels.size(),
                                                message_index,
                                                "KEY2 操作 · 长按KEY2 已读 · KEY0 返回");
                return;
            }
            const std::string detail = BuildSettingsSectionText();
            if (confirm_action == SettingsConfirmAction::kFactoryReset) {
                display->ShowSettingsMenu("设置中心",
                                          kSettingsSections,
                                          kSettingsSectionCount,
                                          selected_index,
                                          "KEY2 确定 · KEY0 取消");
                display->ShowSettingsConfirm("恢复出厂设置？",
                                             detail.c_str(),
                                             "KEY2 确定",
                                             "KEY0 取消",
                                             "KEY2 确定 · KEY0 取消");
            } else if (confirm_action == SettingsConfirmAction::kClearVisionFaces) {
                display->ShowSettingsMenu("设置中心",
                                          kSettingsSections,
                                          kSettingsSectionCount,
                                          selected_index,
                                          "KEY2 确定 · KEY0 取消");
                display->ShowSettingsConfirm("删除人脸录入？",
                                             "将删除摄像头里已录入的人脸识别名单。\n删除后需要重新录入，不影响老人档案、提醒、WiFi 和服务器连接。",
                                             "KEY2 确定",
                                             "KEY0 取消",
                                             "KEY2 确定 · KEY0 取消");
            } else {
                display->ShowSettingsDetail(kSettingsSections[selected_index], detail.c_str(), "KEY3 上滚 · KEY1 下滚 · KEY0 返回");
            }
        } else {
            display->ShowSettingsMenu("设置中心",
                                      kSettingsSections,
                                      kSettingsSectionCount,
                                      selected_index,
                                      "KEY3 上 · KEY1 下 · KEY2 进入 · KEY0 退出");
        }
    }
}

std::string ElderlyGuardianBoard::BuildSettingsMenuText() const {
    std::lock_guard<std::mutex> lock(settings_mutex_);

    std::string text = "设置中心\n";
    for (size_t i = 0; i < kSettingsSectionCount; ++i) {
        text += (i == settings_menu_index_) ? "> " : "  ";
        text += kSettingsSections[i];
        text += "\n";
    }
    text += "\nKEY3上 KEY1下\nKEY2进入 KEY0退出";
    return text;
}

std::string ElderlyGuardianBoard::BuildSettingsSectionText() {
    size_t selected_index = 0;
    {
        std::lock_guard<std::mutex> lock(settings_mutex_);
        selected_index = settings_menu_index_;
    }

    std::string text;
    if (selected_index != kFactoryResetSectionIndex) {
        char header[48] = {0};
        std::snprintf(header, sizeof(header), "%s %u/%u\n",
                      kSettingsSections[selected_index],
                      static_cast<unsigned>(selected_index + 1),
                      static_cast<unsigned>(kSettingsSectionCount));
        text = header;
    }
    switch (selected_index) {
        case 0: {
            auto& wifi = WifiManager::GetInstance();
            const bool wifi_connected = wifi.IsConnected();
            const bool config_mode = wifi.IsConfigMode();
            const bool tf_mounted = tf_storage_.IsMounted();
            const VisionBridgeSnapshot vision = GetVisionBridgeSnapshot();
            const CloudStatusCache cloud = GetCloudStatusCache();
            const bool face_detected = vision.face.width > 0 && vision.face.height > 0;
            const int reminder_count = tf_mounted ? CountJsonArrayItems(schedule_service_.ListItems(), "items") : 0;
            const int care_count = tf_mounted ? CountJsonArrayItems(care_service_.ListItems(), "items") : 0;

            text += "今日看板\n";
            text += "运行状态  ";
            text += DeviceStateLabel(Application::GetInstance().GetDeviceState());
            text += "\n\n";

            text += "连接\n";
            text += "WiFi      ";
            text += wifi_connected ? "已连接" : (config_mode ? "配网中" : "未连接");
            text += "\n";
            if (wifi_connected) {
                text += "SSID      ";
                text += wifi.GetSsid().empty() ? "-" : wifi.GetSsid();
                text += "\n";
                text += "IP        ";
                text += wifi.GetIpAddress().empty() ? "-" : wifi.GetIpAddress();
                text += "\n";
                text += "信号      ";
                text += std::to_string(wifi.GetRssi());
                text += " dBm\n";
            }

            text += "TF卡      ";
            text += tf_mounted ? "已挂载" : "未挂载";
            text += "\n";
            text += "云端服务  ";
            text += (cloud.received && cloud.server_online) ? "已连接" : "等待同步";
            text += "\n";
            text += "云端同步  ";
            text += FormatCloudSyncAge(cloud.updated_at_ms);
            text += "\n\n";

            text += "照护\n";
            text += "本地提醒  ";
            text += std::to_string(reminder_count);
            text += " 项\n";
            text += "照护事项  ";
            text += std::to_string(care_count);
            text += " 项\n";
            text += "飞书通知  ";
            if (!cloud.received) {
                text += "等待同步";
            } else if (!cloud.feishu_enabled) {
                text += "未启用";
            } else {
                text += cloud.feishu_connected ? "已连接" : "未连接";
            }
            text += "\n";
            text += "自动观察  ";
            text += cloud.received ? std::to_string(cloud.automation_count) + " 项进行中" : "等待同步";
            text += "\n";
            text += "当前模式  ";
            text += cloud.received ? cloud.mode_label : "等待同步";
            text += "\n\n";

            text += "视觉\n";
            text += "摄像头    ";
            text += vision.online ? "在线" : "离线";
            text += "\n";
            if (vision.online) {
                text += "人体状态  ";
                text += VisionPresenceLabel(vision.presence.status);
                text += "\n";
                text += "人脸状态  ";
                text += face_detected ? VisionIdentityLabel(vision.identity.status) : "未检测到清晰人脸";
                text += "\n";
                if (face_detected) {
                    text += "人脸框    ";
                    text += std::to_string(vision.face.width);
                    text += "x";
                    text += std::to_string(vision.face.height);
                    text += "\n";
                }
            }

            text += "运行时间  ";
            text += FormatUptime();
            text += "\n";
            break;
        }
        case 1:
            if (!tf_storage_.IsMounted()) {
                text += "TF卡      未挂载\n";
                text += "档案      暂时无法读取\n";
                text += "提示      插入TF卡后重启或重新进入页面\n";
                break;
            }
            {
                const std::string profile_json = tf_storage_.ReadProfile();
                cJSON* profile = cJSON_Parse(profile_json.c_str());
                if (profile == nullptr || !cJSON_IsObject(profile)) {
                    if (profile != nullptr) {
                        cJSON_Delete(profile);
                    }
                    text += "档案      读取失败\n";
                    text += "提示      profile.json 为空或格式异常\n";
                    break;
                }

                text += "档案状态  已读取\n";
                AppendSettingsLine(text, "更新时间  ", JsonFieldSummary(profile, "updated_at"));
                AppendSettingsLine(text, "姓名      ", JsonFieldSummary(profile, "name"));
                AppendSettingsLine(text, "年龄      ", JsonFieldSummary(profile, "age"));
                AppendSettingsLine(text, "性别      ", JsonFieldSummary(profile, "gender"));
                AppendSettingsLine(text, "身份      ", JsonFieldSummary(profile, "role"));
                AppendSettingsLine(text, "关系      ", JsonFieldSummary(profile, "relation"));
                AppendSettingsLine(text, "老人本人  ", JsonFieldSummary(profile, "is_elder"));
                AppendSettingsLine(text, "人脸标签  ", JsonFieldSummary(profile, "face_label"));
                AppendSettingsLine(text, "人脸录入  ", JsonFieldSummary(profile, "face_enrolled"));
                AppendSettingsLine(text, "慢病      ", JsonFieldSummary(profile, "chronic_diseases"));
                AppendSettingsLine(text, "过敏源    ", JsonFieldSummary(profile, "allergies"));
                AppendSettingsLine(text, "病历摘要  ", JsonFieldSummary(profile, "diagnosis_summary"));
                AppendSettingsLine(text, "病史      ", JsonFieldSummary(profile, "medical_history"));
                AppendSettingsLine(text, "当前情况  ", JsonFieldSummary(profile, "current_conditions"));
                AppendSettingsLine(text, "当前用药  ", JsonFieldSummary(profile, "current_medications"));
                AppendSettingsLine(text, "沟通偏好  ", JsonFieldSummary(profile, "communication_preferences"));
                AppendSettingsLine(text, "兴趣话题  ", JsonFieldSummary(profile, "preferred_topics"));
                AppendSettingsLine(text, "照护需求  ", JsonFieldSummary(profile, "care_needs"));
                AppendSettingsLine(text, "备注      ", JsonFieldSummary(profile, "notes"));
                AppendSettingsLine(text, "相关人员  ", JsonFieldSummary(profile, "known_people"));
                AppendSettingsLine(text, "紧急联系人", JsonFieldSummary(profile, "emergency_contacts"));
                cJSON_Delete(profile);
            }
            break;
        case 2:
            {
                const CloudStatusCache cloud = GetCloudStatusCache();
                if (!tf_storage_.IsMounted()) {
                    text += "TF卡      未挂载\n";
                    text += "本地提醒  暂时无法读取\n";
                    text += "提示      插入TF卡后重启或重新进入页面\n\n";
                } else {
                    const std::string schedule_json = schedule_service_.ListItems();
                    const std::string care_json = care_service_.ListItems();
                    text += "本地任务\n";
                    text += "本地提醒  已接入\n";
                    text += "蜂鸣器    已支持\n";
                    text += "语音提醒  已支持\n";
                    text += "说明      到点后会优先播报并触发蜂鸣器\n\n";
                    AppendReminderItems(text, "倒计时/闹钟", schedule_json, false);
                    text += "\n";
                    AppendReminderItems(text, "照护/用药提醒", care_json, true);
                    text += "\n\n";
                }

                text += "云端自动观察\n";
                text += "任务数量  ";
                text += cloud.received ? std::to_string(cloud.automation_count) + "项" : "等待云端同步";
                text += "\n";
                if (!cloud.received) {
                    text += "  云端同步后会显示当前自动观察任务。\n";
                } else if (cloud.automation_count <= 0 || cloud.automations.empty()) {
                    AppendSettingsLine(text, "云端同步  ", FormatCloudSyncAge(cloud.updated_at_ms));
                    text += "  暂无\n";
                } else {
                    AppendSettingsLine(text, "云端同步  ", FormatCloudSyncAge(cloud.updated_at_ms));
                    for (size_t i = 0; i < cloud.automations.size(); ++i) {
                        const auto& item = cloud.automations[i];
                        text += "\n";
                        text += std::to_string(i + 1);
                        text += ". ";
                        text += item.interval_text.empty() ? "按计划 " : "每" + item.interval_text + " ";
                        text += item.focus.empty() ? "画面" : item.focus;
                        text += "\n";
                        AppendSettingsLine(text, "结束      ", item.end_text);
                        AppendSettingsLine(text, "通知      ", item.notify_text);
                        AppendSettingsLine(text, "汇报      ", item.report_policy_text);
                    }
                }
            }
            break;
        case kVisionStatusSectionIndex:
            {
                const VisionBridgeSnapshot vision = GetVisionBridgeSnapshot();
                const bool face_detected = vision.face.width > 0 && vision.face.height > 0;

                text += "摄像头看板\n";
                text += "连接      ";
                text += vision.online ? "摄像头在线" : "摄像头离线";
                text += "\n";
                AppendSettingsLine(text, "最近更新  ", FormatSnapshotAge(vision.updated_at_ms));

                if (!vision.online) {
                    text += "\n当前结果\n";
                    text += "画面状态  暂无摄像头数据\n";
                    text += "识别结果  暂无摄像头数据\n";
                    text += "已录入    暂无摄像头数据\n\n";
                    text += "提示      摄像头不在身边或未上电时，离线是正常状态。\n";
                } else {
                    text += "\n当前结果\n";
                    AppendSettingsLine(text, "画面有人  ", std::string(VisionPresenceLabel(vision.presence.status)));
                    AppendSettingsLine(text, "清晰人脸  ", face_detected ? "检测到" : "未检测到");
                    AppendSettingsLine(text, "已录入    ", BuildKnownFaceRosterSummary(vision));
                    AppendSettingsLine(text, "录入状态  ", vision.enrollment.active ? "正在录入人脸" : "空闲");
                    if (vision.enrollment.active) {
                        AppendSettingsLine(text, "录入进度  ", BuildVisionEnrollmentProgress(vision.enrollment));
                    }

                    std::string identity = "暂无识别对象";
                    if (face_detected) {
                        if (vision.identity.status == kVisionIdentityKnown) {
                            identity = BuildCurrentFaceIdentitySummary(vision);
                            if (identity.empty()) {
                                identity = "已识别录入对象";
                            }
                        } else if (vision.identity.status == kVisionIdentityUnknown) {
                            identity = "有人脸，但不是已录入对象";
                        } else if (vision.identity.status == kVisionIdentityEnrolling) {
                            identity = "正在录入人脸";
                        } else {
                            identity = "等待识别";
                        }
                    }
                    AppendSettingsLine(text, "识别结果  ", identity);

                    text += "\n说明      这里只显示看护时需要知道的状态。\n";
                }
            }
            break;
        case kClearVisionFacesSectionIndex:
            {
                const VisionBridgeSnapshot vision = GetVisionBridgeSnapshot();
                text += "删除人脸录入\n";
                text += "摄像头    ";
                text += vision.online ? "在线" : "离线";
                text += "\n\n";
                text += "进入本项会弹出确认框。\n";
                text += "确认后会删除摄像头端已经录入的人脸识别名单。\n\n";
                text += "不会影响老人档案、提醒、闹钟、WiFi 或服务器连接。";
            }
            break;
        case kFactoryResetSectionIndex:
            text += "将清空提醒、闹钟、倒计时、老人档案、照护记录、记忆日志和摄像头人脸录入。\n\n";
            text += "保留 WiFi、服务器连接和当前固件。";
            break;
        default:
            text += "该设置项待接入\n";
            break;
    }
    return text;
}

void ElderlyGuardianBoard::InitializeDisplay() {
    display_setup_.Initialize(i2c_bus_);
    if (display_setup_.IsReady()) {
        ESP_LOGI(TAG, "Display setup is ready");
    } else {
        ESP_LOGW(TAG, "Display setup is not ready, board will fall back to NoDisplay");
    }
    if (IsStartupDiagnosticsEnabled()) {
        ShowStartupMarker();
    }
}

void ElderlyGuardianBoard::ShowStartupMarker() {
    xTaskCreate([](void* arg) {
        auto* board = static_cast<ElderlyGuardianBoard*>(arg);
        for (int i = 0; i < 100; ++i) {
            auto* display = board->GetDisplay();
            if (display != nullptr && display->IsSetupUICalled()) {
                display->ShowNotification("[EG-MARK]", 8000);
                display->SetChatMessage("system", "[EG-MARK] Elderly Guardian");
                vTaskDelete(nullptr);
                return;
            }
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        vTaskDelete(nullptr);
    }, "eg_marker", 4096, this, 1, nullptr);
}

void ElderlyGuardianBoard::InitializeCamera() {
    camera_driver_.Initialize(i2c_bus_);
}

void ElderlyGuardianBoard::InitializeStorage() {
    memory_injector_.Initialize(&tf_storage_);
    schedule_service_.Initialize(&tf_storage_, &cron_service_);
    care_service_.Initialize(&tf_storage_, &cron_service_);
    xTaskCreate([](void* arg) {
        auto* board = static_cast<ElderlyGuardianBoard*>(arg);
        board->StartStorageServices();
        vTaskDelete(nullptr);
    }, "eg_storage_init", 6 * 1024, this, 1, nullptr);
}

void ElderlyGuardianBoard::StartStorageServices() {
    if (!tf_storage_.Mount()) {
        ESP_LOGW(TAG, "TF storage unavailable, keep voice runtime online and skip local storage services");
        return;
    }

    cron_service_.SetCallback([this](const std::string& message) {
        std::string display_message = message;
        const bool care_trigger = care_service_.HandleCronTrigger(message, &display_message);
        const bool schedule_trigger = !care_trigger && schedule_service_.HandleCronTrigger(message, &display_message);
        ESP_LOGI(TAG, "Cron triggered: %s", display_message.c_str());
        tf_storage_.AppendLog(std::string(care_trigger ? "照护提醒: " : schedule_trigger ? "闹钟提醒: " : "定时提醒: ") + display_message);
        const char* speech_source = care_trigger ? "care" : (schedule_trigger ? "schedule" : "timer");
        if (message != kCronSelfTestMessage) {
            StartReminderAlertSequence(display_message, speech_source);
        } else {
            RequestSpeechAnnouncement(display_message, speech_source);
        }
        Application::GetInstance().Schedule([this, display_message, schedule_trigger]() {
            if (schedule_trigger) {
                Application::GetInstance().PlaySound(Lang::Sounds::OGG_POPUP);
            }
            GetDisplay()->HideCountdown();
            GetDisplay()->ShowNotification(display_message.c_str(), 10000);
            GetDisplay()->SetChatMessage("system", display_message.c_str());
        });
    });
    cron_service_.Start();
    StartReminderStartupCleanup();
    if (IsStartupDiagnosticsEnabled()) {
        RunStorageSelfTest();
        ScheduleCronSelfTest();
        LogMemoryDiagnostics();
    }
}

void ElderlyGuardianBoard::RequestSpeechAnnouncement(const std::string& text, const char* source) {
    if (text.empty()) {
        return;
    }

    cJSON* payload = cJSON_CreateObject();
    cJSON_AddStringToObject(payload, "jsonrpc", "2.0");
    cJSON_AddStringToObject(payload, "method", "notifications/speech/announce");
    cJSON* params = cJSON_AddObjectToObject(payload, "params");
    cJSON_AddStringToObject(params, "text", text.c_str());
    cJSON_AddStringToObject(params, "source", source);

    char* payload_str = cJSON_PrintUnformatted(payload);
    std::string payload_json = payload_str ? payload_str : "";
    if (payload_str != nullptr) {
        cJSON_free(payload_str);
    }
    cJSON_Delete(payload);

    if (payload_json.empty()) {
        ESP_LOGW(TAG, "Failed to build speech announcement payload");
        return;
    }

    auto& app = Application::GetInstance();
    app.Schedule([payload_json = std::move(payload_json)]() mutable {
        auto& app = Application::GetInstance();
        if (app.GetDeviceState() == kDeviceStateSpeaking) {
            app.AbortSpeaking(kAbortReasonNone);
        }
        app.SendMcpMessage(payload_json);
    });
}

void ElderlyGuardianBoard::StartReminderAlertSequence(const std::string& text, const char* source) {
    if (text.empty()) {
        return;
    }

    const uint32_t generation = reminder_sequence_generation_.fetch_add(1) + 1;
    if (reminder_alert_controller_ != nullptr) {
        reminder_alert_controller_->Stop();
    }

    struct ReminderSequenceTaskContext {
        ElderlyGuardianBoard* board;
        uint32_t generation;
        std::string text;
        std::string source;
    };

    auto* context = new ReminderSequenceTaskContext{
        .board = this,
        .generation = generation,
        .text = text,
        .source = source != nullptr ? source : "timer",
    };

    BaseType_t ok = xTaskCreate(
        [](void* arg) {
            auto* context = static_cast<ReminderSequenceTaskContext*>(arg);
            context->board->RunReminderAlertSequence(context->generation, context->text, context->source);
            delete context;
            vTaskDelete(nullptr);
        },
        "eg_alert_seq",
        6 * 1024,
        context,
        2,
        nullptr);

    if (ok != pdPASS) {
        delete context;
        ESP_LOGW(TAG, "Failed to start reminder alert sequence task");
        RequestSpeechAnnouncement(text, source);
        if (reminder_alert_controller_ != nullptr) {
            reminder_alert_controller_->StartReminderAlert(REMINDER_BUZZER_ON_MS + REMINDER_BUZZER_OFF_MS);
        }
    }
}

void ElderlyGuardianBoard::OnPriorityAlertMessage(const std::string& text,
                                                  const std::string& source) {
    if (text.empty()) {
        return;
    }

    ESP_LOGW(TAG, "Priority alert received source=%s text=%s",
             source.c_str(), text.c_str());
    StartReminderAlertSequence(text, source.empty() ? "system" : source.c_str());
    Application::GetInstance().Schedule([this, text]() {
        auto* display = GetDisplay();
        if (display != nullptr) {
            display->HideCountdown();
            display->ShowNotification(text.c_str(), 10000);
            display->SetChatMessage("system", text.c_str());
        }
    });
}

void ElderlyGuardianBoard::RunReminderAlertSequence(uint32_t generation,
                                                    const std::string& text,
                                                    const std::string& source) {
    for (int round = 0; round < REMINDER_ALERT_REPEAT_COUNT; ++round) {
        if (reminder_sequence_generation_.load() != generation) {
            return;
        }

        RequestSpeechAnnouncement(text, source.c_str());
        WaitForReminderSpeechCycle(generation);

        if (reminder_sequence_generation_.load() != generation) {
            return;
        }
        if (reminder_alert_controller_ != nullptr) {
            reminder_alert_controller_->StartReminderAlert(REMINDER_BUZZER_ON_MS + REMINDER_BUZZER_OFF_MS);
            vTaskDelay(pdMS_TO_TICKS(REMINDER_BUZZER_ON_MS + REMINDER_BUZZER_OFF_MS + 100));
        }
    }
}

bool ElderlyGuardianBoard::WaitForReminderSpeechCycle(uint32_t generation) {
    auto& app = Application::GetInstance();
    constexpr uint32_t kPollMs = 100;
    uint32_t elapsed_ms = 0;

    while (elapsed_ms < REMINDER_ALERT_SPEECH_START_TIMEOUT_MS) {
        if (reminder_sequence_generation_.load() != generation) {
            return false;
        }
        if (app.GetDeviceState() == kDeviceStateSpeaking) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(kPollMs));
        elapsed_ms += kPollMs;
    }

    if (elapsed_ms >= REMINDER_ALERT_SPEECH_START_TIMEOUT_MS) {
        ESP_LOGW(TAG, "Reminder speech did not start before timeout; continue alert sequence");
        return true;
    }

    elapsed_ms = 0;
    while (elapsed_ms < REMINDER_ALERT_SPEECH_DONE_TIMEOUT_MS) {
        if (reminder_sequence_generation_.load() != generation) {
            return false;
        }
        if (app.GetDeviceState() != kDeviceStateSpeaking) {
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(kPollMs));
        elapsed_ms += kPollMs;
    }

    ESP_LOGW(TAG, "Reminder speech did not finish before timeout; continue alert sequence");
    return true;
}

void ElderlyGuardianBoard::StartReminderStartupCleanup() {
    xTaskCreate([](void* arg) {
        auto* board = static_cast<ElderlyGuardianBoard*>(arg);
        for (int attempt = 0; attempt < 60; ++attempt) {
            const bool schedule_ready = board->schedule_service_.RunStartupCleanup();
            const bool care_ready = board->care_service_.RunStartupCleanup();
            if (schedule_ready && care_ready) {
                ESP_LOGI(TAG, "Startup reminder cleanup finished");
                vTaskDelete(nullptr);
                return;
            }
            vTaskDelay(pdMS_TO_TICKS(5000));
        }
        ESP_LOGW(TAG, "Startup reminder cleanup timed out waiting for valid clock");
        vTaskDelete(nullptr);
    }, "eg_care_cleanup", 4 * 1024, this, 1, nullptr);
}

bool ElderlyGuardianBoard::RunStorageSelfTest() {
    static constexpr const char* kProbePath = "/sdcard/config/eg_probe.txt";
    static constexpr const char* kProbeContent = "elderly-guardian tf self-test\n";

    const bool write_ok = tf_storage_.WriteFile(kProbePath, kProbeContent);
    if (!write_ok) {
        ESP_LOGE(TAG, "TF self-test failed: write %s", kProbePath);
        return false;
    }

    const std::string read_back = tf_storage_.ReadFile(kProbePath);
    if (read_back != kProbeContent) {
        ESP_LOGE(TAG, "TF self-test failed: readback mismatch from %s", kProbePath);
        return false;
    }

    if (!tf_storage_.AppendLog("TF self-test passed")) {
        ESP_LOGE(TAG, "TF self-test failed: append memory log");
        return false;
    }

    ESP_LOGI(TAG, "TF self-test passed: read/write/log OK");
    return true;
}

void ElderlyGuardianBoard::LogMemoryDiagnostics() {
    const auto log_file = [this](const char* label, const char* path) {
        const std::string content = tf_storage_.ReadFile(path);
        ESP_LOGI(TAG, "Memory file %s path=%s bytes=%u preview=%s",
                 label,
                 path,
                 static_cast<unsigned>(content.size()),
                 MakeLogPreview(content).c_str());
    };

    log_file("profile", kProfilePath);
    log_file("medication", kMedicationPath);
    log_file("behavior", kBehaviorPath);
    log_file("care_plan", kCarePlanPath);
    log_file("soul", kSoulPath);
    log_file("user", kUserPath);
    log_file("cron", kCronPath);

    const std::string prompt = memory_injector_.BuildSystemPrompt();
    ESP_LOGI(TAG, "Memory system prompt bytes=%u preview=%s",
             static_cast<unsigned>(prompt.size()),
             MakeLogPreview(prompt, 220).c_str());
}

void ElderlyGuardianBoard::ScheduleCronSelfTest() {
    const std::string existing_jobs = cron_service_.ListJobs();
    if (existing_jobs.find(kCronSelfTestMessage) != std::string::npos) {
        ESP_LOGI(TAG, "Cron self-test job already present");
        return;
    }

    const int64_t at_epoch = static_cast<int64_t>(time(nullptr)) + 20;
    const std::string id = cron_service_.AddJob("boot-self-test", "at", 0, at_epoch, kCronSelfTestMessage);
    if (id.empty()) {
        ESP_LOGW(TAG, "Failed to add cron self-test job");
        return;
    }

    ESP_LOGI(TAG, "Cron self-test job scheduled id=%s trigger_in=20s", id.c_str());
}

void ElderlyGuardianBoard::InitializeTools() {
    auto& mcp_server = McpServer::GetInstance();

    auto build_motor_response = [](const char* command,
                                   const char* status,
                                   int yaw,
                                   int pitch,
                                   bool moved,
                                   const char* response,
                                   const char* limit = "none") -> cJSON* {
        cJSON* json = cJSON_CreateObject();
        cJSON_AddStringToObject(json, "action", "RESPONSE");
        cJSON_AddStringToObject(json, "response", response);
        cJSON_AddBoolToObject(json, "ok", true);
        cJSON_AddStringToObject(json, "status", status);
        cJSON_AddStringToObject(json, "command", command);
        cJSON_AddStringToObject(json, "control_source", "main_board_mcp");
        cJSON_AddNumberToObject(json, "yaw", yaw);
        cJSON_AddNumberToObject(json, "pitch", pitch);
        cJSON_AddBoolToObject(json, "moved", moved);
        cJSON_AddStringToObject(json, "limit", limit);
        return json;
    };

    mcp_server.AddTool("self.motor.set_angle",
        "Set the main-board pan-tilt servo to an absolute angle. The main board is the only real servo actuator.",
        PropertyList({
            Property("yaw", kPropertyTypeInteger, -90, 90),
            Property("pitch", kPropertyTypeInteger, -30, 30),
        }),
        [this, build_motor_response](const PropertyList& properties) -> ReturnValue {
            const int before_yaw = motor_controller_.GetYaw();
            const int before_pitch = motor_controller_.GetPitch();
            const int requested_yaw = properties["yaw"].value<int>();
            const int requested_pitch = properties["pitch"].value<int>();
            motor_controller_.StopTracking();
            motor_controller_.SetAngle(requested_yaw, requested_pitch);
            const int yaw = motor_controller_.GetYaw();
            const int pitch = motor_controller_.GetPitch();
            const bool moved = yaw != before_yaw || pitch != before_pitch;
            const bool limited = yaw != requested_yaw || pitch != requested_pitch;
            ESP_LOGI(TAG, "Tool self.motor.set_angle yaw=%d pitch=%d actual_yaw=%d actual_pitch=%d",
                     requested_yaw, requested_pitch, yaw, pitch);
            if (limited) {
                return build_motor_response(
                    "set_angle", "limit_reached", yaw, pitch, moved,
                    "云台已移动到可达边界。", "angle");
            }
            return build_motor_response(
                "set_angle", moved ? "moved" : "unchanged", yaw, pitch, moved,
                moved ? "云台已移动。" : "云台已经在这个位置。");
        });

    mcp_server.AddTool("self.motor.move",
        "Move the main-board pan-tilt servo by a safe fixed action. Use this for voice or remote commands: left, right, up, down, center, stop.",
        PropertyList({
            Property("action", kPropertyTypeString),
            Property("yaw_step", kPropertyTypeInteger, MOTOR_YAW_STEP_DEGREES, 1, 90),
            Property("pitch_step", kPropertyTypeInteger, MOTOR_PITCH_STEP_DEGREES, 1, 30),
        }),
        [this, build_motor_response](const PropertyList& properties) -> ReturnValue {
            const std::string action = properties["action"].value<std::string>();
            const int yaw_step = properties["yaw_step"].value<int>();
            const int pitch_step = properties["pitch_step"].value<int>();
            const int before_yaw = motor_controller_.GetYaw();
            const int before_pitch = motor_controller_.GetPitch();

            motor_controller_.StopTracking();

            if (action == "stop") {
                ESP_LOGI(TAG, "Tool self.motor.move action=stop yaw=%d pitch=%d", before_yaw, before_pitch);
                return build_motor_response(
                    "stop", "stopped", before_yaw, before_pitch, false,
                    "云台已停止。");
            }

            int target_yaw = before_yaw;
            int target_pitch = before_pitch;
            const char* response = "云台已执行。";
            const char* limit = "none";

            if (action == "center") {
                target_yaw = 0;
                target_pitch = 0;
                response = "云台已回中。";
            } else if (action == "left") {
                target_yaw += yaw_step;
                response = "已左转。";
                limit = "left";
            } else if (action == "right") {
                target_yaw -= yaw_step;
                response = "已右转。";
                limit = "right";
            } else if (action == "up") {
                target_pitch += pitch_step;
                response = "已抬头。";
                limit = "up";
            } else if (action == "down") {
                target_pitch -= pitch_step;
                response = "已低头。";
                limit = "down";
            } else {
                cJSON* json = cJSON_CreateObject();
                cJSON_AddStringToObject(json, "action", "ERROR");
                cJSON_AddStringToObject(json, "response", "不支持这个云台动作。");
                cJSON_AddBoolToObject(json, "ok", false);
                cJSON_AddStringToObject(json, "status", "invalid_action");
                cJSON_AddStringToObject(json, "command", action.c_str());
                return json;
            }

            motor_controller_.SetAngle(target_yaw, target_pitch);
            const int yaw = motor_controller_.GetYaw();
            const int pitch = motor_controller_.GetPitch();
            const bool moved = yaw != before_yaw || pitch != before_pitch;
            const bool limited = yaw != target_yaw || pitch != target_pitch;
            const char* status = "moved";
            if (action == "center" && yaw == 0 && pitch == 0) {
                status = "centered";
            } else if (!moved) {
                status = limited ? "limit_reached" : "unchanged";
            } else if (limited) {
                status = "limit_reached";
            }

            ESP_LOGI(TAG,
                     "Tool self.motor.move action=%s target_yaw=%d target_pitch=%d actual_yaw=%d actual_pitch=%d",
                     action.c_str(), target_yaw, target_pitch, yaw, pitch);
            if (limited) {
                return build_motor_response(
                    action.c_str(), status, yaw, pitch, moved,
                    "云台已到边界，无法继续移动。", limit);
            }
            return build_motor_response(action.c_str(), status, yaw, pitch, moved, response);
        });

    mcp_server.AddTool("self.motor.get_angle",
        "Get the current pan-tilt angle state.",
        PropertyList(),
        [this](const PropertyList& properties) -> ReturnValue {
            (void)properties;
            cJSON* json = cJSON_CreateObject();
            cJSON_AddNumberToObject(json, "yaw", motor_controller_.GetYaw());
            cJSON_AddNumberToObject(json, "pitch", motor_controller_.GetPitch());
            return json;
        });

    mcp_server.AddTool("self.motor.start_tracking",
        "Disabled in this product stage. Automatic camera tracking is not allowed; use the camera monitor page for manual control.",
        PropertyList(),
        [this](const PropertyList& properties) -> ReturnValue {
            (void)properties;
            (void)this;
            return false;
        });

    mcp_server.AddTool("self.motor.stop_tracking",
        "Disable the tracking executor on the main board.",
        PropertyList(),
        [this](const PropertyList& properties) -> ReturnValue {
            (void)properties;
            motor_controller_.StopTracking();
            return true;
        });

    mcp_server.AddTool("self.motor.get_tracking_status",
        "Get pan-tilt state. The main board owns the servo actuator; camera and cloud are request sources only.",
        PropertyList(),
        [this](const PropertyList& properties) -> ReturnValue {
            (void)properties;
            const VisionBridgeSnapshot snapshot = GetVisionBridgeSnapshot();
            cJSON* json = cJSON_CreateObject();
            cJSON_AddStringToObject(json, "control_source", "main_board_mcp");
            cJSON_AddBoolToObject(json, "enabled", motor_controller_.IsTracking());
            cJSON_AddNumberToObject(json, "yaw", motor_controller_.GetYaw());
            cJSON_AddNumberToObject(json, "pitch", motor_controller_.GetPitch());
            cJSON_AddNumberToObject(json, "camera_target_status", snapshot.tracking.target_status);
            cJSON_AddNumberToObject(json, "camera_yaw_step", snapshot.tracking.yaw_step);
            cJSON_AddNumberToObject(json, "camera_pitch_step", snapshot.tracking.pitch_step);
            cJSON_AddNumberToObject(json, "camera_sequence", snapshot.tracking.sequence);
            return json;
        });

    mcp_server.AddTool("self.vision.get_status",
        "Get the latest visual status cached on the main board from the external camera bridge. This is the state that future tracking and servo logic should consume.",
        PropertyList(),
        [this](const PropertyList& properties) -> ReturnValue {
            (void)properties;
            const VisionBridgeSnapshot snapshot = GetVisionBridgeSnapshot();
            const bool face_detected = snapshot.face.width > 0 && snapshot.face.height > 0;
            const bool person_detected =
                face_detected || snapshot.presence.status == kVisionPresencePerson;

            cJSON* json = cJSON_CreateObject();
            cJSON_AddBoolToObject(json, "online", snapshot.online);
            cJSON_AddNumberToObject(json, "updated_at_ms", snapshot.updated_at_ms);
            cJSON_AddBoolToObject(json, "person_detected", person_detected);
            cJSON_AddNumberToObject(json, "person_status", snapshot.presence.status);
            cJSON_AddNumberToObject(json, "person_confidence", snapshot.presence.confidence);
            cJSON_AddNumberToObject(json, "person_aux", snapshot.presence.aux);
            cJSON_AddBoolToObject(json, "face_detected", face_detected);
            cJSON_AddNumberToObject(json, "face_center_x", snapshot.face.center_x);
            cJSON_AddNumberToObject(json, "face_center_y", snapshot.face.center_y);
            cJSON_AddNumberToObject(json, "face_width", snapshot.face.width);
            cJSON_AddNumberToObject(json, "face_height", snapshot.face.height);
            cJSON_AddNumberToObject(json, "identity_status", snapshot.identity.status);
            cJSON_AddNumberToObject(json, "identity_slot_id", snapshot.identity.slot_id);
            cJSON_AddNumberToObject(json, "identity_confidence", snapshot.identity.confidence);
            cJSON_AddNumberToObject(json, "identity_aux", snapshot.identity.aux);
            cJSON_AddBoolToObject(json, "enrollment_active", snapshot.enrollment.active != 0);
            cJSON_AddNumberToObject(json, "enrollment_slot_id", snapshot.enrollment.slot_id);
            cJSON_AddNumberToObject(json, "enrollment_captured_samples", snapshot.enrollment.captured_samples);
            cJSON_AddNumberToObject(json, "enrollment_target_samples", snapshot.enrollment.target_samples);
            cJSON_AddNumberToObject(json, "tracking_target_status", snapshot.tracking.target_status);
            cJSON_AddNumberToObject(json, "tracking_yaw_step", snapshot.tracking.yaw_step);
            cJSON_AddNumberToObject(json, "tracking_pitch_step", snapshot.tracking.pitch_step);
            cJSON_AddNumberToObject(json, "tracking_sequence", snapshot.tracking.sequence);
            return json;
        });

    mcp_server.AddTool("self.memory.get_system_prompt",
        "Read the current local care prompt assembled from TF card memory.",
        PropertyList(),
        [this](const PropertyList& properties) -> ReturnValue {
            (void)properties;
            return memory_injector_.BuildSystemPrompt();
        });

    mcp_server.AddTool("self.memory.append_log",
        "Append a local memory log entry to TF card.",
        PropertyList({
            Property("content", kPropertyTypeString),
        }),
        [this](const PropertyList& properties) -> ReturnValue {
            return tf_storage_.AppendLog(properties["content"].value<std::string>());
        });

    mcp_server.AddTool("self.profile.get",
        "Read the current elderly profile archive stored on TF card as JSON.",
        PropertyList(),
        [this](const PropertyList& properties) -> ReturnValue {
            (void)properties;
            const std::string profile_json = tf_storage_.ReadProfile();
            if (profile_json.empty()) {
                throw std::runtime_error("Failed to read profile");
            }
            return profile_json;
        });

    mcp_server.AddTool("self.profile.upsert",
        "Create or update the elderly profile archive stored on TF card. profile_json performs a structured object merge, including identity fields such as is_elder, role, relation, face_label, face_enrolled, and known_people. append_json appends unique string items into array fields such as allergies or current_medications. remove_json removes string items from array fields.",
        PropertyList({
            Property("profile_json", kPropertyTypeString, std::string("{}")),
            Property("append_json", kPropertyTypeString, std::string("{}")),
            Property("remove_json", kPropertyTypeString, std::string("{}")),
        }),
        [this](const PropertyList& properties) -> ReturnValue {
            const bool ok = tf_storage_.MergeProfile(
                properties["profile_json"].value<std::string>(),
                properties["append_json"].value<std::string>(),
                properties["remove_json"].value<std::string>());
            if (!ok) {
                throw std::runtime_error("Failed to upsert profile");
            }

            const std::string profile_json = tf_storage_.ReadProfile();
            if (profile_json.empty()) {
                throw std::runtime_error("Failed to read updated profile");
            }
            ESP_LOGI(TAG, "Tool self.profile.upsert ok");
            return profile_json;
        });

    mcp_server.AddTool("self.cron.add_reminder",
        "Add a local one-shot reminder that will trigger after a delay in seconds.",
        PropertyList({
            Property("message", kPropertyTypeString),
            Property("spoken_message", kPropertyTypeString, std::string("")),
            Property("delay_s", kPropertyTypeInteger, 60, 1, 86400),
        }),
        [this](const PropertyList& properties) -> ReturnValue {
            const int delay_s = properties["delay_s"].value<int>();
            const int64_t at_epoch = static_cast<int64_t>(time(nullptr)) + delay_s;
            std::string reminder_message = properties["spoken_message"].value<std::string>();
            if (reminder_message.empty()) {
                reminder_message = properties["message"].value<std::string>();
            }
            const std::string id = cron_service_.AddJob(
                "reminder", "at", 0, at_epoch, reminder_message);
            if (id.empty()) {
                throw std::runtime_error("Failed to add reminder");
            }
            return id;
        });

    mcp_server.AddTool("self.cron.list_jobs",
        "List current local cron jobs stored on TF card.",
        PropertyList(),
        [this](const PropertyList& properties) -> ReturnValue {
            (void)properties;
            return cron_service_.ListJobs();
        });

    mcp_server.AddTool("self.timer.start_countdown",
        "Start or update a local countdown for event reminders. Use this for requests like '20分钟后提醒我关火'. delay_s is the countdown length in seconds. message is the exact event reminder text that will be shown when time is up.",
        PropertyList({
            Property("item_id", kPropertyTypeString, std::string("")),
            Property("title", kPropertyTypeString, std::string("倒计时")),
            Property("message", kPropertyTypeString),
            Property("spoken_message", kPropertyTypeString, std::string("")),
            Property("delay_s", kPropertyTypeInteger, 60, 1, 86400),
            Property("created_by", kPropertyTypeString, std::string("local")),
        }),
        [this](const PropertyList& properties) -> ReturnValue {
            const std::string title = properties["title"].value<std::string>();
            const std::string message = properties["message"].value<std::string>();
            const int delay_s = properties["delay_s"].value<int>();
            const std::string item_id = schedule_service_.StartCountdown(
                properties["item_id"].value<std::string>(),
                title,
                message,
                properties["spoken_message"].value<std::string>(),
                delay_s,
                properties["created_by"].value<std::string>());
            if (item_id.empty()) {
                throw std::runtime_error("Failed to start countdown");
            }
            Application::GetInstance().Schedule([this, title, message, delay_s]() {
                GetDisplay()->ShowCountdown(title.c_str(), message.c_str(), delay_s);
            });
            ESP_LOGI(TAG, "Tool self.timer.start_countdown ok item_id=%s", item_id.c_str());
            return item_id;
        });

    mcp_server.AddTool("self.alarm.upsert",
        "Create or update a local alarm for a specific event. Use repeat_rule=daily with time_hhmm for requests like '每天早上8点提醒我吃药'. Use repeat_rule=weekly with weekday(0=周一,6=周日) and time_hhmm for requests like '每周一早上8点提醒我复诊'. Use repeat_rule=once with at_epoch for requests like '明天早上8点提醒我开会'. message must contain the exact reminder event text.",
        PropertyList({
            Property("item_id", kPropertyTypeString, std::string("")),
            Property("title", kPropertyTypeString, std::string("闹钟")),
            Property("message", kPropertyTypeString),
            Property("spoken_message", kPropertyTypeString, std::string("")),
            Property("time_hhmm", kPropertyTypeString, std::string("")),
            Property("repeat_rule", kPropertyTypeString, std::string("daily")),
            Property("at_epoch", kPropertyTypeInteger, 0),
            Property("weekday", kPropertyTypeInteger, -1, -1, 6),
            Property("created_by", kPropertyTypeString, std::string("local")),
        }),
        [this](const PropertyList& properties) -> ReturnValue {
            const std::string item_id = schedule_service_.UpsertAlarm(
                properties["item_id"].value<std::string>(),
                properties["title"].value<std::string>(),
                properties["message"].value<std::string>(),
                properties["spoken_message"].value<std::string>(),
                properties["time_hhmm"].value<std::string>(),
                properties["repeat_rule"].value<std::string>(),
                properties["at_epoch"].value<int>(),
                properties["weekday"].value<int>(),
                properties["created_by"].value<std::string>());
            if (item_id.empty()) {
                ESP_LOGW(TAG,
                         "Tool self.alarm.upsert failed title=%s message=%s repeat=%s time_hhmm=%s at_epoch=%ld now=%ld",
                         properties["title"].value<std::string>().c_str(),
                         properties["message"].value<std::string>().c_str(),
                         properties["repeat_rule"].value<std::string>().c_str(),
                         properties["time_hhmm"].value<std::string>().c_str(),
                         static_cast<long>(properties["at_epoch"].value<int>()),
                         static_cast<long>(time(nullptr)));
                throw std::runtime_error("Failed to upsert alarm");
            }
            ESP_LOGI(TAG, "Tool self.alarm.upsert ok item_id=%s", item_id.c_str());
            return item_id;
        });

    mcp_server.AddTool("self.schedule.list_items",
        "List active local countdown and alarm items currently stored on the device.",
        PropertyList(),
        [this](const PropertyList& properties) -> ReturnValue {
            (void)properties;
            return schedule_service_.ListItems();
        });

    mcp_server.AddTool("self.schedule.remove_item",
        "Remove a local countdown or alarm item by item_id.",
        PropertyList({
            Property("item_id", kPropertyTypeString),
        }),
        [this](const PropertyList& properties) -> ReturnValue {
            const bool ok = schedule_service_.RemoveItem(properties["item_id"].value<std::string>());
            ESP_LOGI(TAG, "Tool self.schedule.remove_item item_id=%s ok=%s",
                     properties["item_id"].value<std::string>().c_str(),
                     ok ? "true" : "false");
            return ok;
        });

    mcp_server.AddTool("self.reminder.list_all",
        "List all current local reminders on the device, including schedule items, care reminders, medication reminders, alarms and countdowns.",
        PropertyList(),
        [this](const PropertyList& properties) -> ReturnValue {
            (void)properties;
            return std::string("{\"schedule\":") + schedule_service_.ListItems() +
                   ",\"care\":" + care_service_.ListItems() + "}";
        });

    mcp_server.AddTool("self.care.upsert_medication",
        "Create or update a medication reminder item stored on TF card and scheduled locally. Use repeat_rule=daily for daily medication plans, repeat_rule=weekly with weekday(0=周一,6=周日) for weekly medication plans, or repeat_rule=once with at_epoch for one-shot reminders.",
        PropertyList({
            Property("item_id", kPropertyTypeString, std::string("")),
            Property("title", kPropertyTypeString, std::string("用药提醒")),
            Property("medicine_name", kPropertyTypeString),
            Property("dosage", kPropertyTypeString, std::string("")),
            Property("time_hhmm", kPropertyTypeString),
            Property("repeat_rule", kPropertyTypeString, std::string("daily")),
            Property("at_epoch", kPropertyTypeInteger, 0),
            Property("weekday", kPropertyTypeInteger, -1, -1, 6),
            Property("notes", kPropertyTypeString, std::string("")),
            Property("spoken_message", kPropertyTypeString, std::string("")),
            Property("created_by", kPropertyTypeString, std::string("caregiver")),
        }),
        [this](const PropertyList& properties) -> ReturnValue {
            ESP_LOGI(TAG, "Tool self.care.upsert_medication start repeat=%s time=%s at_epoch=%d now=%ld",
                     properties["repeat_rule"].value<std::string>().c_str(),
                     properties["time_hhmm"].value<std::string>().c_str(),
                     properties["at_epoch"].value<int>(),
                     static_cast<long>(time(nullptr)));
            const std::string item_id = care_service_.UpsertMedication(
                properties["item_id"].value<std::string>(),
                properties["title"].value<std::string>(),
                properties["medicine_name"].value<std::string>(),
                properties["dosage"].value<std::string>(),
                properties["time_hhmm"].value<std::string>(),
                properties["repeat_rule"].value<std::string>(),
                properties["at_epoch"].value<int>(),
                properties["weekday"].value<int>(),
                properties["notes"].value<std::string>(),
                properties["spoken_message"].value<std::string>(),
                properties["created_by"].value<std::string>());
            if (item_id.empty()) {
                throw std::runtime_error("Failed to upsert medication reminder");
            }
            ESP_LOGI(TAG, "Tool self.care.upsert_medication ok item_id=%s", item_id.c_str());
            return item_id;
        });

    mcp_server.AddTool("self.care.upsert_reminder",
        "Create or update a general care reminder item stored on TF card and scheduled locally. Use repeat_rule=daily for daily reminders, repeat_rule=weekly with weekday(0=周一,6=周日) for weekly reminders, or repeat_rule=once with at_epoch for one-shot reminders.",
        PropertyList({
            Property("item_id", kPropertyTypeString, std::string("")),
            Property("title", kPropertyTypeString),
            Property("message", kPropertyTypeString),
            Property("spoken_message", kPropertyTypeString, std::string("")),
            Property("time_hhmm", kPropertyTypeString, std::string("")),
            Property("repeat_rule", kPropertyTypeString, std::string("daily")),
            Property("at_epoch", kPropertyTypeInteger, 0),
            Property("weekday", kPropertyTypeInteger, -1, -1, 6),
            Property("notes", kPropertyTypeString, std::string("")),
            Property("created_by", kPropertyTypeString, std::string("caregiver")),
        }),
        [this](const PropertyList& properties) -> ReturnValue {
            ESP_LOGI(TAG, "Tool self.care.upsert_reminder start repeat=%s time=%s at_epoch=%d now=%ld",
                     properties["repeat_rule"].value<std::string>().c_str(),
                     properties["time_hhmm"].value<std::string>().c_str(),
                     properties["at_epoch"].value<int>(),
                     static_cast<long>(time(nullptr)));
            const std::string item_id = care_service_.UpsertReminder(
                properties["item_id"].value<std::string>(),
                properties["title"].value<std::string>(),
                properties["message"].value<std::string>(),
                properties["time_hhmm"].value<std::string>(),
                properties["repeat_rule"].value<std::string>(),
                properties["at_epoch"].value<int>(),
                properties["weekday"].value<int>(),
                properties["notes"].value<std::string>(),
                properties["spoken_message"].value<std::string>(),
                properties["created_by"].value<std::string>());
            if (item_id.empty()) {
                throw std::runtime_error("Failed to upsert care reminder");
            }
            ESP_LOGI(TAG, "Tool self.care.upsert_reminder ok item_id=%s", item_id.c_str());
            return item_id;
        });

    mcp_server.AddTool("self.care.list_items",
        "List current structured care items stored on TF card.",
        PropertyList(),
        [this](const PropertyList& properties) -> ReturnValue {
            (void)properties;
            return care_service_.ListItems();
        });

    mcp_server.AddTool("self.care.remove_item",
        "Remove a structured care item and its local schedules.",
        PropertyList({
            Property("item_id", kPropertyTypeString),
        }),
        [this](const PropertyList& properties) -> ReturnValue {
            const bool ok = care_service_.RemoveItem(properties["item_id"].value<std::string>());
            ESP_LOGI(TAG, "Tool self.care.remove_item item_id=%s ok=%s",
                     properties["item_id"].value<std::string>().c_str(),
                     ok ? "true" : "false");
            return ok;
        });

    mcp_server.AddTool("self.care.ack_item",
        "Acknowledge a care item after reminder playback or manual confirmation.",
        PropertyList({
            Property("item_id", kPropertyTypeString),
            Property("status", kPropertyTypeString, std::string("acknowledged")),
            Property("note", kPropertyTypeString, std::string("")),
        }),
        [this](const PropertyList& properties) -> ReturnValue {
            const bool ok = care_service_.AckItem(
                properties["item_id"].value<std::string>(),
                properties["status"].value<std::string>(),
                properties["note"].value<std::string>());
            ESP_LOGI(TAG, "Tool self.care.ack_item item_id=%s status=%s ok=%s",
                     properties["item_id"].value<std::string>().c_str(),
                     properties["status"].value<std::string>().c_str(),
                     ok ? "true" : "false");
            return ok;
        });
}

void ElderlyGuardianBoard::InitializeVisionBridge() {
    if (!vision_bridge_.Start(&ElderlyGuardianBoard::OnVisionBridgeUpdate, this)) {
        ESP_LOGW(TAG, "Vision bridge service unavailable");
    }
}

void ElderlyGuardianBoard::OnVisionBridgeUpdate(void* context, const VisionBridgeUpdate& update) {
    auto* board = static_cast<ElderlyGuardianBoard*>(context);
    if (board != nullptr) {
        board->HandleVisionBridgeUpdate(update);
    }
}

void ElderlyGuardianBoard::HandleVisionBridgeUpdate(const VisionBridgeUpdate& update) {
    if (update.went_offline) {
        tracking_sequence_initialized_ = false;
    }
    if (update.ui_refresh_needed) {
        MaybeUpdateVisionFaceStatus(update.snapshot);
        MaybeRefreshSettingsVisionPage();
    }
    // Keep the enrollment UI projected while capture is active. A completed
    // TTS segment otherwise returns the normal device state to standby and can
    // hide a still-running enrollment session.
    if (update.enrollment_ui_changed || update.snapshot.enrollment.active != 0) {
        MaybeShowVisionEnrollmentProgress(update.snapshot);
    }
    MaybeApplyTrackingCommand(update.snapshot.tracking);
}

void ElderlyGuardianBoard::MaybeApplyTrackingCommand(const VisionTrackingFrame& tracking) {
    const bool is_manual_delta = tracking.target_status == kVisionTrackingManualControl;
    const bool is_manual_center = tracking.target_status == kVisionTrackingManualCenter;
    const bool is_manual_stop = tracking.target_status == kVisionTrackingManualStop;
    if (!is_manual_delta && !is_manual_center && !is_manual_stop) {
        return;
    }

    if (!tracking_sequence_initialized_) {
        last_applied_tracking_sequence_ = tracking.sequence;
        tracking_sequence_initialized_ = true;
        ESP_LOGI(TAG,
                 "Vision tracking sequence baseline established seq=%u yaw_step=%d pitch_step=%d",
                 tracking.sequence,
                 tracking.yaw_step,
                 tracking.pitch_step);
        return;
    }

    if (tracking.sequence == last_applied_tracking_sequence_) {
        return;
    }
    last_applied_tracking_sequence_ = tracking.sequence;

    MotorCommandResult result{};
    if (is_manual_center) {
        result = ApplyMotorMoveAction(
            motor_controller_, "center", MOTOR_YAW_STEP_DEGREES, MOTOR_PITCH_STEP_DEGREES);
    } else if (is_manual_stop) {
        result = ApplyMotorMoveAction(
            motor_controller_, "stop", MOTOR_YAW_STEP_DEGREES, MOTOR_PITCH_STEP_DEGREES);
    } else {
        if (tracking.yaw_step == 0 && tracking.pitch_step == 0) {
            return;
        }
        std::string limit = "none";
        if (tracking.yaw_step > 0) {
            limit = "left";
        } else if (tracking.yaw_step < 0) {
            limit = "right";
        } else if (tracking.pitch_step > 0) {
            limit = "up";
        } else if (tracking.pitch_step < 0) {
            limit = "down";
        }
        result = ApplyMotorDelta(
            motor_controller_,
            "remote_monitor",
            tracking.yaw_step,
            tracking.pitch_step,
            "云台已移动。",
            limit);
    }

    ESP_LOGI(TAG,
             "Vision bridge motor request target=%u seq=%u status=%s yaw=%d pitch=%d moved=%s",
             tracking.target_status,
             tracking.sequence,
             result.status.c_str(),
             result.yaw,
             result.pitch,
             result.moved ? "true" : "false");
}

AudioCodec* ElderlyGuardianBoard::GetAudioCodec() {
    static Es8388AudioCodec audio_codec(
        i2c_bus_,
        I2C_NUM_0,
        AUDIO_INPUT_SAMPLE_RATE,
        AUDIO_OUTPUT_SAMPLE_RATE,
        AUDIO_I2S_GPIO_MCLK,
        AUDIO_I2S_GPIO_BCLK,
        AUDIO_I2S_GPIO_WS,
        AUDIO_I2S_GPIO_DOUT,
        AUDIO_I2S_GPIO_DIN,
        GPIO_NUM_NC,
        AUDIO_CODEC_ES8388_ADDR);
    static bool configured = false;
    if (!configured) {
        audio_codec.SetInputGain(30.0f);
        configured = true;
    }
    return &audio_codec;
}

Display* ElderlyGuardianBoard::GetDisplay() {
    return display_setup_.GetDisplay();
}

Camera* ElderlyGuardianBoard::GetCamera() {
    return camera_driver_.GetCamera();
}

Led* ElderlyGuardianBoard::GetLed() {
    static SingleLed led(BUILTIN_LED_GPIO);
    return &led;
}

BoardRuntimeConfig ElderlyGuardianBoard::GetRuntimeConfig() const {
    BoardRuntimeConfig config;
    config.keep_audio_channel_ready_in_standby = true;
    config.auto_start_listening_in_standby = false;
    config.enable_wake_word_detection_in_listening = false;
    config.follow_up_listening_timeout_ms = 7000;
    return config;
}

std::string ElderlyGuardianBoard::GetSystemPrompt() {
    return memory_injector_.BuildSystemPrompt();
}

DECLARE_BOARD(ElderlyGuardianBoard);
