#pragma once

#include "cron_service.h"
#include "tf_storage.h"

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

struct CareItem {
    std::string id;
    std::string type;
    std::string title;
    std::string message;
    std::string spoken_message;
    std::string time_hhmm;
    std::string repeat_rule;
    int64_t at_epoch = 0;
    int weekday = -1;
    std::string medicine_name;
    std::string dosage;
    std::string notes;
    std::string created_by;
    bool enabled = true;
    int64_t last_trigger_epoch = 0;
    int64_t last_ack_epoch = 0;
    std::string last_ack_status;
    std::string last_ack_note;
    std::vector<std::string> cron_job_ids;
};

class CareService {
public:
    void Initialize(TfStorage* storage, CronService* cron_service);
    bool RunStartupCleanup();

    std::string UpsertMedication(const std::string& item_id,
                                 const std::string& title,
                                 const std::string& medicine_name,
                                 const std::string& dosage,
                                 const std::string& time_hhmm,
                                 const std::string& repeat_rule,
                                 int64_t at_epoch,
                                 int weekday,
                                 const std::string& notes,
                                 const std::string& spoken_message,
                                 const std::string& created_by);

    std::string UpsertReminder(const std::string& item_id,
                               const std::string& title,
                               const std::string& message,
                               const std::string& time_hhmm,
                               const std::string& repeat_rule,
                               int64_t at_epoch,
                               int weekday,
                               const std::string& notes,
                               const std::string& spoken_message,
                               const std::string& created_by);

    bool RemoveItem(const std::string& item_id);
    bool ClearAll();
    bool AckItem(const std::string& item_id, const std::string& status, const std::string& note);
    std::string ListItems();

    bool HandleCronTrigger(const std::string& payload, std::string* display_message);

private:
    bool EnsureReady();
    bool LoadItemsLocked();
    bool SaveItemsLocked();
    bool PruneExpiredOneShotItemsLocked();
    bool RebuildCronJobsLocked(CareItem& item);
    bool RemoveCronJobsLocked(const CareItem& item);
    bool VerifySavedItemLocked(const CareItem& item) const;
    bool VerifyMedicationSummaryLocked(const CareItem& item) const;
    bool VerifyCronJobsLocked(const CareItem& item) const;
    std::string UpsertItemLocked(CareItem item);
    std::string BuildCronPayload(const CareItem& item) const;
    static std::string BuildDisplayMessage(const CareItem& item);
    bool SyncMedicationSummaryLocked() const;

    static bool IsValidTime(const std::string& time_hhmm);
    static bool IsValidWeekday(int weekday);
    static bool ParseCronPayload(const std::string& payload, std::string* item_id, std::string* display_message);

    TfStorage* storage_ = nullptr;
    CronService* cron_service_ = nullptr;
    bool initialized_ = false;
    bool items_loaded_ = false;
    bool startup_cleanup_done_ = false;
    std::vector<CareItem> items_;
    mutable std::mutex mutex_;
};
