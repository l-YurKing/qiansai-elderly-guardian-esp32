#ifndef _AUDIO_INPUT_GATE_H_
#define _AUDIO_INPUT_GATE_H_

#include <atomic>
#include <cstdint>

// Audio input can be blocked by more than one flow; release only clears its own bit.
enum AudioInputGateReason : uint32_t {
    kAudioInputGateGuidedProcedure = 1u << 0,
    kAudioInputGatePrivacy = 1u << 1,
    kAudioInputGateMaintenance = 1u << 2,
};

class AudioInputGate {
public:
    bool Set(AudioInputGateReason reason, bool blocked) {
        const uint32_t reason_bit = static_cast<uint32_t>(reason);
        if (reason_bit == 0) {
            return false;
        }

        uint32_t old_mask = mask_.load();
        uint32_t new_mask = 0;
        do {
            new_mask = blocked ? (old_mask | reason_bit) : (old_mask & ~reason_bit);
        } while (!mask_.compare_exchange_weak(old_mask, new_mask));

        return (old_mask == 0) != (new_mask == 0);
    }

    bool IsBlocked() const { return mask_.load() != 0; }
    uint32_t mask() const { return mask_.load(); }

private:
    std::atomic<uint32_t> mask_{0};
};

#endif // _AUDIO_INPUT_GATE_H_
