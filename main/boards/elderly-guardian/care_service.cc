#include "care_service.h"

#include <cJSON.h>
#include <esp_log.h>
#include <esp_random.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <cstdio>
#include <ctime>
#include <sstream>

namespace {

constexpr const char* kTag = "CareService";
constexpr const char* kCarePlanPath = "/sdcard/care_plan.json";
constexpr const char* kMedicationPath = "/sdcard/medication.json";
constexpr const char* kCronPayloadPrefix = "CARE::";
constexpr int64_t kClockReadyThreshold = 1000000000;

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

std::string GenerateId() {
    char buffer[9] = {};
    snprintf(buffer, sizeof(buffer), "%08x", static_cast<unsigned>(esp_random()));
    return buffer;
}

std::string JsonString(cJSON* item) {
    if (!cJSON_IsString(item) || item->valuestring == nullptr) {
        return {};
    }
    return item->valuestring;
}

bool JsonBool(cJSON* item, bool default_value) {
    if (!cJSON_IsBool(item)) {
        return default_value;
    }
    return cJSON_IsTrue(item);
}

int64_t JsonInt64(cJSON* item, int64_t default_value) {
    if (!cJSON_IsNumber(item)) {
        return default_value;
    }
    return static_cast<int64_t>(item->valuedouble);
}

std::string NormalizeRepeatRule(const std::string& raw_rule) {
    const std::string rule = Trim(raw_rule);
    if (rule.empty()) {
        return "daily";
    }

    if (rule == "daily" || rule == "每天" || rule == "每日" || rule == "每一天" || rule == "每天都") {
        return "daily";
    }

    if (rule == "once" || rule == "一次" || rule == "单次" || rule == "仅一次") {
        return "once";
    }
    if (rule == "weekly" || rule == "每周" || rule == "每星期" || rule == "每个星期" ||
        rule == "每礼拜" || rule == "每个礼拜") {
        return "weekly";
    }

    return rule;
}

}  // namespace

void CareService::Initialize(TfStorage* storage, CronService* cron_service) {
    storage_ = storage;
    cron_service_ = cron_service;
    initialized_ = true;
    items_loaded_ = false;
    startup_cleanup_done_ = false;
    if (!EnsureReady()) {
        ESP_LOGW(kTag, "Care storage not ready during initialization");
    }
}

bool CareService::RunStartupCleanup() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!EnsureReady()) {
        return false;
    }
    return startup_cleanup_done_;
}

std::string CareService::UpsertMedication(const std::string& item_id,
                                          const std::string& title,
                                          const std::string& medicine_name,
                                          const std::string& dosage,
                                          const std::string& time_hhmm,
                                          const std::string& repeat_rule,
                                          int64_t at_epoch,
                                          int weekday,
                                          const std::string& notes,
                                          const std::string& spoken_message,
                                          const std::string& created_by) {
    if (Trim(medicine_name).empty()) {
        ESP_LOGW(kTag, "UpsertMedication rejected: empty medicine_name");
        return {};
    }

    CareItem item;
    item.id = Trim(item_id);
    item.type = "medication";
    item.title = Trim(title).empty() ? "用药提醒" : Trim(title);
    item.medicine_name = Trim(medicine_name);
    item.dosage = Trim(dosage);
    item.time_hhmm = Trim(time_hhmm);
    item.repeat_rule = NormalizeRepeatRule(repeat_rule);
    item.at_epoch = at_epoch;
    item.weekday = weekday;
    item.notes = Trim(notes);
    item.spoken_message = Trim(spoken_message);
    item.created_by = Trim(created_by).empty() ? "caregiver" : Trim(created_by);

    if (item.repeat_rule == "daily") {
        if (!IsValidTime(item.time_hhmm)) {
            ESP_LOGW(kTag, "UpsertMedication rejected: invalid daily time time=%s",
                     item.time_hhmm.c_str());
            return {};
        }
    } else if (item.repeat_rule == "once") {
        const int64_t now = static_cast<int64_t>(time(nullptr));
        if (item.at_epoch <= now) {
            ESP_LOGW(kTag, "UpsertMedication rejected: once time already passed at_epoch=%ld now=%ld title=%s medicine=%s",
                     static_cast<long>(item.at_epoch),
                     static_cast<long>(now),
                     item.title.c_str(),
                     item.medicine_name.c_str());
            return {};
        }
    } else if (item.repeat_rule == "weekly") {
        if (!IsValidTime(item.time_hhmm) || !IsValidWeekday(item.weekday)) {
            ESP_LOGW(kTag, "UpsertMedication rejected: invalid weekly time=%s weekday=%d",
                     item.time_hhmm.c_str(),
                     item.weekday);
            return {};
        }
    } else {
        ESP_LOGW(kTag, "UpsertMedication rejected: unsupported repeat_rule=%s",
                 item.repeat_rule.c_str());
        return {};
    }

    std::ostringstream message;
    message << item.title << "：" << item.medicine_name;
    if (!item.dosage.empty()) {
        message << " " << item.dosage;
    }
    if (!item.notes.empty()) {
        message << "，" << item.notes;
    }
    item.message = message.str();

    std::lock_guard<std::mutex> lock(mutex_);
    return UpsertItemLocked(item);
}

std::string CareService::UpsertReminder(const std::string& item_id,
                                        const std::string& title,
                                        const std::string& message,
                                        const std::string& time_hhmm,
                                        const std::string& repeat_rule,
                                        int64_t at_epoch,
                                        int weekday,
                                        const std::string& notes,
                                        const std::string& spoken_message,
                                        const std::string& created_by) {
    if (Trim(title).empty() || Trim(message).empty()) {
        ESP_LOGW(kTag, "UpsertReminder rejected: empty title/message title_empty=%s message_empty=%s",
                 Trim(title).empty() ? "true" : "false",
                 Trim(message).empty() ? "true" : "false");
        return {};
    }

    CareItem item;
    item.id = Trim(item_id);
    item.type = "reminder";
    item.title = Trim(title);
    item.message = Trim(message);
    item.time_hhmm = Trim(time_hhmm);
    item.repeat_rule = NormalizeRepeatRule(repeat_rule);
    item.at_epoch = at_epoch;
    item.weekday = weekday;
    item.notes = Trim(notes);
    item.spoken_message = Trim(spoken_message);
    item.created_by = Trim(created_by).empty() ? "caregiver" : Trim(created_by);

    if (item.repeat_rule == "daily") {
        if (!IsValidTime(item.time_hhmm)) {
            ESP_LOGW(kTag, "UpsertReminder rejected: invalid daily time time=%s title=%s",
                     item.time_hhmm.c_str(),
                     item.title.c_str());
            return {};
        }
    } else if (item.repeat_rule == "once") {
        const int64_t now = static_cast<int64_t>(time(nullptr));
        if (item.at_epoch <= now) {
            ESP_LOGW(kTag, "UpsertReminder rejected: once time already passed at_epoch=%ld now=%ld title=%s",
                     static_cast<long>(item.at_epoch),
                     static_cast<long>(now),
                     item.title.c_str());
            return {};
        }
    } else if (item.repeat_rule == "weekly") {
        if (!IsValidTime(item.time_hhmm) || !IsValidWeekday(item.weekday)) {
            ESP_LOGW(kTag, "UpsertReminder rejected: invalid weekly time=%s weekday=%d title=%s",
                     item.time_hhmm.c_str(),
                     item.weekday,
                     item.title.c_str());
            return {};
        }
    } else {
        ESP_LOGW(kTag, "UpsertReminder rejected: unsupported repeat_rule=%s",
                 item.repeat_rule.c_str());
        return {};
    }

    std::lock_guard<std::mutex> lock(mutex_);
    return UpsertItemLocked(item);
}

bool CareService::RemoveItem(const std::string& item_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!EnsureReady()) {
        return false;
    }

    for (auto it = items_.begin(); it != items_.end(); ++it) {
        if (it->id != item_id) {
            continue;
        }
        RemoveCronJobsLocked(*it);
        items_.erase(it);
        return SaveItemsLocked();
    }
    return false;
}

bool CareService::ClearAll() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!EnsureReady()) {
        return false;
    }

    for (const auto& item : items_) {
        RemoveCronJobsLocked(item);
    }
    items_.clear();
    startup_cleanup_done_ = true;
    return SaveItemsLocked();
}

bool CareService::AckItem(const std::string& item_id, const std::string& status, const std::string& note) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!EnsureReady()) {
        return false;
    }

    const int64_t now = static_cast<int64_t>(time(nullptr));
    for (auto& item : items_) {
        if (item.id != item_id) {
            continue;
        }
        item.last_ack_epoch = now;
        item.last_ack_status = Trim(status).empty() ? "acknowledged" : Trim(status);
        item.last_ack_note = Trim(note);
        return SaveItemsLocked();
    }
    return false;
}

std::string CareService::ListItems() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!EnsureReady()) {
        return "{\"items\":[]}";
    }

    cJSON* root = cJSON_CreateObject();
    cJSON* items = cJSON_CreateArray();
    cJSON_AddItemToObject(root, "items", items);

    for (const auto& item : items_) {
        cJSON* entry = cJSON_CreateObject();
        cJSON_AddStringToObject(entry, "id", item.id.c_str());
        cJSON_AddStringToObject(entry, "type", item.type.c_str());
        cJSON_AddStringToObject(entry, "title", item.title.c_str());
        cJSON_AddStringToObject(entry, "message", item.message.c_str());
        cJSON_AddStringToObject(entry, "spoken_message", item.spoken_message.c_str());
        cJSON_AddStringToObject(entry, "time_hhmm", item.time_hhmm.c_str());
        cJSON_AddStringToObject(entry, "repeat_rule", item.repeat_rule.c_str());
        cJSON_AddNumberToObject(entry, "at_epoch", static_cast<double>(item.at_epoch));
        cJSON_AddNumberToObject(entry, "weekday", item.weekday);
        cJSON_AddStringToObject(entry, "medicine_name", item.medicine_name.c_str());
        cJSON_AddStringToObject(entry, "dosage", item.dosage.c_str());
        cJSON_AddStringToObject(entry, "notes", item.notes.c_str());
        cJSON_AddStringToObject(entry, "created_by", item.created_by.c_str());
        cJSON_AddBoolToObject(entry, "enabled", item.enabled);
        cJSON_AddNumberToObject(entry, "last_trigger_epoch", static_cast<double>(item.last_trigger_epoch));
        cJSON_AddNumberToObject(entry, "last_ack_epoch", static_cast<double>(item.last_ack_epoch));
        cJSON_AddStringToObject(entry, "last_ack_status", item.last_ack_status.c_str());
        cJSON_AddStringToObject(entry, "last_ack_note", item.last_ack_note.c_str());
        cJSON* cron_job_ids = cJSON_CreateArray();
        for (const auto& cron_id : item.cron_job_ids) {
            cJSON_AddItemToArray(cron_job_ids, cJSON_CreateString(cron_id.c_str()));
        }
        cJSON_AddItemToObject(entry, "cron_job_ids", cron_job_ids);
        cJSON_AddItemToArray(items, entry);
    }

    char* json = cJSON_PrintUnformatted(root);
    std::string result = json != nullptr ? json : "{\"items\":[]}";
    cJSON_free(json);
    cJSON_Delete(root);
    return result;
}

bool CareService::HandleCronTrigger(const std::string& payload, std::string* display_message) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!EnsureReady()) {
        return false;
    }

    std::string item_id;
    std::string message;
    if (!ParseCronPayload(payload, &item_id, &message)) {
        return false;
    }

    const int64_t now = static_cast<int64_t>(time(nullptr));
    for (auto& item : items_) {
        if (item.id != item_id) {
            continue;
        }
        item.last_trigger_epoch = now;
        SaveItemsLocked();
        if (display_message != nullptr) {
            *display_message = message;
        }
        return true;
    }
    return false;
}

bool CareService::EnsureReady() {
    if (!initialized_ || storage_ == nullptr || cron_service_ == nullptr) {
        ESP_LOGW(kTag, "EnsureReady failed: initialized=%s storage=%p cron=%p",
                 initialized_ ? "true" : "false",
                 static_cast<void*>(storage_),
                 static_cast<void*>(cron_service_));
        return false;
    }
    if (!storage_->IsMounted() && !storage_->Mount()) {
        ESP_LOGW(kTag, "EnsureReady failed: TF mount unavailable");
        return false;
    }
    if (!items_loaded_) {
        LoadItemsLocked();
    }
    if (!startup_cleanup_done_) {
        const int64_t now = static_cast<int64_t>(time(nullptr));
        if (now >= kClockReadyThreshold) {
            if (!PruneExpiredOneShotItemsLocked()) {
                return false;
            }
            startup_cleanup_done_ = true;
        }
    }
    return true;
}

bool CareService::LoadItemsLocked() {
    items_.clear();
    items_loaded_ = true;

    std::string content = storage_->ReadFile(kCarePlanPath);
    if (Trim(content).empty()) {
        storage_->WriteFile(kCarePlanPath, "{\n  \"items\": []\n}\n");
        return true;
    }

    cJSON* root = cJSON_Parse(content.c_str());
    if (root == nullptr) {
        ESP_LOGW(kTag, "Invalid care plan json, recreate it");
        storage_->WriteFile(kCarePlanPath, "{\n  \"items\": []\n}\n");
        return true;
    }

    cJSON* items = cJSON_GetObjectItemCaseSensitive(root, "items");
    if (!cJSON_IsArray(items)) {
        cJSON_Delete(root);
        storage_->WriteFile(kCarePlanPath, "{\n  \"items\": []\n}\n");
        return true;
    }

    const int count = cJSON_GetArraySize(items);
    for (int i = 0; i < count; ++i) {
        cJSON* entry = cJSON_GetArrayItem(items, i);
        if (!cJSON_IsObject(entry)) {
            continue;
        }

        CareItem item;
        item.id = JsonString(cJSON_GetObjectItemCaseSensitive(entry, "id"));
        item.type = JsonString(cJSON_GetObjectItemCaseSensitive(entry, "type"));
        item.title = JsonString(cJSON_GetObjectItemCaseSensitive(entry, "title"));
        item.message = JsonString(cJSON_GetObjectItemCaseSensitive(entry, "message"));
        item.spoken_message = JsonString(cJSON_GetObjectItemCaseSensitive(entry, "spoken_message"));
        item.time_hhmm = JsonString(cJSON_GetObjectItemCaseSensitive(entry, "time_hhmm"));
        item.repeat_rule = NormalizeRepeatRule(JsonString(cJSON_GetObjectItemCaseSensitive(entry, "repeat_rule")));
        item.at_epoch = JsonInt64(cJSON_GetObjectItemCaseSensitive(entry, "at_epoch"), 0);
        item.weekday = static_cast<int>(JsonInt64(cJSON_GetObjectItemCaseSensitive(entry, "weekday"), -1));
        item.medicine_name = JsonString(cJSON_GetObjectItemCaseSensitive(entry, "medicine_name"));
        item.dosage = JsonString(cJSON_GetObjectItemCaseSensitive(entry, "dosage"));
        item.notes = JsonString(cJSON_GetObjectItemCaseSensitive(entry, "notes"));
        item.created_by = JsonString(cJSON_GetObjectItemCaseSensitive(entry, "created_by"));
        item.enabled = JsonBool(cJSON_GetObjectItemCaseSensitive(entry, "enabled"), true);
        item.last_trigger_epoch = JsonInt64(cJSON_GetObjectItemCaseSensitive(entry, "last_trigger_epoch"), 0);
        item.last_ack_epoch = JsonInt64(cJSON_GetObjectItemCaseSensitive(entry, "last_ack_epoch"), 0);
        item.last_ack_status = JsonString(cJSON_GetObjectItemCaseSensitive(entry, "last_ack_status"));
        item.last_ack_note = JsonString(cJSON_GetObjectItemCaseSensitive(entry, "last_ack_note"));

        cJSON* cron_job_ids = cJSON_GetObjectItemCaseSensitive(entry, "cron_job_ids");
        if (cJSON_IsArray(cron_job_ids)) {
            const int cron_count = cJSON_GetArraySize(cron_job_ids);
            for (int j = 0; j < cron_count; ++j) {
                std::string cron_id = JsonString(cJSON_GetArrayItem(cron_job_ids, j));
                if (!cron_id.empty()) {
                    item.cron_job_ids.push_back(cron_id);
                }
            }
        }

        if (!item.id.empty() && !item.type.empty()) {
            items_.push_back(item);
        }
    }

    cJSON_Delete(root);
    ESP_LOGI(kTag, "Loaded %u care item(s)", static_cast<unsigned>(items_.size()));
    return true;
}

bool CareService::SaveItemsLocked() {
    cJSON* root = cJSON_CreateObject();
    cJSON* items = cJSON_CreateArray();
    cJSON_AddItemToObject(root, "items", items);

    for (const auto& item : items_) {
        cJSON* entry = cJSON_CreateObject();
        cJSON_AddStringToObject(entry, "id", item.id.c_str());
        cJSON_AddStringToObject(entry, "type", item.type.c_str());
        cJSON_AddStringToObject(entry, "title", item.title.c_str());
        cJSON_AddStringToObject(entry, "message", item.message.c_str());
        cJSON_AddStringToObject(entry, "spoken_message", item.spoken_message.c_str());
        cJSON_AddStringToObject(entry, "time_hhmm", item.time_hhmm.c_str());
        cJSON_AddStringToObject(entry, "repeat_rule", item.repeat_rule.c_str());
        cJSON_AddNumberToObject(entry, "at_epoch", static_cast<double>(item.at_epoch));
        cJSON_AddStringToObject(entry, "medicine_name", item.medicine_name.c_str());
        cJSON_AddStringToObject(entry, "dosage", item.dosage.c_str());
        cJSON_AddStringToObject(entry, "notes", item.notes.c_str());
        cJSON_AddStringToObject(entry, "created_by", item.created_by.c_str());
        cJSON_AddBoolToObject(entry, "enabled", item.enabled);
        cJSON_AddNumberToObject(entry, "last_trigger_epoch", static_cast<double>(item.last_trigger_epoch));
        cJSON_AddNumberToObject(entry, "last_ack_epoch", static_cast<double>(item.last_ack_epoch));
        cJSON_AddStringToObject(entry, "last_ack_status", item.last_ack_status.c_str());
        cJSON_AddStringToObject(entry, "last_ack_note", item.last_ack_note.c_str());
        cJSON* cron_job_ids = cJSON_CreateArray();
        for (const auto& cron_id : item.cron_job_ids) {
            cJSON_AddItemToArray(cron_job_ids, cJSON_CreateString(cron_id.c_str()));
        }
        cJSON_AddItemToObject(entry, "cron_job_ids", cron_job_ids);
        cJSON_AddItemToArray(items, entry);
    }

    char* json = cJSON_Print(root);
    std::string content = json != nullptr ? json : "{\n  \"items\": []\n}\n";
    cJSON_free(json);
    cJSON_Delete(root);

    if (!storage_->WriteFile(kCarePlanPath, content)) {
        ESP_LOGW(kTag, "SaveItemsLocked failed: could not write %s", kCarePlanPath);
        return false;
    }
    return SyncMedicationSummaryLocked();
}

bool CareService::PruneExpiredOneShotItemsLocked() {
    const int64_t now = static_cast<int64_t>(time(nullptr));
    if (now < kClockReadyThreshold) {
        return true;
    }

    bool changed = false;
    for (auto it = items_.begin(); it != items_.end();) {
        if (it->repeat_rule != "once" || it->at_epoch <= 0 || it->at_epoch > now) {
            ++it;
            continue;
        }

        ESP_LOGI(kTag, "Pruning expired one-shot item id=%s title=%s at_epoch=%ld",
                 it->id.c_str(),
                 it->title.c_str(),
                 static_cast<long>(it->at_epoch));
        RemoveCronJobsLocked(*it);
        it = items_.erase(it);
        changed = true;
    }

    if (!changed) {
        return true;
    }
    return SaveItemsLocked();
}

bool CareService::VerifySavedItemLocked(const CareItem& item) const {
    const std::string content = storage_->ReadFile(kCarePlanPath);
    if (Trim(content).empty()) {
        ESP_LOGW(kTag, "Verify care plan failed: empty file for item id=%s", item.id.c_str());
        return false;
    }

    bool found = false;
    cJSON* root = cJSON_Parse(content.c_str());
    if (root == nullptr) {
        ESP_LOGW(kTag, "Verify care plan failed: invalid json for item id=%s", item.id.c_str());
        return false;
    }

    cJSON* items = cJSON_GetObjectItemCaseSensitive(root, "items");
    if (cJSON_IsArray(items)) {
        const int count = cJSON_GetArraySize(items);
        for (int i = 0; i < count; ++i) {
            cJSON* entry = cJSON_GetArrayItem(items, i);
            if (!cJSON_IsObject(entry)) {
                continue;
            }

            if (JsonString(cJSON_GetObjectItemCaseSensitive(entry, "id")) != item.id) {
                continue;
            }

            found = JsonString(cJSON_GetObjectItemCaseSensitive(entry, "type")) == item.type &&
                    NormalizeRepeatRule(JsonString(cJSON_GetObjectItemCaseSensitive(entry, "repeat_rule"))) == item.repeat_rule &&
                    JsonInt64(cJSON_GetObjectItemCaseSensitive(entry, "at_epoch"), 0) == item.at_epoch &&
                    static_cast<int>(JsonInt64(cJSON_GetObjectItemCaseSensitive(entry, "weekday"), -1)) == item.weekday &&
                    JsonBool(cJSON_GetObjectItemCaseSensitive(entry, "enabled"), true) == item.enabled;

            if (item.repeat_rule == "daily" || item.repeat_rule == "weekly") {
                found = found &&
                    JsonString(cJSON_GetObjectItemCaseSensitive(entry, "time_hhmm")) == item.time_hhmm;
            }

            if (item.type == "medication") {
                found = found &&
                    JsonString(cJSON_GetObjectItemCaseSensitive(entry, "medicine_name")) == item.medicine_name &&
                    JsonString(cJSON_GetObjectItemCaseSensitive(entry, "dosage")) == item.dosage;
            } else {
                found = found &&
                    JsonString(cJSON_GetObjectItemCaseSensitive(entry, "message")) == item.message;
            }
            break;
        }
    }
    cJSON_Delete(root);

    if (!found) {
        ESP_LOGW(kTag, "Verify care plan mismatch for item id=%s", item.id.c_str());
        return false;
    }

    if (item.type == "medication") {
        return VerifyMedicationSummaryLocked(item);
    }
    return true;
}

bool CareService::VerifyMedicationSummaryLocked(const CareItem& item) const {
    const std::string content = storage_->ReadFile(kMedicationPath);
    if (Trim(content).empty()) {
        ESP_LOGW(kTag, "Verify medication summary failed: empty file for item id=%s", item.id.c_str());
        return false;
    }

    bool found = false;
    cJSON* root = cJSON_Parse(content.c_str());
    if (root == nullptr) {
        ESP_LOGW(kTag, "Verify medication summary failed: invalid json for item id=%s", item.id.c_str());
        return false;
    }

    cJSON* plans = cJSON_GetObjectItemCaseSensitive(root, "plans");
    if (cJSON_IsArray(plans)) {
        const int count = cJSON_GetArraySize(plans);
        for (int i = 0; i < count; ++i) {
            cJSON* entry = cJSON_GetArrayItem(plans, i);
            if (!cJSON_IsObject(entry)) {
                continue;
            }

            if (JsonString(cJSON_GetObjectItemCaseSensitive(entry, "id")) != item.id) {
                continue;
            }

            found = JsonString(cJSON_GetObjectItemCaseSensitive(entry, "medicine_name")) == item.medicine_name &&
                    JsonString(cJSON_GetObjectItemCaseSensitive(entry, "dosage")) == item.dosage &&
                    NormalizeRepeatRule(JsonString(cJSON_GetObjectItemCaseSensitive(entry, "repeat_rule"))) == item.repeat_rule &&
                    static_cast<int>(JsonInt64(cJSON_GetObjectItemCaseSensitive(entry, "weekday"), -1)) == item.weekday;

            if (item.repeat_rule == "daily" || item.repeat_rule == "weekly") {
                found = found &&
                    JsonString(cJSON_GetObjectItemCaseSensitive(entry, "time_hhmm")) == item.time_hhmm;
            }
            break;
        }
    }
    cJSON_Delete(root);

    if (!found) {
        ESP_LOGW(kTag, "Verify medication summary mismatch for item id=%s", item.id.c_str());
    }
    return found;
}

bool CareService::VerifyCronJobsLocked(const CareItem& item) const {
    if (item.cron_job_ids.empty()) {
        ESP_LOGW(kTag, "Verify cron failed: no cron ids for item id=%s", item.id.c_str());
        return false;
    }

    const std::string content = cron_service_->ListJobs();
    if (Trim(content).empty()) {
        ESP_LOGW(kTag, "Verify cron failed: empty cron list for item id=%s", item.id.c_str());
        return false;
    }

    cJSON* root = cJSON_Parse(content.c_str());
    if (root == nullptr) {
        ESP_LOGW(kTag, "Verify cron failed: invalid json for item id=%s", item.id.c_str());
        return false;
    }

    bool ok = true;
    const std::string expected_payload = BuildCronPayload(item);
    const std::string expected_kind =
        item.repeat_rule == "once" ? "at" : (item.repeat_rule == "weekly" ? "weekly" : "daily");
    cJSON* jobs = cJSON_GetObjectItemCaseSensitive(root, "jobs");
    if (!cJSON_IsArray(jobs)) {
        cJSON_Delete(root);
        ESP_LOGW(kTag, "Verify cron failed: jobs array missing for item id=%s", item.id.c_str());
        return false;
    }

    for (const auto& cron_id : item.cron_job_ids) {
        bool found = false;
        const int count = cJSON_GetArraySize(jobs);
        for (int i = 0; i < count; ++i) {
            cJSON* entry = cJSON_GetArrayItem(jobs, i);
            if (!cJSON_IsObject(entry)) {
                continue;
            }

            if (JsonString(cJSON_GetObjectItemCaseSensitive(entry, "id")) != cron_id) {
                continue;
            }

            found = JsonString(cJSON_GetObjectItemCaseSensitive(entry, "kind")) == expected_kind &&
                    JsonString(cJSON_GetObjectItemCaseSensitive(entry, "message")) == expected_payload;
            if (item.repeat_rule == "once") {
                found = found &&
                    JsonInt64(cJSON_GetObjectItemCaseSensitive(entry, "at_epoch"), 0) == item.at_epoch;
            } else {
                found = found &&
                    JsonString(cJSON_GetObjectItemCaseSensitive(entry, "schedule_time")) == item.time_hhmm;
                if (item.repeat_rule == "weekly") {
                    found = found &&
                        static_cast<int>(JsonInt64(cJSON_GetObjectItemCaseSensitive(entry, "weekday"), -1)) == item.weekday;
                }
            }
            break;
        }
        if (!found) {
            ESP_LOGW(kTag, "Verify cron mismatch for item id=%s cron_id=%s", item.id.c_str(), cron_id.c_str());
            ok = false;
            break;
        }
    }

    cJSON_Delete(root);
    return ok;
}

bool CareService::RebuildCronJobsLocked(CareItem& item) {
    if (!item.cron_job_ids.empty()) {
        RemoveCronJobsLocked(item);
    }

    std::string kind;
    int interval_s = 0;
    int64_t at_epoch = 0;
    std::string schedule_time;
    int weekday = -1;

    if (item.repeat_rule == "daily") {
        kind = "daily";
        schedule_time = item.time_hhmm;
    } else if (item.repeat_rule == "weekly") {
        kind = "weekly";
        schedule_time = item.time_hhmm;
        weekday = item.weekday;
    } else if (item.repeat_rule == "once") {
        kind = "at";
        at_epoch = item.at_epoch;
    } else {
        return false;
    }

    const std::string payload = BuildCronPayload(item);
    const std::string cron_id = cron_service_->AddJob(
        item.title,
        kind,
        interval_s,
        at_epoch,
        payload,
        schedule_time,
        weekday);
    if (cron_id.empty()) {
        ESP_LOGW(kTag, "RebuildCronJobsLocked failed: AddJob returned empty id=%s title=%s kind=%s time=%s at_epoch=%ld payload=%s",
                 item.id.c_str(),
                 item.title.c_str(),
                 kind.c_str(),
                 schedule_time.c_str(),
                 static_cast<long>(at_epoch),
                 payload.c_str());
        return false;
    }
    item.cron_job_ids = {cron_id};
    return true;
}

bool CareService::RemoveCronJobsLocked(const CareItem& item) {
    bool ok = true;
    for (const auto& cron_id : item.cron_job_ids) {
        if (!cron_id.empty() && !cron_service_->RemoveJob(cron_id)) {
            ok = false;
        }
    }
    return ok;
}

std::string CareService::UpsertItemLocked(CareItem item) {
    if (!EnsureReady()) {
        return {};
    }

    if (item.id.empty()) {
        item.id = GenerateId();
    }
    item.repeat_rule = NormalizeRepeatRule(item.repeat_rule);
    ESP_LOGI(kTag, "Upsert start id=%s type=%s repeat=%s time=%s at_epoch=%ld",
             item.id.c_str(),
             item.type.c_str(),
             item.repeat_rule.c_str(),
             item.time_hhmm.c_str(),
             static_cast<long>(item.at_epoch));

    auto it = std::find_if(items_.begin(), items_.end(), [&item](const CareItem& existing) {
        return existing.id == item.id;
    });
    const bool has_existing = it != items_.end();
    CareItem previous;
    if (has_existing) {
        previous = *it;
        item.last_trigger_epoch = previous.last_trigger_epoch;
        item.last_ack_epoch = previous.last_ack_epoch;
        item.last_ack_status = previous.last_ack_status;
        item.last_ack_note = previous.last_ack_note;
    }

    CareItem candidate = item;
    if (has_existing) {
        RemoveCronJobsLocked(previous);
        if (!RebuildCronJobsLocked(candidate)) {
            ESP_LOGW(kTag, "Upsert failed while rebuilding cron jobs for existing item id=%s", item.id.c_str());
            CareItem restored = previous;
            restored.cron_job_ids.clear();
            if (RebuildCronJobsLocked(restored)) {
                *it = restored;
            } else {
                *it = previous;
            }
            return {};
        }
        *it = candidate;
    } else {
        if (!RebuildCronJobsLocked(candidate)) {
            ESP_LOGW(kTag, "Upsert failed while rebuilding cron jobs for new item id=%s", item.id.c_str());
            return {};
        }
        items_.push_back(candidate);
        it = std::prev(items_.end());
    }

    ESP_LOGI(kTag, "Upsert cron prepared id=%s cron_jobs=%u",
             it->id.c_str(),
             static_cast<unsigned>(it->cron_job_ids.size()));

    if (!SaveItemsLocked()) {
        ESP_LOGW(kTag, "Upsert failed while saving item id=%s", item.id.c_str());
        RemoveCronJobsLocked(*it);
        if (has_existing) {
            CareItem restored = previous;
            restored.cron_job_ids.clear();
            if (RebuildCronJobsLocked(restored)) {
                *it = restored;
                SaveItemsLocked();
            } else {
                *it = previous;
            }
        } else {
            items_.erase(it);
            SaveItemsLocked();
        }
        return {};
    }

    const bool persisted = VerifySavedItemLocked(*it);
    const bool cron_registered = VerifyCronJobsLocked(*it);
    ESP_LOGI(kTag, "Upsert verify id=%s persisted=%s cron=%s",
             it->id.c_str(),
             persisted ? "true" : "false",
             cron_registered ? "true" : "false");
    return it->id;
}

std::string CareService::BuildCronPayload(const CareItem& item) const {
    return std::string(kCronPayloadPrefix) + item.id + "::" + BuildDisplayMessage(item);
}

std::string CareService::BuildDisplayMessage(const CareItem& item) {
    if (!item.spoken_message.empty()) {
        return item.spoken_message;
    }
    return item.message;
}

bool CareService::SyncMedicationSummaryLocked() const {
    cJSON* root = cJSON_CreateObject();
    cJSON* plans = cJSON_CreateArray();
    cJSON_AddItemToObject(root, "plans", plans);

    for (const auto& item : items_) {
        if (item.type != "medication" || !item.enabled) {
            continue;
        }
        cJSON* plan = cJSON_CreateObject();
        cJSON_AddStringToObject(plan, "id", item.id.c_str());
        cJSON_AddStringToObject(plan, "title", item.title.c_str());
        cJSON_AddStringToObject(plan, "medicine_name", item.medicine_name.c_str());
        cJSON_AddStringToObject(plan, "dosage", item.dosage.c_str());
        cJSON_AddStringToObject(plan, "time_hhmm", item.time_hhmm.c_str());
        cJSON_AddStringToObject(plan, "repeat_rule", item.repeat_rule.c_str());
        cJSON_AddNumberToObject(plan, "weekday", item.weekday);
        cJSON_AddStringToObject(plan, "notes", item.notes.c_str());
        cJSON_AddNumberToObject(plan, "last_trigger_epoch", static_cast<double>(item.last_trigger_epoch));
        cJSON_AddNumberToObject(plan, "last_ack_epoch", static_cast<double>(item.last_ack_epoch));
        cJSON_AddStringToObject(plan, "last_ack_status", item.last_ack_status.c_str());
        cJSON_AddItemToArray(plans, plan);
    }

    char* json = cJSON_Print(root);
    std::string content = json != nullptr ? json : "{\n  \"plans\": []\n}\n";
    cJSON_free(json);
    cJSON_Delete(root);
    if (!storage_->WriteFile(kMedicationPath, content)) {
        ESP_LOGW(kTag, "SyncMedicationSummaryLocked failed: could not write %s", kMedicationPath);
        return false;
    }
    return true;
}

bool CareService::IsValidTime(const std::string& time_hhmm) {
    if (time_hhmm.size() != 5 || time_hhmm[2] != ':') {
        return false;
    }
    if (!std::isdigit(static_cast<unsigned char>(time_hhmm[0])) ||
        !std::isdigit(static_cast<unsigned char>(time_hhmm[1])) ||
        !std::isdigit(static_cast<unsigned char>(time_hhmm[3])) ||
        !std::isdigit(static_cast<unsigned char>(time_hhmm[4]))) {
        return false;
    }

    const int hour = std::atoi(time_hhmm.substr(0, 2).c_str());
    const int minute = std::atoi(time_hhmm.substr(3, 2).c_str());
    return hour >= 0 && hour <= 23 && minute >= 0 && minute <= 59;
}

bool CareService::IsValidWeekday(int weekday) {
    return weekday >= 0 && weekday <= 6;
}

bool CareService::ParseCronPayload(const std::string& payload, std::string* item_id, std::string* display_message) {
    if (payload.rfind(kCronPayloadPrefix, 0) != 0) {
        return false;
    }

    const std::string body = payload.substr(std::strlen(kCronPayloadPrefix));
    const size_t split = body.find("::");
    if (split == std::string::npos) {
        return false;
    }

    if (item_id != nullptr) {
        *item_id = body.substr(0, split);
    }
    if (display_message != nullptr) {
        *display_message = body.substr(split + 2);
    }
    return true;
}
