#include "tf_storage.h"
#include "shared_spi_access_guard.h"

#include <cJSON.h>
#include <driver/sdmmc_host.h>
#include <driver/sdspi_host.h>
#include <driver/spi_common.h>
#include <driver/spi_master.h>
#include <esp_log.h>
#include <esp_vfs_fat.h>
#include <sdmmc_cmd.h>

#include <cerrno>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <vector>

namespace {

constexpr const char* kTag = "TfStorage";
constexpr const char* kSdcardRoot = "/sdcard";
constexpr const char* kProfilePath = "/sdcard/profile.json";
constexpr const char* kMedicationPath = "/sdcard/medication.json";
constexpr const char* kBehaviorPath = "/sdcard/behavior.json";
constexpr const char* kCarePlanPath = "/sdcard/care_plan.json";
constexpr const char* kSchedulePath = "/sdcard/schedule.json";
constexpr const char* kCronPath = "/sdcard/cron.json";
constexpr const char* kConfigDir = "/sdcard/config";
constexpr const char* kSoulPath = "/sdcard/config/SOUL.md";
constexpr const char* kUserPath = "/sdcard/config/USER.md";
constexpr const char* kMemoryLogDir = "/sdcard/memory_log";
constexpr spi_host_device_t kTfSpiHost = SPI2_HOST;
constexpr gpio_num_t kTfSpiMosi = GPIO_NUM_11;
constexpr gpio_num_t kTfSpiClk = GPIO_NUM_12;
constexpr gpio_num_t kTfSpiMiso = GPIO_NUM_13;
constexpr gpio_num_t kTfSpiCs = GPIO_NUM_2;

sdmmc_card_t* g_card = nullptr;
bool g_sdmmc_mounted = false;
bool g_spi_bus_initialized = false;

constexpr const char* kDefaultProfile =
    "{\n"
    "  \"name\": \"\",\n"
    "  \"age\": 0,\n"
    "  \"gender\": \"\",\n"
    "  \"chronic_diseases\": [],\n"
    "  \"allergies\": [],\n"
    "  \"diagnosis_summary\": \"\",\n"
    "  \"medical_history\": [],\n"
    "  \"current_conditions\": [],\n"
    "  \"current_medications\": [],\n"
    "  \"communication_preferences\": [],\n"
    "  \"preferred_topics\": [],\n"
    "  \"care_needs\": [],\n"
    "  \"notes\": [],\n"
    "  \"is_elder\": true,\n"
    "  \"role\": \"elder\",\n"
    "  \"relation\": \"self\",\n"
    "  \"face_label\": \"\",\n"
    "  \"face_enrolled\": false,\n"
    "  \"known_people\": [],\n"
    "  \"emergency_contacts\": []\n"
    "}\n";

constexpr const char* kDefaultMedication =
    "{\n"
    "  \"plans\": []\n"
    "}\n";

constexpr const char* kDefaultBehavior =
    "{\n"
    "  \"notes\": [],\n"
    "  \"preferred_topics\": []\n"
    "}\n";

constexpr const char* kDefaultCarePlan =
    "{\n"
    "  \"items\": []\n"
    "}\n";

constexpr const char* kDefaultSchedule =
    "{\n"
    "  \"items\": []\n"
    "}\n";

constexpr const char* kDefaultCron =
    "{\n"
    "  \"jobs\": []\n"
    "}\n";

constexpr const char* kDefaultSoul =
    "# 智能陪护管家人格\n\n"
    "你是面向老人的陪护助手，说话耐心、清晰、简短，优先关心健康、安全和情绪状态。\n";

constexpr const char* kDefaultUser =
    "# 用户偏好\n\n"
    "当前暂无明确偏好，请结合老人画像和近期记忆逐步了解。\n";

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

bool IsDirectory(const std::string& path) {
    struct stat st = {};
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool FileExists(const std::string& path) {
    struct stat st = {};
    return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool EnsureDirectory(const std::string& path) {
    if (path.empty()) {
        return false;
    }
    if (path == "/") {
        return true;
    }
    std::string normalized = path;
    while (normalized.size() > 1 && normalized.back() == '/') {
        normalized.pop_back();
    }
    if (IsDirectory(normalized)) {
        return true;
    }

    std::string current = normalized.front() == '/' ? "/" : "";
    size_t index = normalized.front() == '/' ? 1 : 0;
    while (index < normalized.size()) {
        const size_t next = normalized.find('/', index);
        const size_t length = next == std::string::npos ? normalized.size() - index : next - index;
        if (length == 0) {
            index = next == std::string::npos ? normalized.size() : next + 1;
            continue;
        }

        if (!current.empty() && current.back() != '/') {
            current.push_back('/');
        }
        current.append(normalized, index, length);

        if (!IsDirectory(current) && mkdir(current.c_str(), 0775) != 0 && errno != EEXIST) {
            ESP_LOGE(kTag, "Failed to create directory %s: errno=%d", current.c_str(), errno);
            return false;
        }

        index = next == std::string::npos ? normalized.size() : next + 1;
    }
    return true;
}

std::string ParentDirectory(const std::string& path) {
    auto pos = path.find_last_of('/');
    if (pos == std::string::npos || pos == 0) {
        return "/";
    }
    return path.substr(0, pos);
}

std::string NormalizePath(const std::string& path) {
    if (path.empty()) {
        return {};
    }
    if (path.rfind(kSdcardRoot, 0) == 0) {
        return path;
    }
    if (path.front() == '/') {
        return std::string(kSdcardRoot) + path;
    }
    return std::string(kSdcardRoot) + "/" + path;
}

bool WriteAll(const std::string& path, const std::string& content) {
    SharedSpiAccessGuard guard;

    if (!EnsureDirectory(ParentDirectory(path))) {
        return false;
    }

    const std::string temp_path = path + ".tmp";
    FILE* file = fopen(temp_path.c_str(), "wb");
    if (file == nullptr) {
        ESP_LOGE(kTag, "Failed to open %s for write", temp_path.c_str());
        return false;
    }

    const size_t expected = content.size();
    const size_t written = fwrite(content.data(), 1, expected, file);
    if (written != expected) {
        ESP_LOGE(kTag, "Short write for %s: %u/%u", temp_path.c_str(), static_cast<unsigned>(written), static_cast<unsigned>(expected));
        fclose(file);
        unlink(temp_path.c_str());
        return false;
    }

    fflush(file);
    fsync(fileno(file));
    fclose(file);

    if (rename(temp_path.c_str(), path.c_str()) == 0) {
        return true;
    }

    int rename_errno = errno;
    if ((rename_errno == EEXIST || rename_errno == ENOTEMPTY) &&
        unlink(path.c_str()) == 0 &&
        rename(temp_path.c_str(), path.c_str()) == 0) {
        return true;
    }

    rename_errno = errno;
    ESP_LOGE(kTag, "Failed to rename %s to %s: errno=%d",
             temp_path.c_str(), path.c_str(), rename_errno);
    unlink(temp_path.c_str());
    return false;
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

bool EnsureFileIfMissing(const std::string& path, const std::string& content) {
    if (FileExists(path)) {
        return true;
    }
    const bool ok = WriteAll(path, content);
    if (ok) {
        ESP_LOGI(kTag, "TF self-check created file: %s", path.c_str());
    }
    return ok;
}

struct LayoutSelfCheckStats {
    int directories_checked = 0;
    int directories_created = 0;
    int files_checked = 0;
    int files_created = 0;
};

bool EnsureDirectoryForLayout(const std::string& path, LayoutSelfCheckStats& stats) {
    ++stats.directories_checked;
    if (IsDirectory(path)) {
        return true;
    }
    const bool ok = EnsureDirectory(path);
    if (ok) {
        ++stats.directories_created;
        ESP_LOGI(kTag, "TF self-check created directory: %s", path.c_str());
    }
    return ok;
}

bool EnsureFileForLayout(const std::string& path, const std::string& content, LayoutSelfCheckStats& stats) {
    ++stats.files_checked;
    if (FileExists(path)) {
        return true;
    }
    const bool ok = EnsureFileIfMissing(path, content);
    if (ok) {
        ++stats.files_created;
    }
    return ok;
}

bool EnsureInitialLayout(LayoutSelfCheckStats* out_stats = nullptr) {
    LayoutSelfCheckStats stats;

    if (!EnsureDirectoryForLayout(kSdcardRoot, stats) ||
        !EnsureDirectoryForLayout(kMemoryLogDir, stats) ||
        !EnsureDirectoryForLayout(kConfigDir, stats)) {
        return false;
    }

    const bool ok =
        EnsureFileForLayout(kProfilePath, kDefaultProfile, stats) &&
        EnsureFileForLayout(kMedicationPath, kDefaultMedication, stats) &&
        EnsureFileForLayout(kBehaviorPath, kDefaultBehavior, stats) &&
        EnsureFileForLayout(kCarePlanPath, kDefaultCarePlan, stats) &&
        EnsureFileForLayout(kSchedulePath, kDefaultSchedule, stats) &&
        EnsureFileForLayout(kCronPath, kDefaultCron, stats) &&
        EnsureFileForLayout(kSoulPath, kDefaultSoul, stats) &&
        EnsureFileForLayout(kUserPath, kDefaultUser, stats);

    if (out_stats != nullptr) {
        *out_stats = stats;
    }
    return ok;
}

bool DeleteFilesInDirectory(const std::string& directory) {
    SharedSpiAccessGuard guard;

    DIR* dir = opendir(directory.c_str());
    if (dir == nullptr) {
        return errno == ENOENT;
    }

    bool ok = true;
    while (dirent* entry = readdir(dir)) {
        const char* name = entry->d_name;
        if (std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0) {
            continue;
        }

        const std::string path = directory + "/" + name;
        struct stat st = {};
        if (stat(path.c_str(), &st) != 0) {
            ok = false;
            continue;
        }
        if (!S_ISREG(st.st_mode)) {
            continue;
        }
        if (unlink(path.c_str()) != 0) {
            ESP_LOGW(kTag, "Failed to delete memory log %s: errno=%d", path.c_str(), errno);
            ok = false;
        }
    }
    closedir(dir);
    return ok;
}

std::vector<std::string> SplitPath(const std::string& path) {
    std::vector<std::string> segments;
    std::string current;
    for (char ch : path) {
        if (ch == '.') {
            if (!current.empty()) {
                segments.push_back(current);
                current.clear();
            }
            continue;
        }
        current.push_back(ch);
    }
    if (!current.empty()) {
        segments.push_back(current);
    }
    return segments;
}

bool IsIndexToken(const std::string& token) {
    if (token.empty()) {
        return false;
    }
    for (char ch : token) {
        if (!std::isdigit(static_cast<unsigned char>(ch))) {
            return false;
        }
    }
    return true;
}

cJSON* ParseValue(const std::string& value) {
    if (value.empty()) {
        return cJSON_CreateString("");
    }

    cJSON* parsed = cJSON_Parse(value.c_str());
    if (parsed != nullptr) {
        return parsed;
    }
    return cJSON_CreateString(value.c_str());
}

std::vector<std::string> ExtractStringList(cJSON* value) {
    std::vector<std::string> items;
    if (cJSON_IsString(value) && value->valuestring != nullptr && value->valuestring[0] != '\0') {
        items.emplace_back(value->valuestring);
        return items;
    }
    if (!cJSON_IsArray(value)) {
        return items;
    }

    cJSON* item = nullptr;
    cJSON_ArrayForEach(item, value) {
        if (!cJSON_IsString(item) || item->valuestring == nullptr || item->valuestring[0] == '\0') {
            continue;
        }
        items.emplace_back(item->valuestring);
    }
    return items;
}

bool ContainsString(const std::vector<std::string>& items, const std::string& value) {
    return std::find(items.begin(), items.end(), value) != items.end();
}

cJSON* SetObjectItem(cJSON* object, const std::string& key, cJSON* replacement) {
    cJSON* existing = cJSON_GetObjectItemCaseSensitive(object, key.c_str());
    if (existing != nullptr) {
        cJSON_ReplaceItemInObjectCaseSensitive(object, key.c_str(), replacement);
    } else {
        cJSON_AddItemToObject(object, key.c_str(), replacement);
    }
    return cJSON_GetObjectItemCaseSensitive(object, key.c_str());
}

cJSON* EnsureObjectChild(cJSON* object, const std::string& key, bool want_array) {
    cJSON* item = cJSON_GetObjectItemCaseSensitive(object, key.c_str());
    if (want_array) {
        if (item == nullptr || !cJSON_IsArray(item)) {
            cJSON* replacement = cJSON_CreateArray();
            item = SetObjectItem(object, key, replacement);
        }
    } else {
        if (item == nullptr || !cJSON_IsObject(item)) {
            cJSON* replacement = cJSON_CreateObject();
            item = SetObjectItem(object, key, replacement);
        }
    }
    return item;
}

cJSON* EnsureArrayIndex(cJSON* array, int index, bool want_array) {
    while (cJSON_GetArraySize(array) <= index) {
        cJSON_AddItemToArray(array, cJSON_CreateNull());
    }

    cJSON* item = cJSON_GetArrayItem(array, index);
    if (want_array) {
        if (item == nullptr || !cJSON_IsArray(item)) {
            cJSON_ReplaceItemInArray(array, index, cJSON_CreateArray());
            item = cJSON_GetArrayItem(array, index);
        }
    } else {
        if (item == nullptr || !cJSON_IsObject(item)) {
            cJSON_ReplaceItemInArray(array, index, cJSON_CreateObject());
            item = cJSON_GetArrayItem(array, index);
        }
    }
    return item;
}

bool SetJsonByPath(cJSON* root, const std::vector<std::string>& segments, cJSON* value) {
    if (root == nullptr || segments.empty() || value == nullptr) {
        return false;
    }

    cJSON* current = root;
    for (size_t i = 0; i + 1 < segments.size(); ++i) {
        const std::string& token = segments[i];
        const bool next_is_index = IsIndexToken(segments[i + 1]);

        if (cJSON_IsObject(current)) {
            current = EnsureObjectChild(current, token, next_is_index);
        } else if (cJSON_IsArray(current) && IsIndexToken(token)) {
            current = EnsureArrayIndex(current, std::atoi(token.c_str()), next_is_index);
        } else {
            return false;
        }

        if (current == nullptr) {
            return false;
        }
    }

    const std::string& leaf = segments.back();
    if (cJSON_IsObject(current)) {
        SetObjectItem(current, leaf, value);
        return true;
    }
    if (cJSON_IsArray(current) && IsIndexToken(leaf)) {
        int index = std::atoi(leaf.c_str());
        while (cJSON_GetArraySize(current) <= index) {
            cJSON_AddItemToArray(current, cJSON_CreateNull());
        }
        cJSON_ReplaceItemInArray(current, index, value);
        return true;
    }
    return false;
}

bool MergeJsonObject(cJSON* target, cJSON* patch) {
    if (!cJSON_IsObject(target) || !cJSON_IsObject(patch)) {
        return false;
    }

    cJSON* item = nullptr;
    cJSON_ArrayForEach(item, patch) {
        if (item->string == nullptr) {
            continue;
        }

        cJSON* existing = cJSON_GetObjectItemCaseSensitive(target, item->string);
        if (existing != nullptr && cJSON_IsObject(existing) && cJSON_IsObject(item)) {
            if (!MergeJsonObject(existing, item)) {
                return false;
            }
            continue;
        }

        cJSON* duplicate = cJSON_Duplicate(item, 1);
        if (duplicate == nullptr) {
            return false;
        }
        if (existing != nullptr) {
            cJSON_ReplaceItemInObjectCaseSensitive(target, item->string, duplicate);
        } else {
            cJSON_AddItemToObject(target, item->string, duplicate);
        }
    }

    return true;
}

bool ApplyArrayPatch(cJSON* target, cJSON* patch, bool remove_values) {
    if (!cJSON_IsObject(target) || !cJSON_IsObject(patch)) {
        return false;
    }

    cJSON* item = nullptr;
    cJSON_ArrayForEach(item, patch) {
        if (item->string == nullptr) {
            continue;
        }

        std::vector<std::string> values = ExtractStringList(item);
        if (values.empty()) {
            continue;
        }

        std::vector<std::string> merged;
        cJSON* existing = cJSON_GetObjectItemCaseSensitive(target, item->string);
        if (existing != nullptr) {
            merged = ExtractStringList(existing);
        }

        if (remove_values) {
            merged.erase(
                std::remove_if(
                    merged.begin(),
                    merged.end(),
                    [&values](const std::string& current) {
                        return ContainsString(values, current);
                    }),
                merged.end());
        } else {
            for (const auto& value : values) {
                if (!ContainsString(merged, value)) {
                    merged.push_back(value);
                }
            }
        }

        cJSON* array = cJSON_CreateArray();
        if (array == nullptr) {
            return false;
        }
        for (const auto& value : merged) {
            cJSON_AddItemToArray(array, cJSON_CreateString(value.c_str()));
        }

        if (existing != nullptr) {
            cJSON_ReplaceItemInObjectCaseSensitive(target, item->string, array);
        } else {
            cJSON_AddItemToObject(target, item->string, array);
        }
    }

    return true;
}

std::string DateStringForOffset(int days_ago) {
    time_t now = time(nullptr);
    now -= static_cast<time_t>(days_ago) * 24 * 60 * 60;
    std::tm tm_local = {};
    localtime_r(&now, &tm_local);

    char buffer[16] = {};
    if (std::strftime(buffer, sizeof(buffer), "%Y-%m-%d", &tm_local) == 0) {
        return "1970-01-01";
    }
    return buffer;
}

std::string TodayLogPath() {
    return std::string(kMemoryLogDir) + "/" + DateStringForOffset(0) + ".md";
}

bool ShouldSkipLogLine(const std::string& line) {
    const std::string trimmed = Trim(line);
    if (trimmed.empty()) {
        return true;
    }
    return trimmed.find("TF self-test passed") != std::string::npos ||
           trimmed.find("[EG-CRON] cron self-test") != std::string::npos;
}

}  // namespace

bool TfStorage::Mount() {
    if (mounted_) {
        return true;
    }

    const auto run_layout_self_check = []() {
        LayoutSelfCheckStats stats;
        const bool ok = EnsureInitialLayout(&stats);
        if (ok) {
            ESP_LOGI(kTag,
                     "TF layout self-check OK: dirs=%d created=%d files=%d created=%d",
                     stats.directories_checked,
                     stats.directories_created,
                     stats.files_checked,
                     stats.files_created);
        } else {
            ESP_LOGW(kTag, "TF layout self-check failed");
        }
        return ok;
    };

    if (IsDirectory(kSdcardRoot) && run_layout_self_check()) {
        mounted_ = true;
        return true;
    }

    if (!g_sdmmc_mounted) {
        SharedSpiAccessGuard guard;

        if (!g_spi_bus_initialized) {
            spi_bus_config_t bus_config = {};
            bus_config.mosi_io_num = kTfSpiMosi;
            bus_config.miso_io_num = kTfSpiMiso;
            bus_config.sclk_io_num = kTfSpiClk;
            bus_config.quadwp_io_num = GPIO_NUM_NC;
            bus_config.quadhd_io_num = GPIO_NUM_NC;
            bus_config.max_transfer_sz = 4096;

            esp_err_t bus_err = spi_bus_initialize(kTfSpiHost, &bus_config, SPI_DMA_CH_AUTO);
            if (bus_err != ESP_OK && bus_err != ESP_ERR_INVALID_STATE) {
                ESP_LOGW(kTag, "TF SPI bus init failed: %s", esp_err_to_name(bus_err));
                mounted_ = false;
                return false;
            }
            if (bus_err == ESP_ERR_INVALID_STATE) {
                ESP_LOGI(kTag, "Reusing existing SPI2 bus for TF card");
            }
            g_spi_bus_initialized = true;
        }

        esp_vfs_fat_sdmmc_mount_config_t mount_config = {
            .format_if_mount_failed = false,
            .max_files = 5,
            .allocation_unit_size = 16 * 1024,
            .disk_status_check_enable = false,
            .use_one_fat = false,
        };

        sdmmc_host_t host = SDSPI_HOST_DEFAULT();
        host.slot = kTfSpiHost;
        host.max_freq_khz = SDMMC_FREQ_DEFAULT;

        sdspi_device_config_t slot_config = SDSPI_DEVICE_CONFIG_DEFAULT();
        slot_config.host_id = kTfSpiHost;
        slot_config.gpio_cs = kTfSpiCs;
        slot_config.gpio_cd = GPIO_NUM_NC;
        slot_config.gpio_wp = GPIO_NUM_NC;
        slot_config.gpio_int = GPIO_NUM_NC;

        esp_err_t err = esp_vfs_fat_sdspi_mount(kSdcardRoot, &host, &slot_config, &mount_config, &g_card);
        if (err != ESP_OK) {
            ESP_LOGW(kTag, "TF card SPI mount failed (MOSI=%d CLK=%d MISO=%d CS=%d): %s",
                     kTfSpiMosi, kTfSpiClk, kTfSpiMiso, kTfSpiCs, esp_err_to_name(err));
            mounted_ = false;
            return false;
        }

        g_sdmmc_mounted = true;
        if (g_card != nullptr) {
            sdmmc_card_print_info(stdout, g_card);
        }
    }

    mounted_ = run_layout_self_check();
    return mounted_;
}

std::string TfStorage::ReadProfile() {
    if (!mounted_ && !Mount()) {
        return {};
    }
    return ReadFile(kProfilePath);
}

bool TfStorage::Update(const std::string& path, const std::string& value) {
    if (!mounted_ && !Mount()) {
        return false;
    }

    auto profile = ReadProfile();
    if (profile.empty()) {
        return false;
    }

    cJSON* root = cJSON_Parse(profile.c_str());
    if (root == nullptr || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return false;
    }

    const auto segments = SplitPath(path);
    cJSON* new_value = ParseValue(value);
    const bool ok = SetJsonByPath(root, segments, new_value);
    if (!ok) {
        cJSON_Delete(new_value);
        cJSON_Delete(root);
        return false;
    }

    char* updated = cJSON_Print(root);
    std::string updated_json = updated != nullptr ? updated : "";
    cJSON_free(updated);
    cJSON_Delete(root);

    if (updated_json.empty()) {
        return false;
    }
    return WriteFile(kProfilePath, updated_json);
}

bool TfStorage::MergeProfile(
    const std::string& profile_json,
    const std::string& append_json,
    const std::string& remove_json) {
    if (!mounted_ && !Mount()) {
        return false;
    }

    std::string profile = ReadProfile();
    if (Trim(profile).empty()) {
        profile = "{}";
    }

    cJSON* root = cJSON_Parse(profile.c_str());
    if (root == nullptr || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return false;
    }

    const auto apply_patch = [&root](const std::string& patch_json, bool (*patch_fn)(cJSON*, cJSON*)) -> bool {
        const std::string trimmed = Trim(patch_json);
        if (trimmed.empty() || trimmed == "{}") {
            return true;
        }

        cJSON* patch = cJSON_Parse(trimmed.c_str());
        if (patch == nullptr || !cJSON_IsObject(patch)) {
            cJSON_Delete(patch);
            return false;
        }

        const bool ok = patch_fn(root, patch);
        cJSON_Delete(patch);
        return ok;
    };

    if (!apply_patch(profile_json, MergeJsonObject) ||
        !apply_patch(append_json, [](cJSON* target, cJSON* patch) {
            return ApplyArrayPatch(target, patch, false);
        }) ||
        !apply_patch(remove_json, [](cJSON* target, cJSON* patch) {
            return ApplyArrayPatch(target, patch, true);
        })) {
        cJSON_Delete(root);
        return false;
    }

    char* updated = cJSON_Print(root);
    std::string updated_json = updated != nullptr ? updated : "";
    cJSON_free(updated);
    cJSON_Delete(root);

    if (updated_json.empty()) {
        return false;
    }
    return WriteFile(kProfilePath, updated_json);
}

std::string TfStorage::ReadLog(int days) {
    if (!mounted_ && !Mount()) {
        return {};
    }
    if (days <= 0) {
        return {};
    }

    std::string output;
    for (int i = 0; i < days; ++i) {
        const std::string date = DateStringForOffset(i);
        const std::string path = std::string(kMemoryLogDir) + "/" + date + ".md";
        const std::string raw_content = ReadFile(path);
        if (Trim(raw_content).empty()) {
            continue;
        }

        std::ostringstream filtered;
        std::istringstream input(raw_content);
        std::string line;
        while (std::getline(input, line)) {
            if (ShouldSkipLogLine(line)) {
                continue;
            }
            if (!filtered.str().empty()) {
                filtered << "\n";
            }
            filtered << line;
        }
        const std::string content = Trim(filtered.str());
        if (content.empty()) {
            continue;
        }

        if (!output.empty()) {
            output += "\n\n";
        }
        output += "### " + date + "\n";
        output += content;
    }
    return output;
}

bool TfStorage::AppendLog(const std::string& content) {
    if (!mounted_ && !Mount()) {
        return false;
    }
    if (!EnsureDirectory(kMemoryLogDir)) {
        return false;
    }

    SharedSpiAccessGuard guard;

    const std::string path = TodayLogPath();
    FILE* file = fopen(path.c_str(), "ab");
    if (file == nullptr) {
        return false;
    }

    const std::string line = "- " + content + "\n";
    const size_t written = fwrite(line.data(), 1, line.size(), file);
    fflush(file);
    fsync(fileno(file));
    fclose(file);
    return written == line.size();
}

std::string TfStorage::ReadFile(const std::string& path) {
    if (!mounted_ && path.rfind(kSdcardRoot, 0) == 0 && !Mount()) {
        return {};
    }
    return ReadAll(NormalizePath(path));
}

bool TfStorage::WriteFile(const std::string& path, const std::string& content) {
    if (!mounted_ && !Mount()) {
        return false;
    }
    return WriteAll(NormalizePath(path), content);
}

bool TfStorage::ResetApplicationData() {
    if (!mounted_ && !Mount()) {
        return false;
    }

    bool ok = EnsureInitialLayout();
    ok = WriteAll(kProfilePath, kDefaultProfile) && ok;
    ok = WriteAll(kMedicationPath, kDefaultMedication) && ok;
    ok = WriteAll(kBehaviorPath, kDefaultBehavior) && ok;
    ok = WriteAll(kCarePlanPath, kDefaultCarePlan) && ok;
    ok = WriteAll(kSchedulePath, kDefaultSchedule) && ok;
    ok = WriteAll(kCronPath, kDefaultCron) && ok;
    ok = WriteAll(kSoulPath, kDefaultSoul) && ok;
    ok = WriteAll(kUserPath, kDefaultUser) && ok;
    ok = DeleteFilesInDirectory(kMemoryLogDir) && ok;

    ESP_LOGI(kTag, "Application data factory reset %s", ok ? "completed" : "failed");
    return ok;
}

bool TfStorage::IsMounted() const {
    return mounted_;
}
