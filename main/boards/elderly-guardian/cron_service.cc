#include "cron_service.h"
#include "shared_spi_access_guard.h"

#include <cJSON.h>
#include <esp_log.h>
#include <esp_random.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include <ctime>
#include <mutex>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

constexpr const char* kTag = "CronService";
constexpr int kMaxJobs = 16;
constexpr int kMinCheckIntervalMs = 1000;
constexpr int kMaxCheckIntervalMs = 10000;
constexpr int kClockReadyThreshold = 1000000000;

bool KindRequiresWallClock(const std::string& kind, int64_t at_epoch) {
    if (kind == "daily" || kind == "weekly") {
        return true;
    }
    return kind == "at" && at_epoch >= kClockReadyThreshold;
}

bool IsValidWeekday(int weekday) {
    return weekday >= 0 && weekday <= 6;
}

std::string ReadAll(const std::string& path) {
    SharedSpiAccessGuard guard;

    FILE* file = fopen(path.c_str(), "rb");
    if (file == nullptr) {
        return {};
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return {};
    }
    long size = ftell(file);
    if (size < 0) {
        fclose(file);
        return {};
    }
    rewind(file);
    std::string content;
    content.resize(static_cast<size_t>(size));
    if (size > 0) {
        const size_t read = fread(content.data(), 1, static_cast<size_t>(size), file);
        if (read != static_cast<size_t>(size)) {
            fclose(file);
            return {};
        }
    }
    fclose(file);
    return content;
}

bool WriteAll(const std::string& path, const std::string& content) {
    SharedSpiAccessGuard guard;

    const std::string temp_path = path + ".tmp";
    FILE* file = fopen(temp_path.c_str(), "wb");
    if (file == nullptr) {
        return false;
    }
    const size_t written = fwrite(content.data(), 1, content.size(), file);
    fflush(file);
    fsync(fileno(file));
    fclose(file);
    if (written != content.size()) {
        unlink(temp_path.c_str());
        return false;
    }
    if (rename(temp_path.c_str(), path.c_str()) == 0) {
        return true;
    }

    const int rename_errno = errno;
    if ((rename_errno == EEXIST || rename_errno == ENOTEMPTY) &&
        unlink(path.c_str()) == 0 &&
        rename(temp_path.c_str(), path.c_str()) == 0) {
        return true;
    }

    unlink(temp_path.c_str());
    return false;
}

}  // namespace

void CronService::Start(const std::string& cron_json_path) {
    Stop();

    cron_json_path_ = cron_json_path;
    LoadJobs();
    running_ = true;
    xTaskCreate(&CronService::CronTaskMain, "cron_service", 6 * 1024, this, 5, &task_handle_);
}

void CronService::Stop() {
    running_ = false;
    if (task_handle_ != nullptr) {
        TaskHandle_t handle = task_handle_;
        task_handle_ = nullptr;
        vTaskDelete(handle);
    }
}

std::string CronService::AddJob(const std::string& name, const std::string& kind,
                                int interval_s, int64_t at_epoch,
                                const std::string& message,
                                const std::string& schedule_time,
                                int weekday) {
    RuntimeJob runtime_job = {};
    runtime_job.job.id = GenerateId();
    runtime_job.job.name = name;
    runtime_job.job.kind = kind;
    runtime_job.job.interval_s = interval_s;
    runtime_job.job.at_epoch = at_epoch;
    runtime_job.job.weekday = weekday;
    runtime_job.job.schedule_time = schedule_time;
    runtime_job.job.message = message;
    runtime_job.job.enabled = true;
    runtime_job.delete_after_run = kind == "at";

    if (kind == "every" && interval_s <= 0) {
        return {};
    }
    if (kind == "at" && at_epoch <= 0) {
        return {};
    }
    if (kind == "at" && at_epoch <= GetNowEpoch()) {
        return {};
    }
    if (kind == "daily" && schedule_time.empty()) {
        return {};
    }
    if (kind == "weekly" && (schedule_time.empty() || !IsValidWeekday(weekday))) {
        return {};
    }

    runtime_job.next_run = ComputeInitialNextRun(runtime_job.job);
    if (runtime_job.next_run <= 0) {
        return {};
    }
    runtime_job.needs_startup_revalidation = false;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (jobs_.size() >= static_cast<size_t>(kMaxJobs)) {
            return {};
        }
        jobs_.push_back(runtime_job);
    }

    SaveJobs();
    return runtime_job.job.id;
}

bool CronService::RemoveJob(const std::string& job_id) {
    bool removed = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = jobs_.begin(); it != jobs_.end(); ++it) {
            if (it->job.id == job_id) {
                jobs_.erase(it);
                removed = true;
                break;
            }
        }
    }

    if (removed) {
        SaveJobs();
    }
    return removed;
}

bool CronService::ClearAll() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        jobs_.clear();
    }
    SaveJobs();
    return true;
}

std::string CronService::ListJobs() {
    cJSON* root = cJSON_CreateObject();
    cJSON* jobs = cJSON_CreateArray();
    cJSON_AddItemToObject(root, "jobs", jobs);

    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& runtime_job : jobs_) {
            cJSON* item = cJSON_CreateObject();
            cJSON_AddStringToObject(item, "id", runtime_job.job.id.c_str());
            cJSON_AddStringToObject(item, "name", runtime_job.job.name.c_str());
            cJSON_AddStringToObject(item, "kind", runtime_job.job.kind.c_str());
            cJSON_AddNumberToObject(item, "interval_s", runtime_job.job.interval_s);
            cJSON_AddNumberToObject(item, "at_epoch", static_cast<double>(runtime_job.job.at_epoch));
            cJSON_AddNumberToObject(item, "weekday", runtime_job.job.weekday);
            cJSON_AddStringToObject(item, "schedule_time", runtime_job.job.schedule_time.c_str());
            cJSON_AddStringToObject(item, "message", runtime_job.job.message.c_str());
            cJSON_AddBoolToObject(item, "enabled", runtime_job.job.enabled);
            cJSON_AddNumberToObject(item, "last_run", static_cast<double>(runtime_job.last_run));
            cJSON_AddNumberToObject(item, "next_run", static_cast<double>(runtime_job.next_run));
            cJSON_AddItemToArray(jobs, item);
        }
    }

    char* json = cJSON_Print(root);
    std::string result = json != nullptr ? json : "{\"jobs\":[]}";
    cJSON_free(json);
    cJSON_Delete(root);
    return result;
}

void CronService::SetCallback(std::function<void(const std::string&)> on_trigger) {
    on_trigger_ = std::move(on_trigger);
}

void CronService::CronTaskMain(void* arg) {
    auto* service = static_cast<CronService*>(arg);
    while (service->running_) {
        service->ProcessDueJobs();
        vTaskDelay(pdMS_TO_TICKS(service->GetSleepIntervalMs()));
    }
    vTaskDelete(nullptr);
}

void CronService::ProcessDueJobs() {
    std::vector<std::string> triggered_messages;
    bool changed = false;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        const int64_t now = GetNowEpoch();
        const bool clock_ready = now >= kClockReadyThreshold;

        for (auto it = jobs_.begin(); it != jobs_.end();) {
            const bool requires_wall_clock =
                KindRequiresWallClock(it->job.kind, it->job.at_epoch);
            if (requires_wall_clock && !clock_ready) {
                ++it;
                continue;
            }

            if (it->needs_startup_revalidation) {
                if (it->job.kind == "at") {
                    if (it->job.at_epoch <= now) {
                        ESP_LOGI(kTag, "Dropping expired startup one-shot job id=%s at_epoch=%ld",
                                 it->job.id.c_str(),
                                 static_cast<long>(it->job.at_epoch));
                        it = jobs_.erase(it);
                        changed = true;
                        continue;
                    }
                    it->next_run = it->job.at_epoch;
                } else if (it->job.kind == "daily") {
                    it->next_run = ComputeNextDailyRun(it->job.schedule_time, now);
                } else if (it->job.kind == "weekly") {
                    it->next_run = ComputeNextWeeklyRun(it->job.schedule_time, it->job.weekday, now);
                } else if (it->job.kind == "every") {
                    it->next_run = it->job.interval_s > 0 ? now + it->job.interval_s : 0;
                }
                it->needs_startup_revalidation = false;
                if (it->next_run <= 0) {
                    ESP_LOGW(kTag, "Dropping invalid startup job id=%s kind=%s after revalidation",
                             it->job.id.c_str(),
                             it->job.kind.c_str());
                    it = jobs_.erase(it);
                    changed = true;
                    continue;
                }
                changed = true;
                ++it;
                continue;
            }

            if (!it->job.enabled || it->next_run <= 0 || it->next_run > now) {
                ++it;
                continue;
            }

            triggered_messages.push_back(it->job.message);
            it->last_run = now;
            changed = true;

            if (it->job.kind == "every") {
                it->next_run = now + it->job.interval_s;
                ++it;
                continue;
            }
            if (it->job.kind == "daily") {
                it->next_run = ComputeNextDailyRun(it->job.schedule_time, now + 1);
                ++it;
                continue;
            }
            if (it->job.kind == "weekly") {
                it->next_run = ComputeNextWeeklyRun(it->job.schedule_time, it->job.weekday, now + 1);
                ++it;
                continue;
            }

            it = jobs_.erase(it);
        }
    }

    if (changed) {
        SaveJobs();
    }

    for (const auto& message : triggered_messages) {
        if (on_trigger_) {
            on_trigger_(message);
        }
    }
}

void CronService::SaveJobs() {
    const std::string json = [this]() {
        std::lock_guard<std::mutex> lock(mutex_);
        return BuildJobsJsonLocked();
    }();
    if (!WriteAll(cron_json_path_, json)) {
        ESP_LOGW(kTag, "Failed to save cron jobs to %s", cron_json_path_.c_str());
    } else {
        ESP_LOGI(kTag, "Saved cron jobs to %s", cron_json_path_.c_str());
    }
}

void CronService::LoadJobs() {
    const std::string content = ReadAll(cron_json_path_);
    if (content.empty()) {
        return;
    }

    cJSON* root = cJSON_Parse(content.c_str());
    if (root == nullptr) {
        ESP_LOGW(kTag, "Invalid cron json");
        return;
    }

    cJSON* jobs = cJSON_GetObjectItemCaseSensitive(root, "jobs");
    if (!cJSON_IsArray(jobs)) {
        cJSON_Delete(root);
        return;
    }

    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        jobs_.clear();
        const int64_t now = GetNowEpoch();
        const bool clock_ready = now >= kClockReadyThreshold;
        const int count = cJSON_GetArraySize(jobs);
        for (int i = 0; i < count && static_cast<int>(jobs_.size()) < kMaxJobs; ++i) {
            cJSON* item = cJSON_GetArrayItem(jobs, i);
            if (!cJSON_IsObject(item)) {
                continue;
            }

            RuntimeJob runtime_job = {};
            cJSON* id = cJSON_GetObjectItemCaseSensitive(item, "id");
            cJSON* name = cJSON_GetObjectItemCaseSensitive(item, "name");
            cJSON* kind = cJSON_GetObjectItemCaseSensitive(item, "kind");
            cJSON* interval_s = cJSON_GetObjectItemCaseSensitive(item, "interval_s");
            cJSON* at_epoch = cJSON_GetObjectItemCaseSensitive(item, "at_epoch");
            cJSON* weekday = cJSON_GetObjectItemCaseSensitive(item, "weekday");
            cJSON* schedule_time = cJSON_GetObjectItemCaseSensitive(item, "schedule_time");
            cJSON* message = cJSON_GetObjectItemCaseSensitive(item, "message");
            cJSON* enabled = cJSON_GetObjectItemCaseSensitive(item, "enabled");
            cJSON* last_run = cJSON_GetObjectItemCaseSensitive(item, "last_run");
            cJSON* next_run = cJSON_GetObjectItemCaseSensitive(item, "next_run");

            if (!cJSON_IsString(id) || !cJSON_IsString(name) || !cJSON_IsString(kind) || !cJSON_IsString(message)) {
                continue;
            }

            runtime_job.job.id = id->valuestring;
            runtime_job.job.name = name->valuestring;
            runtime_job.job.kind = kind->valuestring;
            runtime_job.job.interval_s = cJSON_IsNumber(interval_s) ? interval_s->valueint : 0;
            runtime_job.job.at_epoch = cJSON_IsNumber(at_epoch) ? static_cast<int64_t>(at_epoch->valuedouble) : 0;
            runtime_job.job.weekday = cJSON_IsNumber(weekday) ? weekday->valueint : -1;
            runtime_job.job.schedule_time = cJSON_IsString(schedule_time) ? schedule_time->valuestring : "";
            runtime_job.job.message = message->valuestring;
            runtime_job.job.enabled = !cJSON_IsBool(enabled) || cJSON_IsTrue(enabled);
            runtime_job.last_run = cJSON_IsNumber(last_run) ? static_cast<int64_t>(last_run->valuedouble) : 0;
            runtime_job.delete_after_run = runtime_job.job.kind == "at";
            const int64_t persisted_next_run =
                cJSON_IsNumber(next_run) ? static_cast<int64_t>(next_run->valuedouble) : 0;

            if (runtime_job.job.kind == "at") {
                runtime_job.next_run = runtime_job.job.at_epoch;
                if (runtime_job.job.at_epoch >= kClockReadyThreshold && !clock_ready) {
                    runtime_job.needs_startup_revalidation = true;
                } else if (runtime_job.job.at_epoch <= now) {
                    ESP_LOGI(kTag, "Pruned expired one-shot job on load id=%s at_epoch=%ld",
                             runtime_job.job.id.c_str(),
                             static_cast<long>(runtime_job.job.at_epoch));
                    changed = true;
                    continue;
                }
            } else if (runtime_job.job.kind == "daily" || runtime_job.job.kind == "weekly") {
                if (!clock_ready) {
                    runtime_job.next_run = 0;
                    runtime_job.needs_startup_revalidation = true;
                    changed = true;
                } else {
                    runtime_job.next_run = ComputeInitialNextRun(runtime_job.job);
                    if (runtime_job.next_run != persisted_next_run) {
                        changed = true;
                    }
                }
            } else {
                runtime_job.next_run = persisted_next_run > 0
                    ? persisted_next_run
                    : ComputeInitialNextRun(runtime_job.job);
                if (runtime_job.job.kind == "every" &&
                    runtime_job.job.interval_s > 0 &&
                    runtime_job.next_run <= now) {
                    runtime_job.next_run = now + runtime_job.job.interval_s;
                    changed = true;
                }
            }

            if (runtime_job.needs_startup_revalidation || runtime_job.next_run > 0) {
                jobs_.push_back(runtime_job);
            }
        }
    }

    ESP_LOGI(kTag, "Loaded %u cron job(s) from %s",
             static_cast<unsigned>(jobs_.size()), cron_json_path_.c_str());
    cJSON_Delete(root);
    if (changed) {
        SaveJobs();
    }
}

std::string CronService::BuildJobsJsonLocked() const {
    cJSON* root = cJSON_CreateObject();
    cJSON* jobs = cJSON_CreateArray();
    cJSON_AddItemToObject(root, "jobs", jobs);

    for (const auto& runtime_job : jobs_) {
        cJSON* item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "id", runtime_job.job.id.c_str());
        cJSON_AddStringToObject(item, "name", runtime_job.job.name.c_str());
        cJSON_AddStringToObject(item, "kind", runtime_job.job.kind.c_str());
        cJSON_AddNumberToObject(item, "interval_s", runtime_job.job.interval_s);
        cJSON_AddNumberToObject(item, "at_epoch", static_cast<double>(runtime_job.job.at_epoch));
        cJSON_AddNumberToObject(item, "weekday", runtime_job.job.weekday);
        cJSON_AddStringToObject(item, "schedule_time", runtime_job.job.schedule_time.c_str());
        cJSON_AddStringToObject(item, "message", runtime_job.job.message.c_str());
        cJSON_AddBoolToObject(item, "enabled", runtime_job.job.enabled);
        cJSON_AddNumberToObject(item, "last_run", static_cast<double>(runtime_job.last_run));
        cJSON_AddNumberToObject(item, "next_run", static_cast<double>(runtime_job.next_run));
        cJSON_AddItemToArray(jobs, item);
    }

    char* json = cJSON_Print(root);
    std::string result = json != nullptr ? json : "{\n  \"jobs\": []\n}\n";
    cJSON_free(json);
    cJSON_Delete(root);
    return result;
}

std::string CronService::GenerateId() const {
    char buffer[9] = {};
    snprintf(buffer, sizeof(buffer), "%08x", static_cast<unsigned>(esp_random()));
    return buffer;
}

int CronService::GetSleepIntervalMs() {
    std::lock_guard<std::mutex> lock(mutex_);
    const int64_t now = GetNowEpoch();
    const bool clock_ready = now >= kClockReadyThreshold;
    int64_t next_run = 0;

    for (const auto& runtime_job : jobs_) {
        const bool requires_wall_clock =
            runtime_job.job.kind == "at" && runtime_job.job.at_epoch >= kClockReadyThreshold;
        if (requires_wall_clock && !clock_ready) {
            continue;
        }
        if (!runtime_job.job.enabled || runtime_job.next_run <= 0) {
            continue;
        }
        if (next_run == 0 || runtime_job.next_run < next_run) {
            next_run = runtime_job.next_run;
        }
    }

    if (next_run <= 0) {
        return kMaxCheckIntervalMs;
    }

    const int64_t delay_ms = (next_run - now) * 1000;
    if (delay_ms <= kMinCheckIntervalMs) {
        return kMinCheckIntervalMs;
    }
    if (delay_ms >= kMaxCheckIntervalMs) {
        return kMaxCheckIntervalMs;
    }
    return static_cast<int>(delay_ms);
}

int64_t CronService::GetNowEpoch() const {
    return static_cast<int64_t>(time(nullptr));
}

int64_t CronService::ComputeInitialNextRun(const CronJob& job) const {
    const int64_t now = GetNowEpoch();
    if (job.kind == "every") {
        return job.interval_s > 0 ? now + job.interval_s : 0;
    }
    if (job.kind == "daily") {
        return ComputeNextDailyRun(job.schedule_time, now);
    }
    if (job.kind == "weekly") {
        return ComputeNextWeeklyRun(job.schedule_time, job.weekday, now);
    }
    if (job.kind == "at") {
        return job.at_epoch > now ? job.at_epoch : 0;
    }
    return 0;
}

int64_t CronService::ComputeNextDailyRun(const std::string& schedule_time, int64_t now_epoch) const {
    if (schedule_time.size() != 5 || schedule_time[2] != ':') {
        return 0;
    }

    const int hour = std::atoi(schedule_time.substr(0, 2).c_str());
    const int minute = std::atoi(schedule_time.substr(3, 2).c_str());
    if (hour < 0 || hour > 23 || minute < 0 || minute > 59) {
        return 0;
    }

    time_t now_time = static_cast<time_t>(now_epoch);
    std::tm tm_local = {};
    localtime_r(&now_time, &tm_local);
    tm_local.tm_hour = hour;
    tm_local.tm_min = minute;
    tm_local.tm_sec = 0;
    time_t candidate = mktime(&tm_local);
    if (candidate <= now_time) {
        candidate += 24 * 60 * 60;
    }
    return static_cast<int64_t>(candidate);
}

int64_t CronService::ComputeNextWeeklyRun(const std::string& schedule_time, int weekday, int64_t now_epoch) const {
    if (!IsValidWeekday(weekday) || schedule_time.size() != 5 || schedule_time[2] != ':') {
        return 0;
    }

    const int hour = std::atoi(schedule_time.substr(0, 2).c_str());
    const int minute = std::atoi(schedule_time.substr(3, 2).c_str());
    if (hour < 0 || hour > 23 || minute < 0 || minute > 59) {
        return 0;
    }

    time_t now_time = static_cast<time_t>(now_epoch);
    std::tm tm_local = {};
    localtime_r(&now_time, &tm_local);

    const int current_weekday = (tm_local.tm_wday + 6) % 7;
    int days_ahead = weekday - current_weekday;
    if (days_ahead < 0) {
        days_ahead += 7;
    }

    tm_local.tm_mday += days_ahead;
    tm_local.tm_hour = hour;
    tm_local.tm_min = minute;
    tm_local.tm_sec = 0;
    time_t candidate = mktime(&tm_local);
    if (candidate <= now_time) {
        candidate += 7 * 24 * 60 * 60;
    }
    return static_cast<int64_t>(candidate);
}
