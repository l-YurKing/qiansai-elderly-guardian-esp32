#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

struct CronJob {
    std::string id;
    std::string name;
    std::string kind;
    int interval_s;
    int64_t at_epoch;
    int weekday = -1;
    std::string schedule_time;
    std::string message;
    bool enabled;
};

class CronService {
public:
    void Start(const std::string& cron_json_path = "/sdcard/cron.json");
    void Stop();

    std::string AddJob(const std::string& name, const std::string& kind,
                       int interval_s, int64_t at_epoch,
                       const std::string& message,
                       const std::string& schedule_time = "",
                       int weekday = -1);
    bool RemoveJob(const std::string& job_id);
    bool ClearAll();
    std::string ListJobs();

    void SetCallback(std::function<void(const std::string&)> on_trigger);

private:
    struct RuntimeJob {
        CronJob job;
        int64_t last_run = 0;
        int64_t next_run = 0;
        bool delete_after_run = false;
        bool needs_startup_revalidation = false;
    };

    static void CronTaskMain(void* arg);

    void ProcessDueJobs();
    void SaveJobs();
    void LoadJobs();
    std::string BuildJobsJsonLocked() const;
    int GetSleepIntervalMs();

    std::string GenerateId() const;
    int64_t GetNowEpoch() const;
    int64_t ComputeInitialNextRun(const CronJob& job) const;
    int64_t ComputeNextDailyRun(const std::string& schedule_time, int64_t now_epoch) const;
    int64_t ComputeNextWeeklyRun(const std::string& schedule_time, int weekday, int64_t now_epoch) const;

    std::string cron_json_path_ = "/sdcard/cron.json";
    std::function<void(const std::string&)> on_trigger_;
    std::vector<RuntimeJob> jobs_;
    std::mutex mutex_;
    TaskHandle_t task_handle_ = nullptr;
    bool running_ = false;
};
