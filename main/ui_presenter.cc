#include "ui_presenter.h"

#include "board.h"
#include "display.h"
#include "assets/lang_config.h"

Display* UiPresenter::GetDisplay() const {
    return Board::GetInstance().GetDisplay();
}

Display* UiPresenter::Setup() {
    auto display = GetDisplay();
    display->SetupUI();
    return display;
}

void UiPresenter::UpdateStatusBar(bool update_all) {
    GetDisplay()->UpdateStatusBar(update_all);
}

void UiPresenter::ShowSystemInfo(const std::string& message) {
    GetDisplay()->SetChatMessage("system", message.c_str());
}

void UiPresenter::ShowNotification(const char* message, int duration_ms) {
    GetDisplay()->ShowNotification(message, duration_ms);
}

void UiPresenter::ShowNotification(const std::string& message, int duration_ms) {
    GetDisplay()->ShowNotification(message, duration_ms);
}

void UiPresenter::ShowSystemMessage(const char* message) {
    GetDisplay()->SetChatMessage("system", message);
}

void UiPresenter::ShowSystemMessage(const std::string& message) {
    GetDisplay()->SetChatMessage("system", message.c_str());
}

void UiPresenter::ClearSystemMessage() {
    GetDisplay()->SetChatMessage("system", "");
}

void UiPresenter::ShowAssistantMessage(const std::string& message) {
    GetDisplay()->SetChatMessage("assistant", message.c_str());
}

void UiPresenter::ShowUserMessage(const std::string& message) {
    GetDisplay()->SetChatMessage("user", message.c_str());
}

void UiPresenter::ShowEmotion(const char* emotion) {
    GetDisplay()->SetEmotion(emotion);
}

void UiPresenter::ShowNetworkScanning() {
    GetDisplay()->ShowNotification(Lang::Strings::SCANNING_WIFI, 30000);
}

void UiPresenter::ShowNetworkConnecting(const std::string& target) {
    if (target.empty()) {
        ShowNetworkRegistering();
        return;
    }
    std::string message = Lang::Strings::CONNECT_TO;
    message += target;
    message += "...";
    GetDisplay()->ShowNotification(message.c_str(), 30000);
}

void UiPresenter::ShowNetworkConnected(const std::string& target) {
    std::string message = Lang::Strings::CONNECTED_TO;
    message += target;
    GetDisplay()->ShowNotification(message.c_str(), 30000);
}

void UiPresenter::ShowNetworkRegistering() {
    GetDisplay()->SetStatus(Lang::Strings::REGISTERING_NETWORK);
}

void UiPresenter::ShowModemDetecting() {
    GetDisplay()->SetStatus(Lang::Strings::DETECTING_MODULE);
}

void UiPresenter::ShowActivationDone(const std::string& version_message) {
    auto display = GetDisplay();
    display->ShowNotification(version_message.c_str());
    display->SetChatMessage("system", "");
}

void UiPresenter::ShowCheckingNewVersion() {
    GetDisplay()->SetStatus(Lang::Strings::CHECKING_NEW_VERSION);
}

void UiPresenter::ShowActivationStatus() {
    GetDisplay()->SetStatus(Lang::Strings::ACTIVATION);
}

void UiPresenter::ShowProtocolLoading() {
    GetDisplay()->SetStatus(Lang::Strings::LOADING_PROTOCOL);
}

void UiPresenter::ShowAlert(const char* status, const char* message, const char* emotion) {
    auto display = GetDisplay();
    display->SetStatus(status);
    display->SetEmotion(emotion);
    display->SetChatMessage("system", message);
}

void UiPresenter::DismissAlert() {
    auto display = GetDisplay();
    display->SetStatus(Lang::Strings::STANDBY);
    display->SetEmotion("neutral");
    display->SetChatMessage("system", "");
}

void UiPresenter::ShowGuidedStatus(
    const std::string& status,
    const std::string& message) {
    auto display = GetDisplay();
    display->SetStatus(status.c_str());
    display->SetChatMessage("system", message.c_str());
}

void UiPresenter::ClearGuidedStatus() {
    auto display = GetDisplay();
    display->SetStatus(Lang::Strings::STANDBY);
    display->SetChatMessage("system", "");
}

void UiPresenter::ShowDeviceState(DeviceState state) {
    auto display = GetDisplay();
    switch (state) {
        case kDeviceStateUnknown:
        case kDeviceStateIdle:
            display->SetStatus(Lang::Strings::STANDBY);
            display->ClearChatMessages();
            display->SetEmotion("neutral");
            break;
        case kDeviceStateConnecting:
            display->SetStatus(Lang::Strings::CONNECTING);
            display->SetEmotion("neutral");
            display->SetChatMessage("system", "");
            break;
        case kDeviceStateListening:
            display->SetStatus(Lang::Strings::LISTENING);
            display->SetEmotion("neutral");
            break;
        case kDeviceStateSpeaking:
            display->SetStatus(Lang::Strings::SPEAKING);
            break;
        default:
            break;
    }
}

void UiPresenter::ShowLocalServiceConnecting(const std::string& url) {
    auto display = GetDisplay();
    display->ShowNotification("连接本地服务...", 5000);
    if (!url.empty()) {
        display->SetChatMessage("system", url.c_str());
    }
}

void UiPresenter::ShowLocalServiceFailed(const std::string& error_message) {
    auto display = GetDisplay();
    display->ShowNotification("本地服务连接失败", 5000);
    if (!error_message.empty()) {
        display->SetChatMessage("system", error_message.c_str());
    }
}
