#pragma once

#include <string>

class TfStorage {
public:
    bool Mount();

    std::string ReadProfile();
    bool Update(const std::string& path, const std::string& value);
    bool MergeProfile(
        const std::string& profile_json,
        const std::string& append_json,
        const std::string& remove_json);

    std::string ReadLog(int days);
    bool AppendLog(const std::string& content);

    std::string ReadFile(const std::string& path);
    bool WriteFile(const std::string& path, const std::string& content);
    bool ResetApplicationData();

    bool IsMounted() const;

private:
    bool mounted_ = false;
};
