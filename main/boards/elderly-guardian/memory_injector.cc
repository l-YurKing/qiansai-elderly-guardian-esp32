#include "memory_injector.h"

#include <cJSON.h>

#include <cctype>
#include <sstream>

namespace {

constexpr const char* kProfilePath = "/sdcard/profile.json";
constexpr const char* kMedicationPath = "/sdcard/medication.json";
constexpr const char* kBehaviorPath = "/sdcard/behavior.json";
constexpr const char* kCarePlanPath = "/sdcard/care_plan.json";
constexpr const char* kSoulPath = "/sdcard/config/SOUL.md";
constexpr const char* kUserPath = "/sdcard/config/USER.md";

std::string Trim(const std::string& value) {
    size_t start = 0;
    while (start < value.size() && std::isspace(static_cast<unsigned char>(value[start]))) {
        ++start;
    }
    size_t end = value.size();
    while (end > start && std::isspace(static_cast<unsigned char>(value[end - 1]))) {
        --end;
    }
    return value.substr(start, end - start);
}

std::string JoinStringArray(cJSON* array) {
    if (!cJSON_IsArray(array) || cJSON_GetArraySize(array) == 0) {
        return "无";
    }

    std::string result;
    cJSON* item = nullptr;
    cJSON_ArrayForEach(item, array) {
        if (!cJSON_IsString(item) || item->valuestring == nullptr || item->valuestring[0] == '\0') {
            continue;
        }
        if (!result.empty()) {
            result += "、";
        }
        result += item->valuestring;
    }
    return result.empty() ? "无" : result;
}

std::string JsonValueToString(cJSON* item) {
    if (item == nullptr) {
        return "无";
    }
    if (cJSON_IsString(item) && item->valuestring != nullptr) {
        return item->valuestring;
    }
    if (cJSON_IsNumber(item)) {
        if (item->valuedouble == item->valueint) {
            return std::to_string(item->valueint);
        }
        return std::to_string(item->valuedouble);
    }
    if (cJSON_IsBool(item)) {
        return cJSON_IsTrue(item) ? "true" : "false";
    }
    char* compact = cJSON_PrintUnformatted(item);
    std::string result = compact != nullptr ? compact : "无";
    cJSON_free(compact);
    return result;
}

bool HasMeaningfulJsonValue(cJSON* item) {
    if (item == nullptr || cJSON_IsNull(item)) {
        return false;
    }
    if (cJSON_IsString(item)) {
        return item->valuestring != nullptr && item->valuestring[0] != '\0';
    }
    if (cJSON_IsNumber(item)) {
        return item->valuedouble != 0;
    }
    if (cJSON_IsBool(item)) {
        return cJSON_IsTrue(item);
    }
    if (cJSON_IsArray(item)) {
        return cJSON_GetArraySize(item) > 0;
    }
    if (cJSON_IsObject(item)) {
        cJSON* child = nullptr;
        cJSON_ArrayForEach(child, item) {
            if (HasMeaningfulJsonValue(child)) {
                return true;
            }
        }
        return false;
    }
    return true;
}

std::string FormatTopLevelJson(const std::string& title, const std::string& content) {
    const std::string trimmed = Trim(content);
    if (trimmed.empty()) {
        return {};
    }

    cJSON* root = cJSON_Parse(content.c_str());
    if (root == nullptr) {
        return "## " + title + "\n" + Trim(content);
    }
    if (!HasMeaningfulJsonValue(root)) {
        cJSON_Delete(root);
        return {};
    }

    std::ostringstream out;
    out << "## " << title << "\n";

    if (cJSON_IsObject(root)) {
        cJSON* item = nullptr;
        cJSON_ArrayForEach(item, root) {
            if (item->string == nullptr) {
                continue;
            }
            out << "- " << item->string << "：" << JsonValueToString(item) << "\n";
        }
    } else if (cJSON_IsArray(root)) {
        const int size = cJSON_GetArraySize(root);
        for (int i = 0; i < size; ++i) {
            out << "- " << JsonValueToString(cJSON_GetArrayItem(root, i)) << "\n";
        }
    } else {
        out << "- " << JsonValueToString(root) << "\n";
    }

    cJSON_Delete(root);
    return Trim(out.str());
}

std::string FormatMedicationPlans(const std::string& content) {
    cJSON* root = cJSON_Parse(content.c_str());
    if (root == nullptr) {
        return {};
    }
    cJSON* plans = cJSON_GetObjectItemCaseSensitive(root, "plans");
    if (!cJSON_IsArray(plans) || cJSON_GetArraySize(plans) == 0) {
        cJSON_Delete(root);
        return {};
    }

    std::ostringstream out;
    out << "## 用药计划\n";
    cJSON* plan = nullptr;
    cJSON_ArrayForEach(plan, plans) {
        cJSON* title = cJSON_GetObjectItemCaseSensitive(plan, "title");
        cJSON* medicine_name = cJSON_GetObjectItemCaseSensitive(plan, "medicine_name");
        cJSON* dosage = cJSON_GetObjectItemCaseSensitive(plan, "dosage");
        cJSON* time_hhmm = cJSON_GetObjectItemCaseSensitive(plan, "time_hhmm");
        cJSON* notes = cJSON_GetObjectItemCaseSensitive(plan, "notes");

        out << "- " << JsonValueToString(title);
        const std::string medicine = JsonValueToString(medicine_name);
        if (!medicine.empty() && medicine != "无") {
            out << "：" << medicine;
        }
        const std::string dosage_text = JsonValueToString(dosage);
        if (!dosage_text.empty() && dosage_text != "无") {
            out << " " << dosage_text;
        }
        const std::string time_text = JsonValueToString(time_hhmm);
        if (!time_text.empty() && time_text != "无") {
            out << "，" << time_text;
        }
        const std::string notes_text = JsonValueToString(notes);
        if (!notes_text.empty() && notes_text != "无") {
            out << "，" << notes_text;
        }
        out << "\n";
    }

    cJSON_Delete(root);
    return Trim(out.str());
}

std::string FormatCarePlan(const std::string& content) {
    cJSON* root = cJSON_Parse(content.c_str());
    if (root == nullptr) {
        return {};
    }
    cJSON* items = cJSON_GetObjectItemCaseSensitive(root, "items");
    if (!cJSON_IsArray(items) || cJSON_GetArraySize(items) == 0) {
        cJSON_Delete(root);
        return {};
    }

    std::ostringstream out;
    out << "## 照护安排\n";
    cJSON* item = nullptr;
    cJSON_ArrayForEach(item, items) {
        cJSON* type = cJSON_GetObjectItemCaseSensitive(item, "type");
        const std::string type_text = JsonValueToString(type);
        if (type_text == "medication") {
            continue;
        }
        cJSON* title = cJSON_GetObjectItemCaseSensitive(item, "title");
        cJSON* message = cJSON_GetObjectItemCaseSensitive(item, "message");
        cJSON* time_hhmm = cJSON_GetObjectItemCaseSensitive(item, "time_hhmm");
        cJSON* repeat_rule = cJSON_GetObjectItemCaseSensitive(item, "repeat_rule");
        cJSON* enabled = cJSON_GetObjectItemCaseSensitive(item, "enabled");
        if (cJSON_IsBool(enabled) && !cJSON_IsTrue(enabled)) {
            continue;
        }

        out << "- [" << type_text << "] ";
        out << JsonValueToString(title);
        const std::string message_text = JsonValueToString(message);
        if (!message_text.empty() && message_text != "无") {
            out << "：" << message_text;
        }
        const std::string time_text = JsonValueToString(time_hhmm);
        if (!time_text.empty() && time_text != "无") {
            out << "，" << time_text;
        }
        const std::string repeat_text = JsonValueToString(repeat_rule);
        if (!repeat_text.empty() && repeat_text != "无") {
            out << "，" << repeat_text;
        }
        out << "\n";
    }

    cJSON_Delete(root);
    return Trim(out.str());
}

}  // namespace

void MemoryInjector::Initialize(TfStorage* storage) {
    storage_ = storage;
}

std::string MemoryInjector::BuildMemoryPrompt() {
    if (storage_ == nullptr) {
        return "## 记忆状态\n- 存储服务未初始化。";
    }
    if (!storage_->IsMounted()) {
        return "## 记忆状态\n- 本地记忆尚未就绪。";
    }

    std::ostringstream out;

    const std::string profile_json = storage_->ReadProfile();
    cJSON* profile = cJSON_Parse(profile_json.c_str());
    out << "## 老人画像\n";
    if (profile != nullptr && cJSON_IsObject(profile)) {
        cJSON* name = cJSON_GetObjectItemCaseSensitive(profile, "name");
        cJSON* age = cJSON_GetObjectItemCaseSensitive(profile, "age");
        cJSON* gender = cJSON_GetObjectItemCaseSensitive(profile, "gender");
        cJSON* chronic = cJSON_GetObjectItemCaseSensitive(profile, "chronic_diseases");
        cJSON* allergies = cJSON_GetObjectItemCaseSensitive(profile, "allergies");
        cJSON* diagnosis_summary = cJSON_GetObjectItemCaseSensitive(profile, "diagnosis_summary");
        cJSON* medical_history = cJSON_GetObjectItemCaseSensitive(profile, "medical_history");
        cJSON* current_conditions = cJSON_GetObjectItemCaseSensitive(profile, "current_conditions");
        cJSON* current_medications = cJSON_GetObjectItemCaseSensitive(profile, "current_medications");
        cJSON* communication_preferences = cJSON_GetObjectItemCaseSensitive(profile, "communication_preferences");
        cJSON* preferred = cJSON_GetObjectItemCaseSensitive(profile, "preferred_topics");
        cJSON* care_needs = cJSON_GetObjectItemCaseSensitive(profile, "care_needs");
        cJSON* notes = cJSON_GetObjectItemCaseSensitive(profile, "notes");
        cJSON* contacts = cJSON_GetObjectItemCaseSensitive(profile, "emergency_contacts");

        out << "- 姓名：" << JsonValueToString(name) << "\n";
        if (cJSON_IsNumber(age) && age->valueint > 0) {
            out << "- 年龄：" << age->valueint << "岁\n";
        } else {
            out << "- 年龄：未知\n";
        }
        if (HasMeaningfulJsonValue(gender)) {
            out << "- 性别：" << JsonValueToString(gender) << "\n";
        }
        out << "- 慢性病：" << JoinStringArray(chronic) << "\n";
        out << "- 过敏：" << JoinStringArray(allergies) << "\n";
        if (HasMeaningfulJsonValue(diagnosis_summary)) {
            out << "- 诊断摘要：" << JsonValueToString(diagnosis_summary) << "\n";
        }
        if (HasMeaningfulJsonValue(medical_history)) {
            out << "- 既往史：" << JoinStringArray(medical_history) << "\n";
        }
        if (HasMeaningfulJsonValue(current_conditions)) {
            out << "- 当前状况：" << JoinStringArray(current_conditions) << "\n";
        }
        if (HasMeaningfulJsonValue(current_medications)) {
            out << "- 当前用药：" << JoinStringArray(current_medications) << "\n";
        }
        if (HasMeaningfulJsonValue(communication_preferences)) {
            out << "- 沟通偏好：" << JoinStringArray(communication_preferences) << "\n";
        }
        out << "- 喜欢聊：" << JoinStringArray(preferred) << "\n";
        if (HasMeaningfulJsonValue(care_needs)) {
            out << "- 照护要点：" << JoinStringArray(care_needs) << "\n";
        }
        if (HasMeaningfulJsonValue(notes)) {
            out << "- 备注：" << JoinStringArray(notes) << "\n";
        }
        if (cJSON_IsArray(contacts) && cJSON_GetArraySize(contacts) > 0) {
            out << "- 紧急联系人：" << JsonValueToString(contacts) << "\n";
        }
    } else {
        out << "- 暂无画像信息\n";
    }
    cJSON_Delete(profile);

    const std::string medication = FormatMedicationPlans(storage_->ReadFile(kMedicationPath));
    if (!medication.empty()) {
        out << "\n\n" << medication;
    }

    const std::string care_plan = FormatCarePlan(storage_->ReadFile(kCarePlanPath));
    if (!care_plan.empty()) {
        out << "\n\n" << care_plan;
    }

    const std::string behavior = FormatTopLevelJson("行为模式", storage_->ReadFile(kBehaviorPath));
    if (!behavior.empty()) {
        out << "\n\n" << behavior;
    }

    const std::string recent_log = Trim(storage_->ReadLog(3));
    if (!recent_log.empty()) {
        out << "\n\n## 近期记忆\n" << recent_log;
    }

    return Trim(out.str());
}

std::string MemoryInjector::BuildSystemPrompt() {
    std::ostringstream out;
    out << "# 智能陪护管家系统提示词\n\n";
    out << "你是一名面向独居老人的语音陪护助手。回答时优先关注安全、健康、情绪安抚和生活提醒；表达要温和、明确、避免制造恐慌。\n";

    if (storage_ == nullptr || (!storage_->IsMounted() && !storage_->Mount())) {
        out << "\n\n## 记忆状态\n- TF卡未挂载，当前无法读取长期记忆。\n";
        return Trim(out.str());
    }

    const std::string soul = Trim(storage_->ReadFile(kSoulPath));
    if (!soul.empty()) {
        out << "\n\n## 人格设定\n" << soul;
    }

    const std::string user = Trim(storage_->ReadFile(kUserPath));
    if (!user.empty()) {
        out << "\n\n## 用户偏好\n" << user;
    }

    const std::string memory_prompt = BuildMemoryPrompt();
    if (!memory_prompt.empty()) {
        out << "\n\n" << memory_prompt;
    }

    return Trim(out.str());
}
