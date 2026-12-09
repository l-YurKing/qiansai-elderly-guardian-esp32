#include <esp_log.h>
#include <esp_err.h>
#include <string>
#include <cstdlib>
#include <cstring>
#include <font_awesome.h>

#include "display.h"
#include "board.h"
#include "application.h"
#include "audio_codec.h"
#include "settings.h"
#include "assets/lang_config.h"

#define TAG "Display"

Display::Display() {
}

Display::~Display() {
}

void Display::SetStatus(const char* status) {
    ESP_LOGW(TAG, "SetStatus: %s", status);
}

void Display::ShowNotification(const std::string &notification, int duration_ms) {
    ShowNotification(notification.c_str(), duration_ms);
}

void Display::ShowNotification(const char* notification, int duration_ms) {
    ESP_LOGW(TAG, "ShowNotification: %s", notification);
}

void Display::UpdateStatusBar(bool update_all) {
}


void Display::SetEmotion(const char* emotion) {
    ESP_LOGW(TAG, "SetEmotion: %s", emotion);
}

void Display::SetChatMessage(const char* role, const char* content) {
    ESP_LOGW(TAG, "Role:%s", role);
    ESP_LOGW(TAG, "     %s", content);
}

void Display::ClearChatMessages() {
    // Default empty implementation, override in subclasses if needed
}

void Display::ShowCountdown(const char* title, const char* message, int64_t seconds_remaining) {
    ESP_LOGW(TAG, "ShowCountdown: %s / %s / %lld",
             title ? title : "",
             message ? message : "",
             static_cast<long long>(seconds_remaining));
}

void Display::ShowTaskProgress(const char* title, const char* message, int current, int total) {
    ESP_LOGW(TAG, "ShowTaskProgress: %s / %s / %d/%d",
             title ? title : "",
             message ? message : "",
             current,
             total);
}

void Display::HideCountdown() {
    ESP_LOGW(TAG, "HideCountdown");
}

void Display::SetFaceRecognitionStatus(const char* status) {
    ESP_LOGW(TAG, "SetFaceRecognitionStatus: %s", status ? status : "");
}

void Display::SetFamilyMessageCount(int count) {
    ESP_LOGW(TAG, "SetFamilyMessageCount: %d", count);
}

void Display::ShowSettingsMenu(const char* title,
                               const char* const* items,
                               size_t item_count,
                               size_t selected_index,
                               const char* hint) {
    (void)items;
    (void)item_count;
    (void)selected_index;
    ESP_LOGW(TAG, "ShowSettingsMenu: %s / %s", title ? title : "", hint ? hint : "");
}

void Display::ShowSettingsActionMenu(const char* title,
                                     const char* action_text,
                                     const char* const* items,
                                     size_t item_count,
                                     size_t selected_index,
                                     const char* hint) {
    (void)action_text;
    const size_t item_index = selected_index > 0 ? selected_index - 1 : 0;
    ShowSettingsMenu(title, items, item_count, item_index, hint);
}

void Display::ShowSettingsDetail(const char* title, const char* body, const char* hint) {
    ESP_LOGW(TAG, "ShowSettingsDetail: %s / %s / %s",
             title ? title : "",
             body ? body : "",
             hint ? hint : "");
}

void Display::ShowSettingsConfirm(const char* title,
                                  const char* body,
                                  const char* confirm_text,
                                  const char* cancel_text,
                                  const char* hint) {
    ESP_LOGW(TAG, "ShowSettingsConfirm: %s / %s / %s / %s / %s",
             title ? title : "",
             body ? body : "",
             confirm_text ? confirm_text : "",
             cancel_text ? cancel_text : "",
             hint ? hint : "");
}

void Display::ScrollSettingsDetail(int delta) {
    ESP_LOGW(TAG, "ScrollSettingsDetail: %d", delta);
}

void Display::HideSettingsPage() {
    ESP_LOGW(TAG, "HideSettingsPage");
}

void Display::SetTheme(Theme* theme) {
    current_theme_ = theme;
    Settings settings("display", true);
    settings.SetString("theme", theme->name());
}

void Display::SetPowerSaveMode(bool on) {
    ESP_LOGW(TAG, "SetPowerSaveMode: %d", on);
}
