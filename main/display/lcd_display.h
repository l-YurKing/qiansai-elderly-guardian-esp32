#ifndef LCD_DISPLAY_H
#define LCD_DISPLAY_H

#include "lvgl_display.h"
#include "gif/lvgl_gif.h"

#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <font_emoji.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>

#define PREVIEW_IMAGE_DURATION_MS 5000
#define SETTINGS_UI_MAX_ITEMS 10

class LvglTheme;

class LcdDisplay : public LvglDisplay {
protected:
    esp_lcd_panel_io_handle_t panel_io_ = nullptr;
    esp_lcd_panel_handle_t panel_ = nullptr;
    
    lv_draw_buf_t draw_buf_;
    lv_obj_t* top_bar_ = nullptr;
    lv_obj_t* status_bar_ = nullptr;
    lv_obj_t* content_ = nullptr;
    lv_obj_t* container_ = nullptr;
    lv_obj_t* side_bar_ = nullptr;
    lv_obj_t* bottom_bar_ = nullptr;
    lv_obj_t* preview_image_ = nullptr;
    lv_obj_t* emoji_label_ = nullptr;
    lv_obj_t* emoji_image_ = nullptr;
    lv_obj_t* hero_title_label_ = nullptr;
    lv_obj_t* hero_hint_label_ = nullptr;
    lv_obj_t* state_badge_label_ = nullptr;
    lv_obj_t* state_pulse_obj_ = nullptr;
    lv_obj_t* family_message_badge_label_ = nullptr;
    lv_obj_t* vision_face_label_ = nullptr;
    lv_obj_t* countdown_panel_ = nullptr;
    lv_obj_t* countdown_title_label_ = nullptr;
    lv_obj_t* countdown_time_label_ = nullptr;
    lv_obj_t* countdown_message_label_ = nullptr;
    lv_obj_t* countdown_bar_ = nullptr;
    lv_obj_t* settings_root_ = nullptr;
    lv_obj_t* settings_title_label_ = nullptr;
    lv_obj_t* settings_subtitle_label_ = nullptr;
    lv_obj_t* settings_menu_box_ = nullptr;
    lv_obj_t* settings_action_button_ = nullptr;
    lv_obj_t* settings_action_label_ = nullptr;
    lv_obj_t* settings_detail_box_ = nullptr;
    lv_obj_t* settings_detail_label_ = nullptr;
    lv_obj_t* settings_modal_mask_ = nullptr;
    lv_obj_t* settings_modal_box_ = nullptr;
    lv_obj_t* settings_modal_title_label_ = nullptr;
    lv_obj_t* settings_modal_body_label_ = nullptr;
    lv_obj_t* settings_modal_cancel_button_ = nullptr;
    lv_obj_t* settings_modal_confirm_button_ = nullptr;
    lv_obj_t* settings_modal_cancel_label_ = nullptr;
    lv_obj_t* settings_modal_confirm_label_ = nullptr;
    lv_obj_t* settings_footer_label_ = nullptr;
    std::array<lv_obj_t*, SETTINGS_UI_MAX_ITEMS> settings_item_cards_{};
    std::array<lv_obj_t*, SETTINGS_UI_MAX_ITEMS> settings_item_index_labels_{};
    std::array<lv_obj_t*, SETTINGS_UI_MAX_ITEMS> settings_item_labels_{};
    std::unique_ptr<LvglGif> gif_controller_ = nullptr;
    lv_obj_t* emoji_box_ = nullptr;
    lv_obj_t* chat_message_label_ = nullptr;
    esp_timer_handle_t preview_timer_ = nullptr;
    esp_timer_handle_t countdown_timer_ = nullptr;
    std::unique_ptr<LvglImage> preview_image_cached_ = nullptr;
    int64_t countdown_end_epoch_ = 0;
    int64_t countdown_total_seconds_ = 0;
    std::atomic<int> family_message_count_{0};
    bool hide_subtitle_ = false;  // Control whether to hide chat messages/subtitles

    void InitializeLcdThemes();
    virtual bool Lock(int timeout_ms = 0) override;
    virtual void Unlock() override;
    void EnsureSettingsPage();
    void SetSettingsMainUiHidden(bool hidden);
    void CreateCountdownPanel(LvglTheme* lvgl_theme, const lv_font_t* text_font);
    void SetMainStateVisualLocked(const char* status);
    void UpdateCountdownUiLocked();
    void HideCountdownLocked();
    static std::string FormatCountdownTime(int64_t seconds);

protected:
    // Add protected constructor
    LcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel, int width, int height);
    
public:
    ~LcdDisplay();
    virtual void SetStatus(const char* status) override;
    virtual void SetEmotion(const char* emotion) override;
    virtual void SetChatMessage(const char* role, const char* content) override;
    virtual void ClearChatMessages() override;
    virtual void ShowCountdown(const char* title, const char* message, int64_t seconds_remaining) override;
    virtual void ShowTaskProgress(const char* title, const char* message, int current, int total) override;
    virtual void HideCountdown() override;
    virtual void SetFaceRecognitionStatus(const char* status) override;
    virtual void SetFamilyMessageCount(int count) override;
    virtual void ShowSettingsMenu(const char* title,
                                  const char* const* items,
                                  size_t item_count,
                                  size_t selected_index,
                                  const char* hint) override;
    virtual void ShowSettingsActionMenu(const char* title,
                                        const char* action_text,
                                        const char* const* items,
                                        size_t item_count,
                                        size_t selected_index,
                                        const char* hint) override;
    virtual void ShowSettingsDetail(const char* title, const char* body, const char* hint) override;
    virtual void ShowSettingsConfirm(const char* title,
                                     const char* body,
                                     const char* confirm_text,
                                     const char* cancel_text,
                                     const char* hint) override;
    virtual void ScrollSettingsDetail(int delta) override;
    virtual void HideSettingsPage() override;
    virtual void SetPreviewImage(std::unique_ptr<LvglImage> image) override;
    virtual void SetupUI() override;
    // Add theme switching function
    virtual void SetTheme(Theme* theme) override;
    
    // Set whether to hide chat messages/subtitles
    void SetHideSubtitle(bool hide);
};

// SPI LCD display
class SpiLcdDisplay : public LcdDisplay {
public:
    SpiLcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                  int width, int height, int offset_x, int offset_y,
                  bool mirror_x, bool mirror_y, bool swap_xy);
};

// RGB LCD display
class RgbLcdDisplay : public LcdDisplay {
public:
    RgbLcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                  int width, int height, int offset_x, int offset_y,
                  bool mirror_x, bool mirror_y, bool swap_xy);
};

// MIPI LCD display
class MipiLcdDisplay : public LcdDisplay {
public:
    MipiLcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                   int width, int height, int offset_x, int offset_y,
                   bool mirror_x, bool mirror_y, bool swap_xy);
};

#endif // LCD_DISPLAY_H
