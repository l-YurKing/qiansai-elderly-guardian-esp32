#include "schedule_service.h"

#include <cJSON.h>
#include <esp_log.h>
#include <esp_random.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

namespace {

constexpr const char* kTag = "ScheduleService";
constexpr const char* kSchedulePath = "/sdcard/schedule.json";
constexpr const char* kCronPayloadPrefix = "SCHEDULE::";
constexpr int64_t kClockReadyThreshold = 1000000000;
constexpr int64_t kLegacyEpochOffsetSeconds = 8 * 60 * 60;
constexpr int64_t kFutureCreatedToleranceSeconds = 15 * 60;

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
    char buffer[16] = {};
    snprintf(buffer, sizeof(buffer), "sched_%08x", static_cast<unsigned>(esp_random()));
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
    if (rule == "daily" || rule == "每天" || rule == "每日" || rule == "每一天") {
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

void ScheduleService::Initialize(TfStorage* storage, CronService* cron_service) {
    storage_ = storage;
    cron_service_ = cron_service;
    initialized_ = true;
    items_loaded_ = false;
    startup_cleanup_done_ = false;
    if (!EnsureReady()) {
        ESP_LOGW(kTag, "Schedule storage not ready during initialization");
    }
}

bool ScheduleService::RunStartupCleanup() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!EnsureReady()) {
        return false;
    }
    return startup_cleanup_done_;
}

std::string ScheduleService::StartCountdown(const std::string& item_id,
                                            const std::string& title,
                                            const std::string& message,
                                            const std::string& spoken_message,
                                            int64_t delay_s,
                                            const std::string& created_by) {
    if (delay_s <= 0 || Trim(message).empty()) {
        return {};
    }

    const int64_t now = static_cast<int64_t>(time(nullptr));
    ScheduleItem item;
    item.id = Trim(item_id);
    item.type = "countdown";
    item.title = Trim(title).empty() ? "倒计时" : Trim(title);
    item.message = Trim(message);
    item.spoken_message = Trim(spoken_message);
    item.repeat_rule = "once";
    item.created_epoch = now;
    item.duration_s = delay_s;
    item.at_epoch = now + delay_s;
    item.created_by = Trim(created_by).empty() ? "local" : Trim(created_by);

    std::lock_guard<std::mutex> lock(mutex_);
    return UpsertItemLocked(item);
}

std::string ScheduleService::UpsertAlarm(const std::string& item_id,
                                         const std::string& title,
                                         const std::string& message,
                                         const std::string& spoken_message,
                                         const std::string& time_hhmm,
                                         const std::string& repeat_rule,
                                         int64_t at_epoch,
                                         int weekday,
                                         const std::string& created_by) {
    if (Trim(message).empty()) {
        ESP_LOGW(kTag, "Reject alarm because message is empty");
        return {};
    }

    ScheduleItem item;
    item.id = Trim(item_id);
    item.type = "alarm";
    item.title = Trim(title).empty() ? "闹钟" : Trim(title);
    item.message = Trim(message);
    item.spoken_message = Trim(spoken_message);
    item.time_hhmm = Trim(time_hhmm);
    item.repeat_rule = NormalizeRepeatRule(repeat_rule);
    item.at_epoch = at_epoch;
    item.weekday = weekday;
    item.created_epoch = static_cast<int64_t>(time(nullptr));
    item.created_by = Trim(created_by).empty() ? "local" : Trim(created_by);

    if (item.repeat_rule == "daily") {
        if (!IsValidTime(item.time_hhmm)) {
            ESP_LOGW(kTag, "Reject daily alarm because time_hhmm is invalid: %s",
                     item.time_hhmm.c_str());
            return {};
        }
    } else if (item.repeat_rule == "once") {
        const int64_t now = static_cast<int64_t>(time(nullptr));
        if (item.at_epoch <= now) {
            ESP_LOGW(kTag,
                     "Reject once alarm because at_epoch is not in future: at_epoch=%lld now=%lld delta=%lld",
                     static_cast<long long>(item.at_epoch),
                     static_cast<long long>(now),
                     static_cast<long long>(item.at_epoch - now));
            return {};
        }
    } else if (item.repeat_rule == "weekly") {
        if (!IsValidTime(item.time_hhmm) || !IsValidWeekday(item.weekday)) {
            ESP_LOGW(kTag, "Reject weekly alarm because time or weekday is invalid: time=%s weekday=%d",
                     item.time_hhmm.c_str(),
                     item.weekday);
            return {};
        }
    } else {
        ESP_LOGW(kTag, "Reject alarm because repeat_rule is invalid: %s",
                 item.repeat_rule.c_str());
        return {};
    }

    std::lock_guard<std::mutex> lock(mutex_);
    return UpsertItemLocked(item);
}

bool ScheduleService::RemoveItem(const std::string& item_id) {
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

bool ScheduleService::ClearAll() {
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

std::string ScheduleService::ListItems() {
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
        cJSON_AddNumberToObject(entry, "created_epoch", static_cast<double>(item.created_epoch));
        cJSON_AddNumberToObject(entry, "duration_s", static_cast<double>(item.duration_s));
        cJSON_AddStringToObject(entry, "created_by", item.created_by.c_str());
        cJSON_AddBoolToObject(entry, "enabled", item.enabled);
        cJSON_AddNumberToObject(entry, "last_trigger_epoch", static_cast<double>(item.last_trigger_epoch));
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

bool ScheduleService::HandleCronTrigger(const std::string& payload, std::string* display_message) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!EnsureReady()) {
        return false;
    }

    std::string item_id;
    std::string payload_message;
    if (!ParseCronPayload(payload, &item_id, &payload_message)) {
        return false;
    }

    const int64_t now = static_cast<int64_t>(time(nullptr));
    for (auto it = items_.begin(); it != items_.end(); ++it) {
        if (it->id != item_id) {
            continue;
        }

        it->last_trigger_epoch = now;
        const std::string message = BuildDisplayMessage(*it);
        if (it->repeat_rule == "once") {
            RemoveCronJobsLocked(*it);
            items_.erase(it);
        }

        SaveItemsLocked();
        if (display_message != nullptr) {
            *display_message = message.empty() ? payload_message : message;
        }
        return true;
    }
    return false;
}

bool ScheduleService::EnsureReady() {
    if (!initialized_ || storage_ == nullptr || cron_service_ == nullptr) {
        return false;
    }
    if (!storage_->IsMounted() && !storage_->Mount()) {
        return false;
    }
    if (!items_loaded_) {
        LoadItemsLocked();
    }
    if (!startup_cleanup_done_) {
        const int64_t now = static_cast<int64_t>(time(nullptr));
        if (now >= kClockReadyThreshold) {
            if (!MigrateLegacyClockSkewLocked()) {
                return false;
            }
            if (!PruneExpiredOneShotItemsLocked()) {
                return false;
            }
            startup_cleanup_done_ = true;
        }
    }
    return true;
}

bool ScheduleService::LoadItemsLocked() {
    items_.clear();
    items_loaded_ = true;

    std::string content = storage_->ReadFile(kSchedulePath);
    if (Trim(content).empty()) {
        storage_->WriteFile(kSchedulePath, "{\n  \"items\": []\n}\n");
        return true;
    }

    cJSON* root = cJSON_Parse(content.c_str());
    if (root == nullptr) {
        ESP_LOGW(kTag, "Invalid schedule json, recreate it");
        storage_->WriteFile(kSchedulePath, "{\n  \"items\": []\n}\n");
        return true;
    }

    cJSON* items = cJSON_GetObjectItemCaseSensitive(root, "items");
    if (!cJSON_IsArray(items)) {
        cJSON_Delete(root);
        storage_->WriteFile(kSchedulePath, "{\n  \"items\": []\n}\n");
        return true;
    }

    const int count = cJSON_GetArraySize(items);
    for (int i = 0; i < count; ++i) {
        cJSON* entry = cJSON_GetArrayItem(items, i);
        if (!cJSON_IsObject(entry)) {
            continue;
        }

        ScheduleItem item;
        item.id = JsonString(cJSON_GetObjectItemCaseSensitive(entry, "id"));
        item.type = JsonString(cJSON_GetObjectItemCaseSensitive(entry, "type"));
        item.title = JsonString(cJSON_GetObjectItemCaseSensitive(entry, "title"));
        item.message = JsonString(cJSON_GetObjectItemCaseSensitive(entry, "message"));
        item.spoken_message = JsonString(cJSON_GetObjectItemCaseSensitive(entry, "spoken_message"));
        item.time_hhmm = JsonString(cJSON_GetObjectItemCaseSensitive(entry, "time_hhmm"));
        item.repeat_rule = NormalizeRepeatRule(JsonString(cJSON_GetObjectItemCaseSensitive(entry, "repeat_rule")));
        item.at_epoch = JsonInt64(cJSON_GetObjectItemCaseSensitive(entry, "at_epoch"), 0);
        item.weekday = static_cast<int>(JsonInt64(cJSON_GetObjectItemCaseSensitive(entry, "weekday"), -1));
        item.created_epoch = JsonInt64(cJSON_GetObjectItemCaseSensitive(entry, "created_epoch"), 0);
        item.duration_s = JsonInt64(cJSON_GetObjectItemCaseSensitive(entry, "duration_s"), 0);
        item.created_by = JsonString(cJSON_GetObjectItemCaseSensitive(entry, "created_by"));
        item.enabled = JsonBool(cJSON_GetObjectItemCaseSensitive(entry, "enabled"), true);
        item.last_trigger_epoch = JsonInt64(cJSON_GetObjectItemCaseSensitive(entry, "last_trigger_epoch"), 0);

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
    ESP_LOGI(kTag, "Loaded %u schedule item(s)", static_cast<unsigned>(items_.size()));
    return true;
}

bool ScheduleService::SaveItemsLocked() {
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
        cJSON_AddNumberToObject(entry, "created_epoch", static_cast<double>(item.created_epoch));
        cJSON_AddNumberToObject(entry, "duration_s", static_cast<double>(item.duration_s));
        cJSON_AddStringToObject(entry, "created_by", item.created_by.c_str());
        cJSON_AddBoolToObject(entry, "enabled", item.enabled);
        cJSON_AddNumberToObject(entry, "last_trigger_epoch", static_cast<double>(item.last_trigger_epoch));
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
    return storage_->WriteFile(kSchedulePath, content);
}

bool ScheduleService::MigrateLegacyClockSkewLocked() {
    const int64_t now = static_cast<int64_t>(time(nullptr));
    if (now < kClockReadyThreshold) {
        return true;
    }

    bool changed = false;
    for (auto it = items_.begin(); it != items_.end();) {
        auto& item = *it;
        if (item.created_epoch <= now + kFutureCreatedToleranceSeconds) {
            ++it;
            continue;
        }

        const int64_t old_created_epoch = item.created_epoch;
        const int64_t old_at_epoch = item.at_epoch;
        const int64_t old_last_trigger_epoch = item.last_trigger_epoch;

        item.created_epoch -= kLegacyEpochOffsetSeconds;
        if (item.at_epoch > 0) {
            item.at_epoch -= kLegacyEpochOffsetSeconds;
        }
        if (item.last_trigger_epoch > now + kFutureCreatedToleranceSeconds) {
            item.last_trigger_epoch -= kLegacyEpochOffsetSeconds;
        }

        ESP_LOGW(kTag,
                 "Migrating legacy skewed schedule item id=%s type=%s created_epoch=%lld->%lld at_epoch=%lld->%lld last_trigger=%lld->%lld",
                 item.id.c_str(),
                 item.type.c_str(),
                 static_cast<long long>(old_created_epoch),
                 static_cast<long long>(item.created_epoch),
                 static_cast<long long>(old_at_epoch),
                 static_cast<long long>(item.at_epoch),
                 static_cast<long long>(old_last_trigger_epoch),
                 static_cast<long long>(item.last_trigger_epoch));

        RemoveCronJobsLocked(item);
        item.cron_job_ids.clear();
        if (item.repeat_rule == "once" && item.at_epoch > 0 && item.at_epoch <= now) {
            ESP_LOGI(kTag,
                     "Dropping migrated one-shot item already expired id=%s type=%s at_epoch=%lld now=%lld",
                     item.id.c_str(),
                     item.type.c_str(),
                     static_cast<long long>(item.at_epoch),
                     static_cast<long long>(now));
            it = items_.erase(it);
            changed = true;
            continue;
        }
        if (!RebuildCronJobsLocked(item)) {
            ESP_LOGW(kTag,
                     "Failed to rebuild migrated schedule item id=%s type=%s repeat=%s at_epoch=%lld now=%lld",
                     item.id.c_str(),
                     item.type.c_str(),
                     item.repeat_rule.c_str(),
                     static_cast<long long>(item.at_epoch),
                     static_cast<long long>(now));
            return false;
        }
        changed = true;
        ++it;
    }

    if (!changed) {
        return true;
    }

    return SaveItemsLocked();
}

bool ScheduleService::PruneExpiredOneShotItemsLocked() {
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

        ESP_LOGI(kTag, "Pruning expired startup item id=%s type=%s at_epoch=%lld",
                 it->id.c_str(),
                 it->type.c_str(),
                 static_cast<long long>(it->at_epoch));
        RemoveCronJobsLocked(*it);
        it = items_.erase(it);
        changed = true;
    }

    if (!changed) {
        return true;
    }
    return SaveItemsLocked();
}

bool ScheduleService::RebuildCronJobsLocked(ScheduleItem& item) {
    if (!item.cron_job_ids.empty()) {
        RemoveCronJobsLocked(item);
    }

    std::string kind;
    std::string schedule_time;
    int64_t at_epoch = 0;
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

    const std::string cron_id = cron_service_->AddJob(
        item.title,
        kind,
        0,
        at_epoch,
        BuildCronPayload(item),
        schedule_time,
        weekday);
    if (cron_id.empty()) {
        ESP_LOGW(kTag,
                 "Failed to rebuild cron job for item id=%s type=%s repeat=%s at_epoch=%lld schedule_time=%s now=%lld",
                 item.id.c_str(),
                 item.type.c_str(),
                 item.repeat_rule.c_str(),
                 static_cast<long long>(at_epoch),
                 schedule_time.c_str(),
                 static_cast<long long>(time(nullptr)));
        return false;
    }
    item.cron_job_ids = {cron_id};
    return true;
}

bool ScheduleService::RemoveCronJobsLocked(const ScheduleItem& item) {
    bool ok = true;
    for (const auto& cron_id : item.cron_job_ids) {
        if (!cron_id.empty() && !cron_service_->RemoveJob(cron_id)) {
            ok = false;
        }
    }
    return ok;
}

std::string ScheduleService::UpsertItemLocked(ScheduleItem item) {
    if (!EnsureReady()) {
        return {};
    }

    if (item.id.empty()) {
        item.id = GenerateId();
    }

    auto it = std::find_if(items_.begin(), items_.end(), [&item](const ScheduleItem& existing) {
        return existing.id == item.id;
    });

    const bool has_existing = it != items_.end();
    ScheduleItem previous;
    if (has_existing) {
        previous = *it;
        item.last_trigger_epoch = previous.last_trigger_epoch;
    }

    ScheduleItem candidate = item;
    if (has_existing) {
        RemoveCronJobsLocked(previous);
        if (!RebuildCronJobsLocked(candidate)) {
            ScheduleItem restored = previous;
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
            return {};
        }
        items_.push_back(candidate);
        it = std::prev(items_.end());
    }

    if (!SaveItemsLocked()) {
        RemoveCronJobsLocked(*it);
        if (has_existing) {
            ScheduleItem restored = previous;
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

    ESP_LOGI(kTag, "Upsert schedule item id=%s type=%s repeat=%s",
             it->id.c_str(),
             it->type.c_str(),
             it->repeat_rule.c_str());
    return it->id;
}

std::string ScheduleService::BuildCronPayload(const ScheduleItem& item) const {
    return std::string(kCronPayloadPrefix) + item.id + "::" + BuildDisplayMessage(item);
}

std::string ScheduleService::BuildDisplayMessage(const ScheduleItem& item) {
    if (!item.spoken_message.empty()) {
        return item.spoken_message;
    }
    if (item.title.empty()) {
        return item.message;
    }
    if (item.message.empty()) {
        return item.title;
    }
    return item.title + "：" + item.message;
}

bool ScheduleService::IsValidTime(const std::string& time_hhmm) {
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

bool ScheduleService::IsValidWeekday(int weekday) {
    return weekday >= 0 && weekday <= 6;
}

bool ScheduleService::ParseCronPayload(const std::string& payload, std::string* item_id, std::string* display_message) {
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
