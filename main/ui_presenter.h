#ifndef _UI_PRESENTER_H_
#define _UI_PRESENTER_H_

#include <string>

#include "device_state.h"

class Display;

class UiPresenter {
public:
    Display* Setup();
    void UpdateStatusBar(bool update_all = false);

    void ShowSystemInfo(const std::string& message);
    void ShowNotification(const char* message, int duration_ms = 3000);
    void ShowNotification(const std::string& message, int duration_ms = 3000);
    void ShowSystemMessage(const char* message);
    void ShowSystemMessage(const std::string& message);
    void ClearSystemMessage();
    void ShowAssistantMessage(const std::string& message);
    void ShowUserMessage(const std::string& message);
    void ShowEmotion(const char* emotion);

    void ShowNetworkScanning();
    void ShowNetworkConnecting(const std::string& target);
    void ShowNetworkConnected(const std::string& target);
    void ShowNetworkRegistering();
    void ShowModemDetecting();

    void ShowActivationDone(const std::string& version_message);
    void ShowCheckingNewVersion();
    void ShowActivationStatus();
    void ShowProtocolLoading();
    void ShowAlert(const char* status, const char* message, const char* emotion);
    void DismissAlert();
    void ShowGuidedStatus(const std::string& status, const std::string& message);
    void ClearGuidedStatus();
    void ShowDeviceState(DeviceState state);
    void ShowLocalServiceConnecting(const std::string& url);
    void ShowLocalServiceFailed(const std::string& error_message);

private:
    Display* GetDisplay() const;
};

#endif // _UI_PRESENTER_H_
