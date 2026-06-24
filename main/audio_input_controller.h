#ifndef _AUDIO_INPUT_CONTROLLER_H_
#define _AUDIO_INPUT_CONTROLLER_H_

#include <atomic>
#include <cstdint>

#include "audio_input_gate.h"

class AudioInputController {
public:
    bool SetGate(AudioInputGateReason reason, bool blocked) {
        return gate_.Set(reason, blocked);
    }

    bool IsBlocked() const { return gate_.IsBlocked(); }
    uint32_t GateMask() const { return gate_.mask(); }

    bool CanUseFollowUpWindow(int timeout_ms, bool aec_on_device_side) const {
        return !IsBlocked() && timeout_ms > 0 && !aec_on_device_side;
    }

    void ArmFollowUpWindow(int timeout_ms, int64_t now_us) {
        if (timeout_ms <= 0) {
            DisarmFollowUpWindow();
            return;
        }
        follow_up_active_.store(true);
        follow_up_deadline_us_.store(now_us + static_cast<int64_t>(timeout_ms) * 1000);
    }

    void RefreshFollowUpWindow(int timeout_ms, int64_t now_us) {
        if (!follow_up_active_.load() || timeout_ms <= 0) {
            return;
        }
        follow_up_deadline_us_.store(now_us + static_cast<int64_t>(timeout_ms) * 1000);
    }

    void DisarmFollowUpWindow() {
        follow_up_active_.store(false);
        follow_up_deadline_us_.store(0);
    }

    bool IsFollowUpActive() const { return follow_up_active_.load(); }

    bool IsFollowUpExpired(int64_t now_us) const {
        const int64_t deadline_us = follow_up_deadline_us_.load();
        return follow_up_active_.load() && deadline_us > 0 && now_us >= deadline_us;
    }

private:
    AudioInputGate gate_;
    std::atomic<bool> follow_up_active_{false};
    std::atomic<int64_t> follow_up_deadline_us_{0};
};

#endif // _AUDIO_INPUT_CONTROLLER_H_
