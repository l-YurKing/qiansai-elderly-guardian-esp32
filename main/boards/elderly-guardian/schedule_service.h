#pragma once

#include "cron_service.h"
#include "tf_storage.h"

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

struct ScheduleItem {
    std::string id;
    std::string type;
    std::string title;
    std::string message;
    std::string spoken_message;
    std::string time_hhmm;
    std::string repeat_rule;
    int64_t at_epoch = 0;
    int weekday = -1;
    int64_t created_epoch = 0;
    int64_t duration_s = 0;
    std::string created_by;
    bool enabled = true;
    int64_t last_trigger_epoch = 0;
    std::vector<std::string> cron_job_ids;
};

class ScheduleService {
public:
    void Initialize(TfStorage* storage, CronService* cron_service);
    bool RunStartupCleanup();

    std::string StartCountdown(const std::string& item_id,
                               const std::string& title,
                               const std::string& message,
                               const std::string& spoken_message,
                               int64_t delay_s,
                               const std::string& created_by);

    std::string UpsertAlarm(const std::string& item_id,
                            const std::string& title,
                            const std::string& message,
                            const std::string& spoken_message,
                            const std::string& time_hhmm,
                            const std::string& repeat_rule,
                            int64_t at_epoch,
                            int weekday,
                            const std::string& created_by);

    bool RemoveItem(const std::string& item_id);
    bool ClearAll();
    std::string ListItems();
    bool HandleCronTrigger(const std::string& payload, std::string* display_message);

private:
    bool EnsureReady();
    bool LoadItemsLocked();
    bool SaveItemsLocked();
    bool MigrateLegacyClockSkewLocked();
    bool PruneExpiredOneShotItemsLocked();
    bool RebuildCronJobsLocked(ScheduleItem& item);
    bool RemoveCronJobsLocked(const ScheduleItem& item);
    std::string UpsertItemLocked(ScheduleItem item);
    std::string BuildCronPayload(const ScheduleItem& item) const;
    static std::string BuildDisplayMessage(const ScheduleItem& item);
    static bool IsValidTime(const std::string& time_hhmm);
    static bool IsValidWeekday(int weekday);
    static bool ParseCronPayload(const std::string& payload, std::string* item_id, std::string* display_message);

    TfStorage* storage_ = nullptr;
    CronService* cron_service_ = nullptr;
    bool initialized_ = false;
    bool items_loaded_ = false;
    bool startup_cleanup_done_ = false;
    std::vector<ScheduleItem> items_;
    mutable std::mutex mutex_;
};
