#ifndef _VOICE_INTERACTION_CONTROLLER_H_
#define _VOICE_INTERACTION_CONTROLLER_H_

#include <cstdint>

#include "audio_input_controller.h"
#include "speech_output_controller.h"

// Reusable boundary for voice interaction policy.
// Application owns hardware side effects; this class owns the decision state.
class VoiceInteractionController {
public:
    bool SetInputGate(AudioInputGateReason reason, bool blocked) {
        return audio_input_.SetGate(reason, blocked);
    }

    bool IsInputBlocked() const { return audio_input_.IsBlocked(); }
    uint32_t InputGateMask() const { return audio_input_.GateMask(); }
    bool CanAcceptInput() const { return !IsInputBlocked(); }

    bool IsFollowUpActive() const { return audio_input_.IsFollowUpActive(); }
    bool IsFollowUpExpired(int64_t now_us) const {
        return audio_input_.IsFollowUpExpired(now_us);
    }

    bool CanUseFollowUpWindow(int timeout_ms, bool aec_on_device_side) const {
        return audio_input_.CanUseFollowUpWindow(timeout_ms, aec_on_device_side);
    }

    void ArmFollowUpWindow(int timeout_ms, int64_t now_us) {
        audio_input_.ArmFollowUpWindow(timeout_ms, now_us);
    }

    void RefreshFollowUpWindow(int timeout_ms, int64_t now_us) {
        audio_input_.RefreshFollowUpWindow(timeout_ms, now_us);
    }

    void DisarmFollowUpWindow() {
        audio_input_.DisarmFollowUpWindow();
    }

    SpeechOutputRole BeginSpeechOutput(bool listen_after, const char* role_name) {
        return speech_output_.BeginSpeech(listen_after, role_name);
    }

    bool ConsumeListenAfterSpeech() {
        return speech_output_.ConsumeListenAfterSpeech();
    }

    SpeechOutputRole CurrentSpeechRole() const {
        return speech_output_.CurrentRole();
    }

    static const char* SpeechRoleName(SpeechOutputRole role) {
        return SpeechOutputController::RoleName(role);
    }

private:
    AudioInputController audio_input_;
    SpeechOutputController speech_output_;
};

#endif // _VOICE_INTERACTION_CONTROLLER_H_
