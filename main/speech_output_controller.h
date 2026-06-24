#ifndef _SPEECH_OUTPUT_CONTROLLER_H_
#define _SPEECH_OUTPUT_CONTROLLER_H_

#include <atomic>
#include <cstdint>
#include <cstring>

enum class SpeechOutputRole : uint8_t {
    kChat,
    kWakeup,
    kAnnouncement,
    kReminder,
    kGuidedProcedure,
};

class SpeechOutputController {
public:
    SpeechOutputRole BeginSpeech(bool listen_after, const char* role_name = nullptr) {
        const SpeechOutputRole role = ParseRole(role_name);
        listen_after_.store(listen_after);
        role_.store(static_cast<int>(role));
        return role;
    }

    bool ConsumeListenAfterSpeech() {
        return listen_after_.exchange(true);
    }

    SpeechOutputRole CurrentRole() const {
        return static_cast<SpeechOutputRole>(role_.load());
    }

    static SpeechOutputRole ParseRole(const char* role_name) {
        if (role_name == nullptr || role_name[0] == '\0') {
            return SpeechOutputRole::kChat;
        }
        if (std::strcmp(role_name, "wakeup") == 0) {
            return SpeechOutputRole::kWakeup;
        }
        if (std::strcmp(role_name, "announcement") == 0) {
            return SpeechOutputRole::kAnnouncement;
        }
        if (std::strcmp(role_name, "reminder") == 0) {
            return SpeechOutputRole::kReminder;
        }
        if (std::strcmp(role_name, "guided_procedure") == 0) {
            return SpeechOutputRole::kGuidedProcedure;
        }
        return SpeechOutputRole::kChat;
    }

    static const char* RoleName(SpeechOutputRole role) {
        switch (role) {
            case SpeechOutputRole::kWakeup:
                return "wakeup";
            case SpeechOutputRole::kAnnouncement:
                return "announcement";
            case SpeechOutputRole::kReminder:
                return "reminder";
            case SpeechOutputRole::kGuidedProcedure:
                return "guided_procedure";
            case SpeechOutputRole::kChat:
            default:
                return "chat";
        }
    }

private:
    std::atomic<bool> listen_after_{true};
    std::atomic<int> role_{static_cast<int>(SpeechOutputRole::kChat)};
};

#endif // _SPEECH_OUTPUT_CONTROLLER_H_
