#include "lcd_display.h"
#include "gif/lvgl_gif.h"
#include "settings.h"
#include "lvgl_theme.h"
#include "assets/lang_config.h"

#include <vector>
#include <algorithm>
#include <font_awesome.h>
#include <esp_log.h>
#include <esp_err.h>
#include <esp_lvgl_port.h>
#include <esp_psram.h>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <src/misc/cache/lv_cache.h>

#include "board.h"

#define TAG "LcdDisplay"

LV_FONT_DECLARE(BUILTIN_TEXT_FONT);
LV_FONT_DECLARE(BUILTIN_ICON_FONT);
LV_FONT_DECLARE(font_awesome_30_4);
LV_FONT_DECLARE(font_puhui_basic_20_4);

void LcdDisplay::InitializeLcdThemes() {
    auto text_font = std::make_shared<LvglBuiltInFont>(&BUILTIN_TEXT_FONT);
    auto icon_font = std::make_shared<LvglBuiltInFont>(&BUILTIN_ICON_FONT);
    auto large_icon_font = std::make_shared<LvglBuiltInFont>(&font_awesome_30_4);

    // light theme
    auto light_theme = new LvglTheme("light");
    light_theme->set_background_color(lv_color_hex(0xFFFFFF));
    light_theme->set_text_color(lv_color_hex(0x000000));
    light_theme->set_chat_background_color(lv_color_hex(0xE0E0E0));
    light_theme->set_user_bubble_color(lv_color_hex(0x00FF00));
    light_theme->set_assistant_bubble_color(lv_color_hex(0xDDDDDD));
    light_theme->set_system_bubble_color(lv_color_hex(0xFFFFFF));
    light_theme->set_system_text_color(lv_color_hex(0x000000));
    light_theme->set_border_color(lv_color_hex(0x000000));
    light_theme->set_low_battery_color(lv_color_hex(0x000000));
    light_theme->set_text_font(text_font);
    light_theme->set_icon_font(icon_font);
    light_theme->set_large_icon_font(large_icon_font);

    // dark theme
    auto dark_theme = new LvglTheme("dark");
    dark_theme->set_background_color(lv_color_hex(0x000000));
    dark_theme->set_text_color(lv_color_hex(0xFFFFFF));
    dark_theme->set_chat_background_color(lv_color_hex(0x1F1F1F));
    dark_theme->set_user_bubble_color(lv_color_hex(0x00FF00));
    dark_theme->set_assistant_bubble_color(lv_color_hex(0x222222));
    dark_theme->set_system_bubble_color(lv_color_hex(0x000000));
    dark_theme->set_system_text_color(lv_color_hex(0xFFFFFF));
    dark_theme->set_border_color(lv_color_hex(0xFFFFFF));
    dark_theme->set_low_battery_color(lv_color_hex(0xFF0000));
    dark_theme->set_text_font(text_font);
    dark_theme->set_icon_font(icon_font);
    dark_theme->set_large_icon_font(large_icon_font);

#if CONFIG_BOARD_TYPE_ELDERLY_GUARDIAN
    auto elderly_guardian_theme = new LvglTheme("elderly_guardian");
    elderly_guardian_theme->set_background_color(lv_color_hex(0xF6ECDD));
    elderly_guardian_theme->set_text_color(lv_color_hex(0x4A3728));
    elderly_guardian_theme->set_chat_background_color(lv_color_hex(0xF2E3D1));
    elderly_guardian_theme->set_user_bubble_color(lv_color_hex(0xCFE3C8));
    elderly_guardian_theme->set_assistant_bubble_color(lv_color_hex(0xFFF7EE));
    elderly_guardian_theme->set_system_bubble_color(lv_color_hex(0xE7D2BA));
    elderly_guardian_theme->set_system_text_color(lv_color_hex(0x5A4633));
    elderly_guardian_theme->set_border_color(lv_color_hex(0xD3B391));
    elderly_guardian_theme->set_low_battery_color(lv_color_hex(0xD95C41));
    elderly_guardian_theme->set_text_font(text_font);
    elderly_guardian_theme->set_icon_font(icon_font);
    elderly_guardian_theme->set_large_icon_font(large_icon_font);
#endif

    auto& theme_manager = LvglThemeManager::GetInstance();
    theme_manager.RegisterTheme("light", light_theme);
    theme_manager.RegisterTheme("dark", dark_theme);
#if CONFIG_BOARD_TYPE_ELDERLY_GUARDIAN
    theme_manager.RegisterTheme("elderly_guardian", elderly_guardian_theme);
#endif
}

LcdDisplay::LcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel, int width, int height)
    : panel_io_(panel_io), panel_(panel) {
    width_ = width;
    height_ = height;

    // Initialize LCD themes
    InitializeLcdThemes();

    // Load theme from settings
    Settings settings("display", false);
    std::string default_theme_name = "light";
#if CONFIG_BOARD_TYPE_ELDERLY_GUARDIAN
    default_theme_name = "elderly_guardian";
#endif
    std::string theme_name = settings.GetString("theme", default_theme_name);
#if CONFIG_BOARD_TYPE_ELDERLY_GUARDIAN
    if (theme_name.empty() || theme_name == "light") {
        theme_name = "elderly_guardian";
    }
#endif
    current_theme_ = LvglThemeManager::GetInstance().GetTheme(theme_name);
    if (current_theme_ == nullptr) {
        current_theme_ = LvglThemeManager::GetInstance().GetTheme(default_theme_name);
    }
    if (current_theme_ == nullptr) {
        current_theme_ = LvglThemeManager::GetInstance().GetTheme("light");
    }

    // Create a timer to hide the preview image
    esp_timer_create_args_t preview_timer_args = {
        .callback = [](void* arg) {
            LcdDisplay* display = static_cast<LcdDisplay*>(arg);
            display->SetPreviewImage(nullptr);
        },
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "preview_timer",
        .skip_unhandled_events = false,
    };
    esp_timer_create(&preview_timer_args, &preview_timer_);

    esp_timer_create_args_t countdown_timer_args = {
        .callback = [](void* arg) {
            LcdDisplay* display = static_cast<LcdDisplay*>(arg);
            DisplayLockGuard lock(display);
            display->UpdateCountdownUiLocked();
        },
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "eg_countdown_timer",
        .skip_unhandled_events = true,
    };
    esp_timer_create(&countdown_timer_args, &countdown_timer_);
}

SpiLcdDisplay::SpiLcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                           int width, int height, int offset_x, int offset_y, bool mirror_x, bool mirror_y, bool swap_xy)
    : LcdDisplay(panel_io, panel, width, height) {

    // draw white
    std::vector<uint16_t> buffer(width_, 0xFFFF);
    for (int y = 0; y < height_; y++) {
        esp_lcd_panel_draw_bitmap(panel_, 0, y, width_, y + 1, buffer.data());
    }

    // Set the display to on
    ESP_LOGI(TAG, "Turning display on");
    {
        esp_err_t __err = esp_lcd_panel_disp_on_off(panel_, true);
        if (__err == ESP_ERR_NOT_SUPPORTED) {
            ESP_LOGW(TAG, "Panel does not support disp_on_off; assuming ON");
        } else {
            ESP_ERROR_CHECK(__err);
        }
    }

    ESP_LOGI(TAG, "Initialize LVGL library");
    lv_init();

#if CONFIG_SPIRAM
    // lv image cache, currently only PNG is supported
    size_t psram_size_mb = esp_psram_get_size() / 1024 / 1024;
    if (psram_size_mb >= 8) {
        lv_image_cache_resize(2 * 1024 * 1024, true);
        ESP_LOGI(TAG, "Use 2MB of PSRAM for image cache");
    } else if (psram_size_mb >= 2) {
        lv_image_cache_resize(512 * 1024, true);
        ESP_LOGI(TAG, "Use 512KB of PSRAM for image cache");
    }
#endif

    ESP_LOGI(TAG, "Initialize LVGL port");
    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    port_cfg.task_priority = 1;
#if CONFIG_SOC_CPU_CORES_NUM > 1
    port_cfg.task_affinity = 1;
#endif
    lvgl_port_init(&port_cfg);

    ESP_LOGI(TAG, "Adding LCD display");
    const lvgl_port_display_cfg_t display_cfg = {
        .io_handle = panel_io_,
        .panel_handle = panel_,
        .control_handle = nullptr,
        .buffer_size = static_cast<uint32_t>(width_ * 20),
        .double_buffer = false,
        .trans_size = 0,
        .hres = static_cast<uint32_t>(width_),
        .vres = static_cast<uint32_t>(height_),
        .monochrome = false,
        .rotation = {
            .swap_xy = swap_xy,
            .mirror_x = mirror_x,
            .mirror_y = mirror_y,
        },
        .color_format = LV_COLOR_FORMAT_RGB565,
        .flags = {
            .buff_dma = 1,
            .buff_spiram = 0,
            .sw_rotate = 0,
            .swap_bytes = 1,
            .full_refresh = 0,
            .direct_mode = 0,
        },
    };

    display_ = lvgl_port_add_disp(&display_cfg);
    if (display_ == nullptr) {
        ESP_LOGE(TAG, "Failed to add display");
        return;
    }

    if (offset_x != 0 || offset_y != 0) {
        lv_display_set_offset(display_, offset_x, offset_y);
    }
}


// RGB LCD implementation
RgbLcdDisplay::RgbLcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                           int width, int height, int offset_x, int offset_y,
                           bool mirror_x, bool mirror_y, bool swap_xy)
    : LcdDisplay(panel_io, panel, width, height) {

    // draw white
    std::vector<uint16_t> buffer(width_, 0xFFFF);
    for (int y = 0; y < height_; y++) {
        esp_lcd_panel_draw_bitmap(panel_, 0, y, width_, y + 1, buffer.data());
    }

    ESP_LOGI(TAG, "Initialize LVGL library");
    lv_init();

    ESP_LOGI(TAG, "Initialize LVGL port");
    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    port_cfg.task_priority = 1;
    port_cfg.timer_period_ms = 50;
    lvgl_port_init(&port_cfg);

    ESP_LOGI(TAG, "Adding LCD display");
    const lvgl_port_display_cfg_t display_cfg = {
        .io_handle = panel_io_,
        .panel_handle = panel_,
        .buffer_size = static_cast<uint32_t>(width_ * 20),
        .double_buffer = true,
        .hres = static_cast<uint32_t>(width_),
        .vres = static_cast<uint32_t>(height_),
        .rotation = {
            .swap_xy = swap_xy,
            .mirror_x = mirror_x,
            .mirror_y = mirror_y,
        },
        .flags = {
            .buff_dma = 1,
            .swap_bytes = 0,
            .full_refresh = 1,
            .direct_mode = 1,
        },
    };

    const lvgl_port_display_rgb_cfg_t rgb_cfg = {
        .flags = {
            .bb_mode = true,
            .avoid_tearing = true,
        }
    };
    
    display_ = lvgl_port_add_disp_rgb(&display_cfg, &rgb_cfg);
    if (display_ == nullptr) {
        ESP_LOGE(TAG, "Failed to add RGB display");
        return;
    }
    
    if (offset_x != 0 || offset_y != 0) {
        lv_display_set_offset(display_, offset_x, offset_y);
    }
}

MipiLcdDisplay::MipiLcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                            int width, int height,  int offset_x, int offset_y,
                            bool mirror_x, bool mirror_y, bool swap_xy)
    : LcdDisplay(panel_io, panel, width, height) {

    ESP_LOGI(TAG, "Initialize LVGL library");
    lv_init();

    ESP_LOGI(TAG, "Initialize LVGL port");
    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    lvgl_port_init(&port_cfg);

    ESP_LOGI(TAG, "Adding LCD display");
    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = panel_io,
        .panel_handle = panel,
        .control_handle = nullptr,
        .buffer_size = static_cast<uint32_t>(width_ * 50),
        .double_buffer = false,
        .hres = static_cast<uint32_t>(width_),
        .vres = static_cast<uint32_t>(height_),
        .monochrome = false,
        /* Rotation values must be same as used in esp_lcd for initial settings of the screen */
        .rotation = {
            .swap_xy = swap_xy,
            .mirror_x = mirror_x,
            .mirror_y = mirror_y,
        },
        .flags = {
            .buff_dma = true,
            .buff_spiram =false,
            .sw_rotate = true,
        },
    };

    const lvgl_port_display_dsi_cfg_t dpi_cfg = {
        .flags = {
            .avoid_tearing = false,
        }
    };
    display_ = lvgl_port_add_disp_dsi(&disp_cfg, &dpi_cfg);
    if (display_ == nullptr) {
        ESP_LOGE(TAG, "Failed to add display");
        return;
    }

    if (offset_x != 0 || offset_y != 0) {
        lv_display_set_offset(display_, offset_x, offset_y);
    }
}

LcdDisplay::~LcdDisplay() {
    SetPreviewImage(nullptr);
    
    // Clean up GIF controller
    if (gif_controller_) {
        gif_controller_->Stop();
        gif_controller_.reset();
    }
    
    if (preview_timer_ != nullptr) {
        esp_timer_stop(preview_timer_);
        esp_timer_delete(preview_timer_);
    }
    if (countdown_timer_ != nullptr) {
        esp_timer_stop(countdown_timer_);
        esp_timer_delete(countdown_timer_);
    }

    if (preview_image_ != nullptr) {
        lv_obj_del(preview_image_);
    }
    if (chat_message_label_ != nullptr) {
        lv_obj_del(chat_message_label_);
    }
    if (emoji_label_ != nullptr) {
        lv_obj_del(emoji_label_);
    }
    if (emoji_image_ != nullptr) {
        lv_obj_del(emoji_image_);
    }
    if (emoji_box_ != nullptr) {
        lv_obj_del(emoji_box_);
    }
    if (content_ != nullptr) {
        lv_obj_del(content_);
    }
    if (bottom_bar_ != nullptr) {
        lv_obj_del(bottom_bar_);
    }
    if (status_bar_ != nullptr) {
        lv_obj_del(status_bar_);
    }
    if (top_bar_ != nullptr) {
        lv_obj_del(top_bar_);
    }
    if (side_bar_ != nullptr) {
        lv_obj_del(side_bar_);
    }
    if (container_ != nullptr) {
        lv_obj_del(container_);
    }
    if (display_ != nullptr) {
        lv_display_delete(display_);
    }

    if (panel_ != nullptr) {
        esp_lcd_panel_del(panel_);
    }
    if (panel_io_ != nullptr) {
        esp_lcd_panel_io_del(panel_io_);
    }
}

bool LcdDisplay::Lock(int timeout_ms) {
    return lvgl_port_lock(timeout_ms);
}

void LcdDisplay::Unlock() {
    lvgl_port_unlock();
}

std::string LcdDisplay::FormatCountdownTime(int64_t seconds) {
    if (seconds < 0) {
        seconds = 0;
    }
    char buffer[32] = {0};
    const int hours = static_cast<int>(seconds / 3600);
    const int minutes = static_cast<int>((seconds / 60) % 60);
    const int remain_seconds = static_cast<int>(seconds % 60);
    if (seconds >= 3600) {
        std::snprintf(buffer, sizeof(buffer), "%02d:%02d:%02d",
                      hours,
                      minutes,
                      remain_seconds);
    } else {
        const int total_minutes = static_cast<int>(seconds / 60);
        std::snprintf(buffer, sizeof(buffer), "%02d:%02d",
                      total_minutes,
                      remain_seconds);
    }
    return std::string(buffer);
}

void LcdDisplay::CreateCountdownPanel(LvglTheme* lvgl_theme, const lv_font_t* text_font) {
    if (countdown_panel_ != nullptr || side_bar_ == nullptr) {
        return;
    }

    const lv_color_t panel_bg = lv_color_hex(0xF3FBFF);
    const lv_color_t text_main = lv_color_hex(0x17435A);
    const lv_color_t text_hint = lv_color_hex(0x557484);
    const lv_color_t accent = lv_color_hex(0x2AA8C6);

    countdown_panel_ = lv_obj_create(side_bar_);
    lv_obj_set_size(countdown_panel_, width_ * 74 / 100, height_ * 35 / 100);
    lv_obj_set_style_radius(countdown_panel_, 22, 0);
    lv_obj_set_style_bg_color(countdown_panel_, panel_bg, 0);
    lv_obj_set_style_bg_opa(countdown_panel_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(countdown_panel_, 1, 0);
    lv_obj_set_style_border_color(countdown_panel_, lv_color_hex(0xBEE8F2), 0);
    lv_obj_set_style_shadow_width(countdown_panel_, 16, 0);
    lv_obj_set_style_shadow_opa(countdown_panel_, LV_OPA_20, 0);
    lv_obj_set_style_shadow_color(countdown_panel_, lv_color_hex(0x356678), 0);
    lv_obj_set_style_pad_top(countdown_panel_, lvgl_theme->spacing(4), 0);
    lv_obj_set_style_pad_bottom(countdown_panel_, lvgl_theme->spacing(3), 0);
    lv_obj_set_style_pad_left(countdown_panel_, lvgl_theme->spacing(4), 0);
    lv_obj_set_style_pad_right(countdown_panel_, lvgl_theme->spacing(4), 0);
    lv_obj_set_scrollbar_mode(countdown_panel_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_align(countdown_panel_, LV_ALIGN_CENTER, 0, lvgl_theme->spacing(9));
    lv_obj_add_flag(countdown_panel_, LV_OBJ_FLAG_HIDDEN);

    countdown_title_label_ = lv_label_create(countdown_panel_);
    lv_obj_set_style_text_font(countdown_title_label_, text_font, 0);
    lv_obj_set_style_text_color(countdown_title_label_, text_hint, 0);
    lv_obj_set_style_text_align(countdown_title_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(countdown_title_label_, width_ * 62 / 100);
    lv_label_set_long_mode(countdown_title_label_, LV_LABEL_LONG_DOT);
    lv_label_set_text(countdown_title_label_, "倒计时");
    lv_obj_align(countdown_title_label_, LV_ALIGN_TOP_MID, 0, 0);

    countdown_time_label_ = lv_label_create(countdown_panel_);
    lv_obj_set_style_text_font(countdown_time_label_, &font_puhui_basic_20_4, 0);
    lv_obj_set_style_text_color(countdown_time_label_, text_main, 0);
    lv_obj_set_style_text_align(countdown_time_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(countdown_time_label_, "00:00");
    lv_obj_align_to(countdown_time_label_, countdown_title_label_, LV_ALIGN_OUT_BOTTOM_MID, 0, lvgl_theme->spacing(3));

    countdown_message_label_ = lv_label_create(countdown_panel_);
    lv_obj_set_style_text_font(countdown_message_label_, text_font, 0);
    lv_obj_set_style_text_color(countdown_message_label_, text_hint, 0);
    lv_obj_set_style_text_align(countdown_message_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(countdown_message_label_, width_ * 62 / 100);
    lv_label_set_long_mode(countdown_message_label_, LV_LABEL_LONG_DOT);
    lv_label_set_text(countdown_message_label_, "");
    lv_obj_align_to(countdown_message_label_, countdown_time_label_, LV_ALIGN_OUT_BOTTOM_MID, 0, lvgl_theme->spacing(3));

    countdown_bar_ = lv_bar_create(countdown_panel_);
    lv_obj_set_size(countdown_bar_, width_ * 56 / 100, 8);
    lv_bar_set_range(countdown_bar_, 0, 100);
    lv_bar_set_value(countdown_bar_, 100, LV_ANIM_OFF);
    lv_obj_set_style_radius(countdown_bar_, 999, 0);
    lv_obj_set_style_bg_color(countdown_bar_, lv_color_hex(0xD8EEF5), 0);
    lv_obj_set_style_bg_color(countdown_bar_, accent, LV_PART_INDICATOR);
    lv_obj_align(countdown_bar_, LV_ALIGN_BOTTOM_MID, 0, 0);
}

void LcdDisplay::SetMainStateVisualLocked(const char* status) {
    if (status == nullptr) {
        status = "";
    }

    const char* title = "小智照护";
    const char* hint = "语音 · 提醒 · 看护";
    lv_color_t pulse_color = lv_color_hex(0xF2B36D);

    if (std::strstr(status, "聆听") != nullptr || std::strstr(status, "Listening") != nullptr) {
        title = "我在听";
        hint = "请慢慢说，我会听完";
        pulse_color = lv_color_hex(0x23A06B);
    } else if (std::strstr(status, "说话") != nullptr || std::strstr(status, "Speaking") != nullptr) {
        title = "正在回应";
        hint = "你可以等我说完再继续";
        pulse_color = lv_color_hex(0xE38B3A);
    } else if (std::strstr(status, "连接") != nullptr || std::strstr(status, "Connecting") != nullptr) {
        title = "正在连接";
        hint = "网络连接中，请稍等";
        pulse_color = lv_color_hex(0x2AA8C6);
    } else if (std::strstr(status, "初始化") != nullptr || std::strstr(status, "检查") != nullptr ||
               std::strstr(status, "Initializing") != nullptr) {
        title = "正在准备";
        hint = "系统马上就好";
        pulse_color = lv_color_hex(0x2AA8C6);
    } else if (std::strstr(status, "待命") != nullptr || std::strstr(status, "Standby") != nullptr) {
        title = "小智照护";
        hint = "说你好小智开始聊天";
        pulse_color = lv_color_hex(0xF2B36D);
    }

    if (hero_title_label_ != nullptr && countdown_end_epoch_ <= 0) {
        lv_label_set_text(hero_title_label_, title);
    }
    if (hero_hint_label_ != nullptr && countdown_end_epoch_ <= 0) {
        lv_label_set_text(hero_hint_label_, hint);
    }
    if (state_badge_label_ != nullptr && countdown_end_epoch_ <= 0) {
        const bool is_clock_status =
            std::strlen(status) == 5 &&
            status[2] == ':' &&
            status[0] >= '0' && status[0] <= '9' &&
            status[1] >= '0' && status[1] <= '9' &&
            status[3] >= '0' && status[3] <= '9' &&
            status[4] >= '0' && status[4] <= '9';
        lv_label_set_text(state_badge_label_, is_clock_status ? "待命" : status);
    }
    if (state_pulse_obj_ != nullptr) {
        lv_obj_set_style_bg_color(state_pulse_obj_, pulse_color, 0);
    }
}

void LcdDisplay::UpdateCountdownUiLocked() {
    if (countdown_end_epoch_ <= 0) {
        return;
    }

    int64_t seconds_remaining = countdown_end_epoch_ - static_cast<int64_t>(time(nullptr));
    if (seconds_remaining < 0) {
        seconds_remaining = 0;
    }

    const std::string time_text = FormatCountdownTime(seconds_remaining);
    if (state_badge_label_ != nullptr) {
        std::string badge_text = "倒计时 ";
        badge_text += time_text;
        lv_label_set_text(state_badge_label_, badge_text.c_str());
    }
    if (countdown_time_label_ != nullptr) {
        lv_label_set_text(countdown_time_label_, time_text.c_str());
    }
    if (countdown_bar_ != nullptr) {
        int32_t value = 0;
        if (countdown_total_seconds_ > 0) {
            value = static_cast<int32_t>((seconds_remaining * 100) / countdown_total_seconds_);
        }
        if (value < 0) {
            value = 0;
        } else if (value > 100) {
            value = 100;
        }
        lv_bar_set_value(countdown_bar_, value, LV_ANIM_ON);
    }
    if (seconds_remaining == 0) {
        if (countdown_title_label_ != nullptr) {
            lv_label_set_text(countdown_title_label_, "时间到了");
        }
        if (state_badge_label_ != nullptr) {
            lv_label_set_text(state_badge_label_, "时间到了");
        }
        if (countdown_timer_ != nullptr) {
            esp_timer_stop(countdown_timer_);
        }
    }
}

void LcdDisplay::HideCountdownLocked() {
    countdown_end_epoch_ = 0;
    countdown_total_seconds_ = 0;
    if (countdown_panel_ != nullptr) {
        lv_obj_add_flag(countdown_panel_, LV_OBJ_FLAG_HIDDEN);
    }
    if (emoji_box_ != nullptr) {
        lv_obj_remove_flag(emoji_box_, LV_OBJ_FLAG_HIDDEN);
    }
    if (hero_hint_label_ != nullptr) {
        lv_obj_remove_flag(hero_hint_label_, LV_OBJ_FLAG_HIDDEN);
    }
    if (hero_title_label_ != nullptr) {
        lv_obj_add_flag(hero_title_label_, LV_OBJ_FLAG_HIDDEN);
    }
    if (hero_hint_label_ != nullptr) {
        lv_obj_add_flag(hero_hint_label_, LV_OBJ_FLAG_HIDDEN);
    }
    if (state_badge_label_ != nullptr) {
        lv_label_set_text(state_badge_label_, "待命");
    }
    if (hero_title_label_ != nullptr) {
        lv_label_set_text(hero_title_label_, "小智照护");
    }
    if (hero_hint_label_ != nullptr) {
        lv_label_set_text(hero_hint_label_, "语音 · 提醒 · 看护");
    }
}

#if CONFIG_USE_WECHAT_MESSAGE_STYLE
void LcdDisplay::SetupUI() {
    // Prevent duplicate calls - if already called, return early
    if (setup_ui_called_) {
        ESP_LOGW(TAG, "SetupUI() called multiple times, skipping duplicate call");
        return;
    }
    
    Display::SetupUI();  // Mark SetupUI as called
    DisplayLockGuard lock(this);

    auto lvgl_theme = static_cast<LvglTheme*>(current_theme_);
    auto text_font = lvgl_theme->text_font()->font();
    auto icon_font = lvgl_theme->icon_font()->font();
    auto large_icon_font = lvgl_theme->large_icon_font()->font();

    auto screen = lv_screen_active();
    lv_obj_set_style_text_font(screen, text_font, 0);
    lv_obj_set_style_text_color(screen, lvgl_theme->text_color(), 0);
    lv_obj_set_style_bg_color(screen, lvgl_theme->background_color(), 0);

    /* Container */
    container_ = lv_obj_create(screen);
    lv_obj_set_size(container_, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_style_radius(container_, 0, 0);
    lv_obj_set_flex_flow(container_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(container_, 0, 0);
    lv_obj_set_style_border_width(container_, 0, 0);
    lv_obj_set_style_pad_row(container_, 0, 0);
    lv_obj_set_style_bg_color(container_, lvgl_theme->background_color(), 0);
    lv_obj_set_style_border_color(container_, lvgl_theme->border_color(), 0);

    /* Layer 1: Top bar - for status icons */
    top_bar_ = lv_obj_create(container_);
    lv_obj_set_size(top_bar_, LV_HOR_RES, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(top_bar_, 0, 0);
    lv_obj_set_style_bg_opa(top_bar_, LV_OPA_50, 0);  // 50% opacity background
    lv_obj_set_style_bg_color(top_bar_, lvgl_theme->background_color(), 0);
    lv_obj_set_style_border_width(top_bar_, 0, 0);
    lv_obj_set_style_pad_all(top_bar_, 0, 0);
    lv_obj_set_style_pad_top(top_bar_, lvgl_theme->spacing(2), 0);
    lv_obj_set_style_pad_bottom(top_bar_, lvgl_theme->spacing(2), 0);
    lv_obj_set_style_pad_left(top_bar_, lvgl_theme->spacing(4), 0);
    lv_obj_set_style_pad_right(top_bar_, lvgl_theme->spacing(4), 0);
    lv_obj_set_flex_flow(top_bar_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(top_bar_, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollbar_mode(top_bar_, LV_SCROLLBAR_MODE_OFF);

    // Left icon
    network_label_ = lv_label_create(top_bar_);
    lv_label_set_text(network_label_, "");
    lv_obj_set_style_text_font(network_label_, icon_font, 0);
    lv_obj_set_style_text_color(network_label_, lvgl_theme->text_color(), 0);

    // Right icons container
    lv_obj_t* right_icons = lv_obj_create(top_bar_);
    lv_obj_set_size(right_icons, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(right_icons, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(right_icons, 0, 0);
    lv_obj_set_style_pad_all(right_icons, 0, 0);
    lv_obj_set_flex_flow(right_icons, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(right_icons, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    vision_face_label_ = lv_label_create(right_icons);
    lv_label_set_text(vision_face_label_, "人脸识别：离线");
    lv_obj_set_width(vision_face_label_, LV_HOR_RES * 46 / 100);
    lv_label_set_long_mode(vision_face_label_, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(vision_face_label_, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_color(vision_face_label_, lvgl_theme->text_color(), 0);
    lv_obj_set_style_margin_right(vision_face_label_, 0, 0);

    mute_label_ = lv_label_create(right_icons);
    lv_label_set_text(mute_label_, "");
    lv_obj_set_style_text_font(mute_label_, icon_font, 0);
    lv_obj_set_style_text_color(mute_label_, lvgl_theme->text_color(), 0);

    battery_label_ = lv_label_create(right_icons);
    lv_label_set_text(battery_label_, "");
    lv_obj_set_style_text_font(battery_label_, icon_font, 0);
    lv_obj_set_style_text_color(battery_label_, lvgl_theme->text_color(), 0);
    lv_obj_set_style_margin_left(battery_label_, lvgl_theme->spacing(2), 0);
    lv_obj_move_foreground(vision_face_label_);

    /* Layer 2: Status bar - for center text labels */
    status_bar_ = lv_obj_create(screen);
    lv_obj_set_size(status_bar_, LV_HOR_RES, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(status_bar_, 0, 0);
    lv_obj_set_style_bg_opa(status_bar_, LV_OPA_TRANSP, 0);  // Transparent background
    lv_obj_set_style_border_width(status_bar_, 0, 0);
    lv_obj_set_style_pad_all(status_bar_, 0, 0);
    lv_obj_set_style_pad_top(status_bar_, lvgl_theme->spacing(2), 0);
    lv_obj_set_style_pad_bottom(status_bar_, lvgl_theme->spacing(2), 0);
    lv_obj_set_scrollbar_mode(status_bar_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_layout(status_bar_, LV_LAYOUT_NONE, 0);  // Use absolute positioning
    lv_obj_align(status_bar_, LV_ALIGN_TOP_MID, 0, 0);  // Overlap with top_bar_

    notification_label_ = lv_label_create(status_bar_);
    lv_obj_set_width(notification_label_, LV_HOR_RES * 0.8);
    lv_obj_set_style_text_align(notification_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(notification_label_, lvgl_theme->text_color(), 0);
    lv_label_set_text(notification_label_, "");
    lv_obj_align(notification_label_, LV_ALIGN_CENTER, 0, 0);
    lv_obj_add_flag(notification_label_, LV_OBJ_FLAG_HIDDEN);

    status_label_ = lv_label_create(status_bar_);
    lv_obj_set_width(status_label_, LV_HOR_RES * 0.8);
    lv_label_set_long_mode(status_label_, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_align(status_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(status_label_, lvgl_theme->text_color(), 0);
    lv_label_set_text(status_label_, Lang::Strings::INITIALIZING);
    lv_obj_align(status_label_, LV_ALIGN_CENTER, 0, 0);
    
    /* Content - Chat area */
    content_ = lv_obj_create(container_);
    lv_obj_set_style_radius(content_, 0, 0);
    lv_obj_set_width(content_, LV_HOR_RES);
    lv_obj_set_flex_grow(content_, 1);
    lv_obj_set_style_pad_all(content_, lvgl_theme->spacing(4), 0);
    lv_obj_set_style_border_width(content_, 0, 0);
    lv_obj_set_style_bg_color(content_, lvgl_theme->chat_background_color(), 0); // Background for chat area

    // Enable scrolling for chat content
    lv_obj_set_scrollbar_mode(content_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_scroll_dir(content_, LV_DIR_VER);
    
    // Create a flex container for chat messages
    lv_obj_set_flex_flow(content_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(content_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(content_, lvgl_theme->spacing(4), 0); // Space between messages

    // We'll create chat messages dynamically in SetChatMessage
    chat_message_label_ = nullptr;

    low_battery_popup_ = lv_obj_create(screen);
    lv_obj_set_scrollbar_mode(low_battery_popup_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_size(low_battery_popup_, LV_HOR_RES * 0.9, text_font->line_height * 2);
    lv_obj_align(low_battery_popup_, LV_ALIGN_BOTTOM_MID, 0, -lvgl_theme->spacing(4));
    lv_obj_set_style_bg_color(low_battery_popup_, lvgl_theme->low_battery_color(), 0);
    lv_obj_set_style_radius(low_battery_popup_, lvgl_theme->spacing(4), 0);
    low_battery_label_ = lv_label_create(low_battery_popup_);
    lv_label_set_text(low_battery_label_, Lang::Strings::BATTERY_NEED_CHARGE);
    lv_obj_set_style_text_color(low_battery_label_, lv_color_white(), 0);
    lv_obj_center(low_battery_label_);
    lv_obj_add_flag(low_battery_popup_, LV_OBJ_FLAG_HIDDEN);

    emoji_image_ = lv_img_create(screen);
    lv_obj_align(emoji_image_, LV_ALIGN_TOP_MID, 0, text_font->line_height + lvgl_theme->spacing(8));

    // Display AI logo while booting
    emoji_label_ = lv_label_create(screen);
    lv_obj_center(emoji_label_);
    lv_obj_set_style_text_font(emoji_label_, large_icon_font, 0);
    lv_obj_set_style_text_color(emoji_label_, lvgl_theme->text_color(), 0);
    lv_label_set_text(emoji_label_, FONT_AWESOME_MICROCHIP_AI);
}
#if CONFIG_IDF_TARGET_ESP32P4
#define  MAX_MESSAGES 40
#else
#define  MAX_MESSAGES 20
#endif
void LcdDisplay::SetChatMessage(const char* role, const char* content) {
    if (!setup_ui_called_) {
        ESP_LOGW(TAG, "SetChatMessage('%s', '%s') called before SetupUI() - message will be lost!", role, content);
    }
    DisplayLockGuard lock(this);
    if (content_ == nullptr) {
        if (setup_ui_called_) {
            ESP_LOGW(TAG, "SetChatMessage('%s', '%s') failed: content_ is nullptr (SetupUI() was called but container not created)", role, content);
        }
        return;
    }
    
    // Check if message count exceeds limit
    uint32_t child_count = lv_obj_get_child_cnt(content_);
    if (child_count >= MAX_MESSAGES) {
        // Delete the oldest message (first child object)
        lv_obj_t* first_child = lv_obj_get_child(content_, 0);
        if (first_child != nullptr) {
            lv_obj_del(first_child);
            // Refresh child count after deletion
            child_count = lv_obj_get_child_cnt(content_);
        }
        // Scroll to the last message immediately (get last_child after deletion)
        if (child_count > 0) {
            lv_obj_t* last_child = lv_obj_get_child(content_, child_count - 1);
            if (last_child != nullptr && lv_obj_is_valid(last_child)) {
                lv_obj_scroll_to_view_recursive(last_child, LV_ANIM_OFF);
            }
        }
    }
    
    // Collapse system messages (if it's a system message, check if the last message is also a system message)
    if (strcmp(role, "system") == 0) {
        // Refresh child count to get accurate count after potential deletion above
        child_count = lv_obj_get_child_cnt(content_);
        if (child_count > 0) {
            // Get the last message container
            lv_obj_t* last_container = lv_obj_get_child(content_, child_count - 1);
            if (last_container != nullptr && lv_obj_is_valid(last_container) && lv_obj_get_child_cnt(last_container) > 0) {
                // Get the bubble inside the container
                lv_obj_t* last_bubble = lv_obj_get_child(last_container, 0);
                if (last_bubble != nullptr && lv_obj_is_valid(last_bubble)) {
                    // Check if bubble type is system message
                    void* bubble_type_ptr = lv_obj_get_user_data(last_bubble);
                    if (bubble_type_ptr != nullptr && strcmp((const char*)bubble_type_ptr, "system") == 0) {
                        // If the last message is also a system message, delete it
                        lv_obj_del(last_container);
                    }
                }
            }
        }
    } else {
        // Hide the centered AI logo
        lv_obj_add_flag(emoji_label_, LV_OBJ_FLAG_HIDDEN);
    }

    // Avoid empty message boxes
    if(strlen(content) == 0) {
        return;
    }

    auto lvgl_theme = static_cast<LvglTheme*>(current_theme_);

    // Create a message bubble
    lv_obj_t* msg_bubble = lv_obj_create(content_);
    lv_obj_set_style_radius(msg_bubble, 8, 0);
    lv_obj_set_scrollbar_mode(msg_bubble, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_border_width(msg_bubble, 0, 0);
    lv_obj_set_style_pad_all(msg_bubble, lvgl_theme->spacing(4), 0);

    // Create the message text
    lv_obj_t* msg_text = lv_label_create(msg_bubble);
    lv_label_set_text(msg_text, content);
    
    // Calculate bubble width constraints
    lv_coord_t max_width = LV_HOR_RES * 85 / 100 - 16;  // 85% of screen width
    lv_coord_t min_width = 20;  
    
    // Let LVGL calculate the natural text width first
    lv_obj_set_width(msg_text, LV_SIZE_CONTENT);
    lv_obj_update_layout(msg_text);
    lv_coord_t text_width = lv_obj_get_width(msg_text);
    
    // Ensure text width is not less than minimum width
    if (text_width < min_width) {
        text_width = min_width;
    }

    // Constrain to max width
    lv_coord_t bubble_width = (text_width < max_width) ? text_width : max_width;
    
    // Set message text width
    lv_obj_set_width(msg_text, bubble_width);
    lv_label_set_long_mode(msg_text, LV_LABEL_LONG_WRAP);

    // Set bubble width
    lv_obj_set_width(msg_bubble, bubble_width);
    lv_obj_set_height(msg_bubble, LV_SIZE_CONTENT);

    // Set alignment and style based on message role
    if (strcmp(role, "user") == 0) {
        // User messages are right-aligned with green background
        lv_obj_set_style_bg_color(msg_bubble, lvgl_theme->user_bubble_color(), 0);
        lv_obj_set_style_bg_opa(msg_bubble, LV_OPA_70, 0);
        // Set text color for contrast
        lv_obj_set_style_text_color(msg_text, lvgl_theme->text_color(), 0);
        
        // Set custom attribute to mark bubble type
        lv_obj_set_user_data(msg_bubble, (void*)"user");
        
        // Set appropriate width for content
        lv_obj_set_width(msg_bubble, LV_SIZE_CONTENT);
        lv_obj_set_height(msg_bubble, LV_SIZE_CONTENT);
        
        // Don't grow
        lv_obj_set_style_flex_grow(msg_bubble, 0, 0);
    } else if (strcmp(role, "assistant") == 0) {
        // Assistant messages are left-aligned with white background
        lv_obj_set_style_bg_color(msg_bubble, lvgl_theme->assistant_bubble_color(), 0);
        lv_obj_set_style_bg_opa(msg_bubble, LV_OPA_70, 0);
        // Set text color for contrast
        lv_obj_set_style_text_color(msg_text, lvgl_theme->text_color(), 0);
        
        // Set custom attribute to mark bubble type
        lv_obj_set_user_data(msg_bubble, (void*)"assistant");
        
        // Set appropriate width for content
        lv_obj_set_width(msg_bubble, LV_SIZE_CONTENT);
        lv_obj_set_height(msg_bubble, LV_SIZE_CONTENT);
        
        // Don't grow
        lv_obj_set_style_flex_grow(msg_bubble, 0, 0);
    } else if (strcmp(role, "system") == 0) {
        // System messages are center-aligned with light gray background
        lv_obj_set_style_bg_color(msg_bubble, lvgl_theme->system_bubble_color(), 0);
        lv_obj_set_style_bg_opa(msg_bubble, LV_OPA_70, 0);
        // Set text color for contrast
        lv_obj_set_style_text_color(msg_text, lvgl_theme->system_text_color(), 0);
        
        // Set custom attribute to mark bubble type
        lv_obj_set_user_data(msg_bubble, (void*)"system");
        
        // Set appropriate width for content
        lv_obj_set_width(msg_bubble, LV_SIZE_CONTENT);
        lv_obj_set_height(msg_bubble, LV_SIZE_CONTENT);
        
        // Don't grow
        lv_obj_set_style_flex_grow(msg_bubble, 0, 0);
    }
    
    // Create a full-width container for user messages to ensure right alignment
    if (strcmp(role, "user") == 0) {
        // Create a full-width container
        lv_obj_t* container = lv_obj_create(content_);
        lv_obj_set_width(container, LV_HOR_RES);
        lv_obj_set_height(container, LV_SIZE_CONTENT);
        
        // Make container transparent and borderless
        lv_obj_set_style_bg_opa(container, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(container, 0, 0);
        lv_obj_set_style_pad_all(container, 0, 0);
        
        // Move the message bubble into this container
        lv_obj_set_parent(msg_bubble, container);
        
        // Right align the bubble in the container
        lv_obj_align(msg_bubble, LV_ALIGN_RIGHT_MID, -25, 0);
        
        // Auto-scroll to this container
        lv_obj_scroll_to_view_recursive(container, LV_ANIM_ON);
    } else if (strcmp(role, "system") == 0) {
        // Create full-width container for system messages to ensure center alignment
        lv_obj_t* container = lv_obj_create(content_);
        lv_obj_set_width(container, LV_HOR_RES);
        lv_obj_set_height(container, LV_SIZE_CONTENT);
        
        lv_obj_set_style_bg_opa(container, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(container, 0, 0);
        lv_obj_set_style_pad_all(container, 0, 0);
        
        lv_obj_set_parent(msg_bubble, container);
        lv_obj_align(msg_bubble, LV_ALIGN_CENTER, 0, 0);
        lv_obj_scroll_to_view_recursive(container, LV_ANIM_ON);
    } else {
        // For assistant messages
        // Left align assistant messages
        lv_obj_align(msg_bubble, LV_ALIGN_LEFT_MID, 0, 0);

        // Auto-scroll to the message bubble
        lv_obj_scroll_to_view_recursive(msg_bubble, LV_ANIM_ON);
    }
    
    // Store reference to the latest message label
    chat_message_label_ = msg_text;
}

void LcdDisplay::SetPreviewImage(std::unique_ptr<LvglImage> image) {
    DisplayLockGuard lock(this);
    if (content_ == nullptr) {
        return;
    }

    if (image == nullptr) {
        return;
    }
    
    auto lvgl_theme = static_cast<LvglTheme*>(current_theme_);
    // Create a message bubble for image preview
    lv_obj_t* img_bubble = lv_obj_create(content_);
    lv_obj_set_style_radius(img_bubble, 8, 0);
    lv_obj_set_scrollbar_mode(img_bubble, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_border_width(img_bubble, 0, 0);
    lv_obj_set_style_pad_all(img_bubble, lvgl_theme->spacing(4), 0);
    
    // Set image bubble background color (similar to system message)
    lv_obj_set_style_bg_color(img_bubble, lvgl_theme->assistant_bubble_color(), 0);
    lv_obj_set_style_bg_opa(img_bubble, LV_OPA_70, 0);
    
    // Set custom attribute to mark bubble type
    lv_obj_set_user_data(img_bubble, (void*)"image");

    // Create the image object inside the bubble
    lv_obj_t* preview_image = lv_image_create(img_bubble);
    
    // Calculate appropriate size for the image
    lv_coord_t max_width = LV_HOR_RES * 70 / 100;  // 70% of screen width
    lv_coord_t max_height = LV_VER_RES * 50 / 100; // 50% of screen height
    
    // Calculate zoom factor to fit within maximum dimensions
    auto img_dsc = image->image_dsc();
    lv_coord_t img_width = img_dsc->header.w;
    lv_coord_t img_height = img_dsc->header.h;
    if (img_width == 0 || img_height == 0) {
        img_width = max_width;
        img_height = max_height;
        ESP_LOGW(TAG, "Invalid image dimensions: %ld x %ld, using default dimensions: %ld x %ld", img_width, img_height, max_width, max_height);
    }
    
    lv_coord_t zoom_w = (max_width * 256) / img_width;
    lv_coord_t zoom_h = (max_height * 256) / img_height;
    lv_coord_t zoom = (zoom_w < zoom_h) ? zoom_w : zoom_h;
    
    // Ensure zoom doesn't exceed 256 (100%)
    if (zoom > 256) zoom = 256;
    
    // Set image properties
    lv_image_set_src(preview_image, img_dsc);
    lv_image_set_scale(preview_image, zoom);
    
    // Add event handler to clean up LvglImage when image is deleted
    // We need to transfer ownership of the unique_ptr to the event callback
    LvglImage* raw_image = image.release(); // Release ownership of smart pointer
    lv_obj_add_event_cb(preview_image, [](lv_event_t* e) {
        LvglImage* img = (LvglImage*)lv_event_get_user_data(e);
        if (img != nullptr) {
            delete img; // Properly release memory by deleting LvglImage object
        }
    }, LV_EVENT_DELETE, (void*)raw_image);
    
    // Calculate actual scaled image dimensions
    lv_coord_t scaled_width = (img_width * zoom) / 256;
    lv_coord_t scaled_height = (img_height * zoom) / 256;
    
    // Set bubble size to be 16 pixels larger than the image (8 pixels on each side)
    lv_obj_set_width(img_bubble, scaled_width + 16);
    lv_obj_set_height(img_bubble, scaled_height + 16);
    
    // Don't grow in flex layout
    lv_obj_set_style_flex_grow(img_bubble, 0, 0);
    
    // Center the image within the bubble
    lv_obj_center(preview_image);
    
    // Left align the image bubble like assistant messages
    lv_obj_align(img_bubble, LV_ALIGN_LEFT_MID, 0, 0);

    // Auto-scroll to the image bubble
    lv_obj_scroll_to_view_recursive(img_bubble, LV_ANIM_ON);
}

void LcdDisplay::ClearChatMessages() {
    DisplayLockGuard lock(this);
    if (content_ == nullptr) {
        return;
    }
    
    // Use lv_obj_clean to delete all children of content_ (chat message bubbles)
    lv_obj_clean(content_);
    
    // Reset chat_message_label_ as it has been deleted
    chat_message_label_ = nullptr;
    
    // Show the centered AI logo (emoji_label_) again
    if (emoji_label_ != nullptr) {
        lv_obj_remove_flag(emoji_label_, LV_OBJ_FLAG_HIDDEN);
    }
    
    ESP_LOGI(TAG, "Chat messages cleared");
}
#else
void LcdDisplay::SetupUI() {
    // Prevent duplicate calls - if already called, return early
    if (setup_ui_called_) {
        ESP_LOGW(TAG, "SetupUI() called multiple times, skipping duplicate call");
        return;
    }
    
    Display::SetupUI();  // Mark SetupUI as called
    DisplayLockGuard lock(this);
    LvglTheme* lvgl_theme = static_cast<LvglTheme*>(current_theme_);
    auto text_font = lvgl_theme->text_font()->font();
    auto icon_font = lvgl_theme->icon_font()->font();
    auto large_icon_font = lvgl_theme->large_icon_font()->font();

    auto screen = lv_screen_active();
    lv_obj_set_style_text_font(screen, text_font, 0);
    lv_obj_set_style_text_color(screen, lvgl_theme->text_color(), 0);
    lv_obj_set_style_bg_color(screen, lvgl_theme->background_color(), 0);

    /* Container - used as background */
    container_ = lv_obj_create(screen);
    lv_obj_set_size(container_, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_style_radius(container_, 0, 0);
    lv_obj_set_style_pad_all(container_, 0, 0);
    lv_obj_set_style_border_width(container_, 0, 0);
    lv_obj_set_style_bg_color(container_, lvgl_theme->background_color(), 0);
    lv_obj_set_style_border_color(container_, lvgl_theme->border_color(), 0);

    /* Bottom layer: emoji_box_ - centered display */
    emoji_box_ = lv_obj_create(screen);
    lv_obj_set_size(emoji_box_, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(emoji_box_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(emoji_box_, 0, 0);
    lv_obj_set_style_border_width(emoji_box_, 0, 0);
    lv_obj_align(emoji_box_, LV_ALIGN_CENTER, 0, 0);

    emoji_label_ = lv_label_create(emoji_box_);
    lv_obj_set_style_text_font(emoji_label_, large_icon_font, 0);
    lv_obj_set_style_text_color(emoji_label_, lvgl_theme->text_color(), 0);
    lv_label_set_text(emoji_label_, FONT_AWESOME_MICROCHIP_AI);
    lv_obj_center(emoji_label_);

    emoji_image_ = lv_img_create(emoji_box_);
    lv_obj_center(emoji_image_);
    lv_obj_add_flag(emoji_image_, LV_OBJ_FLAG_HIDDEN);

    /* Middle layer: preview_image_ - centered display */
    preview_image_ = lv_image_create(screen);
    lv_obj_set_size(preview_image_, width_ / 2, height_ / 2);
    lv_obj_align(preview_image_, LV_ALIGN_CENTER, 0, 0);
    lv_obj_add_flag(preview_image_, LV_OBJ_FLAG_HIDDEN);

    /* Layer 1: Top bar - for status icons */
    top_bar_ = lv_obj_create(screen);
    lv_obj_set_size(top_bar_, LV_HOR_RES, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(top_bar_, 0, 0);
    lv_obj_set_style_bg_opa(top_bar_, LV_OPA_50, 0);  // 50% opacity background
    lv_obj_set_style_bg_color(top_bar_, lvgl_theme->background_color(), 0);
    lv_obj_set_style_border_width(top_bar_, 0, 0);
    lv_obj_set_style_pad_all(top_bar_, 0, 0);
    lv_obj_set_style_pad_top(top_bar_, lvgl_theme->spacing(2), 0);
    lv_obj_set_style_pad_bottom(top_bar_, lvgl_theme->spacing(2), 0);
    lv_obj_set_style_pad_left(top_bar_, lvgl_theme->spacing(4), 0);
    lv_obj_set_style_pad_right(top_bar_, lvgl_theme->spacing(4), 0);
    lv_obj_set_flex_flow(top_bar_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(top_bar_, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollbar_mode(top_bar_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_align(top_bar_, LV_ALIGN_TOP_MID, 0, 0);

    // Left icon
    network_label_ = lv_label_create(top_bar_);
    lv_label_set_text(network_label_, "");
    lv_obj_set_style_text_font(network_label_, icon_font, 0);
    lv_obj_set_style_text_color(network_label_, lvgl_theme->text_color(), 0);

    // Right icons container
    lv_obj_t* right_icons = lv_obj_create(top_bar_);
    lv_obj_set_size(right_icons, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(right_icons, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(right_icons, 0, 0);
    lv_obj_set_style_pad_all(right_icons, 0, 0);
    lv_obj_set_flex_flow(right_icons, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(right_icons, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    vision_face_label_ = lv_label_create(right_icons);
    lv_label_set_text(vision_face_label_, "人脸识别：离线");
    lv_obj_set_width(vision_face_label_, LV_HOR_RES * 46 / 100);
    lv_label_set_long_mode(vision_face_label_, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(vision_face_label_, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_color(vision_face_label_, lvgl_theme->text_color(), 0);
    lv_obj_set_style_margin_right(vision_face_label_, 0, 0);

    mute_label_ = lv_label_create(right_icons);
    lv_label_set_text(mute_label_, "");
    lv_obj_set_style_text_font(mute_label_, icon_font, 0);
    lv_obj_set_style_text_color(mute_label_, lvgl_theme->text_color(), 0);

    battery_label_ = lv_label_create(right_icons);
    lv_label_set_text(battery_label_, "");
    lv_obj_set_style_text_font(battery_label_, icon_font, 0);
    lv_obj_set_style_text_color(battery_label_, lvgl_theme->text_color(), 0);
    lv_obj_set_style_margin_left(battery_label_, lvgl_theme->spacing(2), 0);
    lv_obj_move_foreground(vision_face_label_);

    /* Layer 2: Status bar - for center text labels */
    status_bar_ = lv_obj_create(screen);
    lv_obj_set_size(status_bar_, LV_HOR_RES, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(status_bar_, 0, 0);
    lv_obj_set_style_bg_opa(status_bar_, LV_OPA_TRANSP, 0);  // Transparent background
    lv_obj_set_style_border_width(status_bar_, 0, 0);
    lv_obj_set_style_pad_all(status_bar_, 0, 0);
    lv_obj_set_style_pad_top(status_bar_, lvgl_theme->spacing(2), 0);
    lv_obj_set_style_pad_bottom(status_bar_, lvgl_theme->spacing(2), 0);
    lv_obj_set_scrollbar_mode(status_bar_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_layout(status_bar_, LV_LAYOUT_NONE, 0);  // Use absolute positioning
    lv_obj_align(status_bar_, LV_ALIGN_TOP_MID, 0, 0);  // Overlap with top_bar_

    notification_label_ = lv_label_create(status_bar_);
    lv_obj_set_width(notification_label_, LV_HOR_RES * 0.75);
    lv_obj_set_style_text_align(notification_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(notification_label_, lvgl_theme->text_color(), 0);
    lv_label_set_text(notification_label_, "");
    lv_obj_align(notification_label_, LV_ALIGN_CENTER, 0, 0);
    lv_obj_add_flag(notification_label_, LV_OBJ_FLAG_HIDDEN);

    status_label_ = lv_label_create(status_bar_);
    lv_obj_set_width(status_label_, LV_HOR_RES * 0.75);
    lv_label_set_long_mode(status_label_, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_align(status_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(status_label_, lvgl_theme->text_color(), 0);
    lv_label_set_text(status_label_, Lang::Strings::INITIALIZING);
    lv_obj_align(status_label_, LV_ALIGN_CENTER, 0, 0);

#if CONFIG_USE_MULTILINE_CHAT_MESSAGE
    /* Bottom bar - auto height, grows upward with wrapped text */
    bottom_bar_ = lv_obj_create(screen);
    lv_obj_set_width(bottom_bar_, LV_HOR_RES);
    lv_obj_set_height(bottom_bar_, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(bottom_bar_, 0, 0);
    lv_obj_set_style_bg_color(bottom_bar_, lvgl_theme->background_color(), 0);
    lv_obj_set_style_bg_opa(bottom_bar_, LV_OPA_50, 0);
    lv_obj_set_style_text_color(bottom_bar_, lvgl_theme->text_color(), 0);
    lv_obj_set_style_pad_all(bottom_bar_, lvgl_theme->spacing(4), 0);
    lv_obj_set_style_border_width(bottom_bar_, 0, 0);
    lv_obj_set_scrollbar_mode(bottom_bar_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_align(bottom_bar_, LV_ALIGN_BOTTOM_MID, 0, 0);

    /* chat_message_label_ placed in bottom_bar_, multiline wrapped display */
    chat_message_label_ = lv_label_create(bottom_bar_);
    lv_label_set_text(chat_message_label_, "");
    lv_obj_set_width(chat_message_label_, LV_HOR_RES - lvgl_theme->spacing(8));
    lv_label_set_long_mode(chat_message_label_, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(chat_message_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(chat_message_label_, lvgl_theme->text_color(), 0);
    lv_obj_align(chat_message_label_, LV_ALIGN_CENTER, 0, 0);
    lv_obj_add_flag(bottom_bar_, LV_OBJ_FLAG_HIDDEN);  // Hide until there is content
#else
    /* Top layer: Bottom bar - fixed height at bottom */
    bottom_bar_ = lv_obj_create(screen);
    lv_obj_set_size(bottom_bar_, LV_HOR_RES, text_font->line_height + lvgl_theme->spacing(8));
    lv_obj_set_style_radius(bottom_bar_, 0, 0);
    lv_obj_set_style_bg_color(bottom_bar_, lvgl_theme->background_color(), 0);
    lv_obj_set_style_text_color(bottom_bar_, lvgl_theme->text_color(), 0);
    lv_obj_set_style_pad_all(bottom_bar_, 0, 0);
    lv_obj_set_style_pad_left(bottom_bar_, lvgl_theme->spacing(4), 0);
    lv_obj_set_style_pad_right(bottom_bar_, lvgl_theme->spacing(4), 0);
    lv_obj_set_style_border_width(bottom_bar_, 0, 0);
    lv_obj_set_scrollbar_mode(bottom_bar_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_align(bottom_bar_, LV_ALIGN_BOTTOM_MID, 0, 0);

    /* chat_message_label_ placed in bottom_bar_, single-line horizontal scroll */
    chat_message_label_ = lv_label_create(bottom_bar_);
    lv_label_set_text(chat_message_label_, "");
    lv_obj_set_width(chat_message_label_, LV_HOR_RES - lvgl_theme->spacing(8));
    lv_label_set_long_mode(chat_message_label_, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_align(chat_message_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(chat_message_label_, lvgl_theme->text_color(), 0);
    lv_obj_align(chat_message_label_, LV_ALIGN_CENTER, 0, 0);

    // Start scrolling after a delay (short text won't scroll)
    static lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_delay(&a, 1000);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_obj_set_style_anim(chat_message_label_, &a, LV_PART_MAIN);
    lv_obj_set_style_anim_duration(chat_message_label_, lv_anim_speed_clamped(60, 300, 60000), LV_PART_MAIN);
    lv_obj_add_flag(bottom_bar_, LV_OBJ_FLAG_HIDDEN);  // Hide until there is content
#endif

    low_battery_popup_ = lv_obj_create(screen);
    lv_obj_set_scrollbar_mode(low_battery_popup_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_size(low_battery_popup_, LV_HOR_RES * 0.9, text_font->line_height * 2);
    lv_obj_align(low_battery_popup_, LV_ALIGN_BOTTOM_MID, 0, -lvgl_theme->spacing(4));
    lv_obj_set_style_bg_color(low_battery_popup_, lvgl_theme->low_battery_color(), 0);
    lv_obj_set_style_radius(low_battery_popup_, lvgl_theme->spacing(4), 0);
    
    low_battery_label_ = lv_label_create(low_battery_popup_);
    lv_label_set_text(low_battery_label_, Lang::Strings::BATTERY_NEED_CHARGE);
    lv_obj_set_style_text_color(low_battery_label_, lv_color_white(), 0);
    lv_obj_center(low_battery_label_);
    lv_obj_add_flag(low_battery_popup_, LV_OBJ_FLAG_HIDDEN);

#if CONFIG_BOARD_TYPE_ELDERLY_GUARDIAN
    const lv_color_t care_shell = lv_color_hex(0xF4F1EA);
    const lv_color_t care_panel = lv_color_hex(0xFFFFFF);
    const lv_color_t care_header = lv_color_hex(0x14313A);
    const lv_color_t care_accent = lv_color_hex(0x176B5B);
    const lv_color_t care_gold = lv_color_hex(0xF2B36D);
    const lv_color_t care_text = lv_color_hex(0x26312F);
    const lv_color_t care_muted = lv_color_hex(0x64736E);

    lv_obj_set_style_bg_color(container_, care_shell, 0);

    lv_obj_set_size(top_bar_, LV_HOR_RES, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(top_bar_, 0, 0);
    lv_obj_set_style_bg_opa(top_bar_, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(top_bar_, care_header, 0);
    lv_obj_set_style_pad_top(top_bar_, lvgl_theme->spacing(3), 0);
    lv_obj_set_style_pad_bottom(top_bar_, lvgl_theme->spacing(3), 0);
    lv_obj_set_style_pad_left(top_bar_, lvgl_theme->spacing(5), 0);
    lv_obj_set_style_pad_right(top_bar_, lvgl_theme->spacing(5), 0);
    lv_obj_align(top_bar_, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_text_color(network_label_, lv_color_hex(0xEAF6F0), 0);
    lv_obj_set_style_text_color(vision_face_label_, lv_color_hex(0xBFD7D8), 0);
    lv_obj_set_style_text_color(mute_label_, lv_color_hex(0xEAF6F0), 0);
    lv_obj_set_style_text_color(battery_label_, lv_color_hex(0xEAF6F0), 0);

    lv_obj_set_width(status_bar_, width_ * 72 / 100);
    lv_obj_set_style_pad_top(status_bar_, lvgl_theme->spacing(4), 0);
    lv_obj_set_style_pad_bottom(status_bar_, lvgl_theme->spacing(2), 0);
    lv_obj_align(status_bar_, LV_ALIGN_TOP_MID, 0, lvgl_theme->spacing(2));
    lv_obj_set_style_text_color(status_label_, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_color(notification_label_, lv_color_hex(0xFFFFFF), 0);

    side_bar_ = lv_obj_create(screen);
    lv_obj_set_size(side_bar_, width_ * 82 / 100, height_ * 54 / 100);
    lv_obj_set_style_radius(side_bar_, 12, 0);
    lv_obj_set_style_bg_color(side_bar_, care_panel, 0);
    lv_obj_set_style_bg_opa(side_bar_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(side_bar_, 1, 0);
    lv_obj_set_style_border_color(side_bar_, lv_color_hex(0xD9DDD4), 0);
    lv_obj_set_style_pad_top(side_bar_, lvgl_theme->spacing(3), 0);
    lv_obj_set_style_pad_bottom(side_bar_, lvgl_theme->spacing(3), 0);
    lv_obj_set_style_pad_left(side_bar_, lvgl_theme->spacing(4), 0);
    lv_obj_set_style_pad_right(side_bar_, lvgl_theme->spacing(4), 0);
    lv_obj_set_style_shadow_width(side_bar_, 10, 0);
    lv_obj_set_style_shadow_opa(side_bar_, LV_OPA_10, 0);
    lv_obj_set_style_shadow_color(side_bar_, lv_color_hex(0x223A31), 0);
    lv_obj_align(side_bar_, LV_ALIGN_CENTER, 0, lvgl_theme->spacing(5));

    family_message_badge_label_ = lv_label_create(side_bar_);
    const int initial_family_message_count = family_message_count_.load();
    char family_message_text[32];
    std::snprintf(family_message_text,
                  sizeof(family_message_text),
                  "家属留言 %d",
                  initial_family_message_count);
    lv_label_set_text(family_message_badge_label_, family_message_text);
    lv_obj_set_style_text_color(family_message_badge_label_, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_color(family_message_badge_label_, care_accent, 0);
    lv_obj_set_style_bg_opa(family_message_badge_label_, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(family_message_badge_label_, 999, 0);
    lv_obj_set_style_pad_top(family_message_badge_label_, lvgl_theme->spacing(2), 0);
    lv_obj_set_style_pad_bottom(family_message_badge_label_, lvgl_theme->spacing(2), 0);
    lv_obj_set_style_pad_left(family_message_badge_label_, lvgl_theme->spacing(3), 0);
    lv_obj_set_style_pad_right(family_message_badge_label_, lvgl_theme->spacing(3), 0);
    lv_obj_align(family_message_badge_label_, LV_ALIGN_TOP_RIGHT, 0, 0);
    if (initial_family_message_count <= 0) {
        lv_obj_add_flag(family_message_badge_label_, LV_OBJ_FLAG_HIDDEN);
    }

    hero_title_label_ = lv_label_create(side_bar_);
    lv_obj_set_style_text_font(hero_title_label_, &font_puhui_basic_20_4, 0);
    lv_label_set_text(hero_title_label_, "小智照护");
    lv_obj_set_style_text_color(hero_title_label_, care_accent, 0);
    lv_obj_set_style_text_align(hero_title_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(hero_title_label_, width_ * 3 / 4);
    lv_obj_align(hero_title_label_, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_add_flag(hero_title_label_, LV_OBJ_FLAG_HIDDEN);

    hero_hint_label_ = lv_label_create(side_bar_);
    lv_label_set_text(hero_hint_label_, "语音 · 提醒 · 看护");
    lv_obj_set_width(hero_hint_label_, width_ * 3 / 4);
    lv_obj_set_style_text_color(hero_hint_label_, care_muted, 0);
    lv_obj_set_style_text_align(hero_hint_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align_to(hero_hint_label_, hero_title_label_, LV_ALIGN_OUT_BOTTOM_MID, 0, 0);
    lv_obj_add_flag(hero_hint_label_, LV_OBJ_FLAG_HIDDEN);

    state_badge_label_ = lv_label_create(side_bar_);
    lv_label_set_text(state_badge_label_, "初始化");
    lv_obj_set_width(state_badge_label_, width_ * 58 / 100);
    lv_label_set_long_mode(state_badge_label_, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_color(state_badge_label_, care_text, 0);
    lv_obj_set_style_text_align(state_badge_label_, LV_TEXT_ALIGN_CENTER, 0);

    state_pulse_obj_ = lv_obj_create(side_bar_);
    lv_obj_set_size(state_pulse_obj_, 8, 8);
    lv_obj_set_style_radius(state_pulse_obj_, 999, 0);
    lv_obj_set_style_border_width(state_pulse_obj_, 0, 0);
    lv_obj_set_style_bg_color(state_pulse_obj_, care_gold, 0);
    lv_obj_set_style_bg_opa(state_pulse_obj_, LV_OPA_COVER, 0);

    static lv_anim_t pulse_anim;
    lv_anim_init(&pulse_anim);
    lv_anim_set_var(&pulse_anim, state_pulse_obj_);
    lv_anim_set_exec_cb(&pulse_anim, [](void* obj, int32_t value) {
        lv_obj_set_style_opa(static_cast<lv_obj_t*>(obj), static_cast<lv_opa_t>(value), 0);
    });
    lv_anim_set_values(&pulse_anim, LV_OPA_40, LV_OPA_COVER);
    lv_anim_set_duration(&pulse_anim, 850);
    lv_anim_set_playback_duration(&pulse_anim, 850);
    lv_anim_set_repeat_count(&pulse_anim, LV_ANIM_REPEAT_INFINITE);
    lv_anim_start(&pulse_anim);

    lv_obj_set_parent(emoji_box_, side_bar_);
    lv_obj_set_style_bg_opa(emoji_box_, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(emoji_box_, lv_color_hex(0xEEF5EE), 0);
    lv_obj_set_style_radius(emoji_box_, 999, 0);
    lv_obj_set_style_pad_top(emoji_box_, lvgl_theme->spacing(5), 0);
    lv_obj_set_style_pad_bottom(emoji_box_, lvgl_theme->spacing(5), 0);
    lv_obj_set_style_pad_left(emoji_box_, lvgl_theme->spacing(7), 0);
    lv_obj_set_style_pad_right(emoji_box_, lvgl_theme->spacing(7), 0);
    lv_obj_set_style_shadow_width(emoji_box_, 8, 0);
    lv_obj_set_style_shadow_opa(emoji_box_, LV_OPA_10, 0);
    lv_obj_set_style_shadow_color(emoji_box_, lv_color_hex(0x223A31), 0);
    lv_obj_align(emoji_box_, LV_ALIGN_CENTER, 0, -lvgl_theme->spacing(4));
    lv_obj_set_style_text_font(emoji_label_, large_icon_font, 0);
    lv_obj_set_style_text_color(emoji_label_, care_accent, 0);
    lv_label_set_text(emoji_label_, FONT_AWESOME_MICROCHIP_AI);
    lv_obj_center(emoji_label_);

    lv_obj_align_to(state_badge_label_, emoji_box_, LV_ALIGN_OUT_BOTTOM_MID, 0, lvgl_theme->spacing(4));
    lv_obj_align_to(state_pulse_obj_, state_badge_label_, LV_ALIGN_OUT_LEFT_MID, -lvgl_theme->spacing(2), 0);

    lv_obj_set_width(bottom_bar_, width_ * 82 / 100);
    lv_obj_set_style_radius(bottom_bar_, 10, 0);
    lv_obj_set_style_bg_opa(bottom_bar_, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(bottom_bar_, care_panel, 0);
    lv_obj_set_style_border_width(bottom_bar_, 1, 0);
    lv_obj_set_style_border_color(bottom_bar_, lv_color_hex(0xD9DDD4), 0);
    lv_obj_set_style_pad_top(bottom_bar_, lvgl_theme->spacing(3), 0);
    lv_obj_set_style_pad_bottom(bottom_bar_, lvgl_theme->spacing(3), 0);
    lv_obj_set_style_pad_left(bottom_bar_, lvgl_theme->spacing(5), 0);
    lv_obj_set_style_pad_right(bottom_bar_, lvgl_theme->spacing(5), 0);
    lv_obj_align(bottom_bar_, LV_ALIGN_BOTTOM_MID, 0, -lvgl_theme->spacing(5));

    lv_obj_set_width(chat_message_label_, width_ * 78 / 100);
    lv_obj_set_style_text_color(chat_message_label_, care_text, 0);
#endif
}

void LcdDisplay::SetPreviewImage(std::unique_ptr<LvglImage> image) {
    DisplayLockGuard lock(this);
    if (preview_image_ == nullptr) {
        ESP_LOGE(TAG, "Preview image is not initialized");
        return;
    }

    if (image == nullptr) {
        esp_timer_stop(preview_timer_);
        lv_obj_remove_flag(emoji_box_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(preview_image_, LV_OBJ_FLAG_HIDDEN);
        preview_image_cached_.reset();
        if (gif_controller_) {
            gif_controller_->Start();
        }
        return;
    }

    preview_image_cached_ = std::move(image);
    auto img_dsc = preview_image_cached_->image_dsc();
    lv_image_set_src(preview_image_, img_dsc);
    if (img_dsc->header.w > 0 && img_dsc->header.h > 0) {
        // zoom factor 0.5
        lv_image_set_scale(preview_image_, 128 * width_ / img_dsc->header.w);
    }

    // Hide emoji_box_
    if (gif_controller_) {
        gif_controller_->Stop();
    }
    lv_obj_add_flag(emoji_box_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(preview_image_, LV_OBJ_FLAG_HIDDEN);
    esp_timer_stop(preview_timer_);
    ESP_ERROR_CHECK(esp_timer_start_once(preview_timer_, PREVIEW_IMAGE_DURATION_MS * 1000));
}

void LcdDisplay::SetStatus(const char* status) {
    if (!setup_ui_called_) {
        ESP_LOGW(TAG, "SetStatus('%s') called before SetupUI() - message will be lost!", status);
    }
    DisplayLockGuard lock(this);
    if (status_label_ == nullptr) {
        if (setup_ui_called_) {
            ESP_LOGW(TAG, "SetStatus('%s') failed: status_label_ is nullptr (SetupUI() was called but label not created)", status);
        }
        return;
    }
    lv_label_set_text(status_label_, status);
    lv_obj_remove_flag(status_label_, LV_OBJ_FLAG_HIDDEN);
    if (notification_label_ != nullptr) {
        lv_obj_add_flag(notification_label_, LV_OBJ_FLAG_HIDDEN);
    }
    SetMainStateVisualLocked(status);
    last_status_update_time_ = std::chrono::system_clock::now();
}

void LcdDisplay::ShowCountdown(const char* title, const char* message, int64_t seconds_remaining) {
    if (!setup_ui_called_) {
        ESP_LOGW(TAG, "ShowCountdown('%s') called before SetupUI() - countdown will be lost!", title ? title : "");
    }
    if (seconds_remaining < 0) {
        seconds_remaining = 0;
    }

    DisplayLockGuard lock(this);
    countdown_total_seconds_ = seconds_remaining > 0 ? seconds_remaining : 1;
    countdown_end_epoch_ = static_cast<int64_t>(time(nullptr)) + seconds_remaining;

    if (hero_title_label_ != nullptr) {
        lv_obj_add_flag(hero_title_label_, LV_OBJ_FLAG_HIDDEN);
    }
    if (hero_hint_label_ != nullptr) {
        lv_obj_add_flag(hero_hint_label_, LV_OBJ_FLAG_HIDDEN);
    }
    if (state_badge_label_ != nullptr) {
        lv_label_set_text(state_badge_label_, "任务进行中");
    }
    if (state_pulse_obj_ != nullptr) {
        lv_obj_set_style_bg_color(state_pulse_obj_, lv_color_hex(0x2AA8C6), 0);
    }
    if (countdown_title_label_ != nullptr) {
        lv_label_set_text(countdown_title_label_, (title != nullptr && title[0] != '\0') ? title : "倒计时");
    }
    if (countdown_message_label_ != nullptr) {
        lv_label_set_text(countdown_message_label_, (message != nullptr) ? message : "");
    }
    if (emoji_box_ != nullptr) {
        lv_obj_remove_flag(emoji_box_, LV_OBJ_FLAG_HIDDEN);
    }
    if (countdown_panel_ != nullptr) {
        lv_obj_add_flag(countdown_panel_, LV_OBJ_FLAG_HIDDEN);
    }
    if (chat_message_label_ != nullptr && message != nullptr && message[0] != '\0') {
        lv_label_set_text(chat_message_label_, message);
    }
    if (bottom_bar_ != nullptr && message != nullptr && message[0] != '\0' && !hide_subtitle_) {
        lv_obj_remove_flag(bottom_bar_, LV_OBJ_FLAG_HIDDEN);
    }
    UpdateCountdownUiLocked();

    if (countdown_timer_ != nullptr) {
        esp_timer_stop(countdown_timer_);
        if (seconds_remaining > 0) {
            ESP_ERROR_CHECK(esp_timer_start_periodic(countdown_timer_, 1000 * 1000));
        }
    }
}

void LcdDisplay::ShowTaskProgress(const char* title, const char* message, int current, int total) {
    if (!setup_ui_called_) {
        ESP_LOGW(TAG, "ShowTaskProgress('%s') called before SetupUI() - progress will be lost!", title ? title : "");
    }
    if (total <= 0) {
        total = 1;
    }
    if (current < 0) {
        current = 0;
    }
    if (current > total) {
        current = total;
    }

    DisplayLockGuard lock(this);
    countdown_end_epoch_ = 0;
    countdown_total_seconds_ = 0;

    if (hero_title_label_ != nullptr) {
        lv_obj_add_flag(hero_title_label_, LV_OBJ_FLAG_HIDDEN);
    }
    if (hero_hint_label_ != nullptr) {
        lv_obj_add_flag(hero_hint_label_, LV_OBJ_FLAG_HIDDEN);
    }
    if (state_badge_label_ != nullptr) {
        lv_label_set_text(state_badge_label_, "任务进行中");
    }
    if (state_pulse_obj_ != nullptr) {
        lv_obj_set_style_bg_color(state_pulse_obj_, lv_color_hex(0x2AA8C6), 0);
    }
    if (countdown_title_label_ != nullptr) {
        lv_label_set_text(countdown_title_label_, (title != nullptr && title[0] != '\0') ? title : "任务进度");
    }
    if (countdown_time_label_ != nullptr) {
        char ratio[24] = {0};
        std::snprintf(ratio, sizeof(ratio), "%d/%d", current, total);
        lv_label_set_text(countdown_time_label_, ratio);
    }
    if (countdown_message_label_ != nullptr) {
        lv_label_set_text(countdown_message_label_, (message != nullptr) ? message : "");
    }
    if (countdown_bar_ != nullptr) {
        const int percent = (current * 100 + total / 2) / total;
        lv_bar_set_value(countdown_bar_, percent, LV_ANIM_ON);
    }
    if (emoji_box_ != nullptr) {
        lv_obj_remove_flag(emoji_box_, LV_OBJ_FLAG_HIDDEN);
    }
    if (countdown_panel_ != nullptr) {
        lv_obj_remove_flag(countdown_panel_, LV_OBJ_FLAG_HIDDEN);
    }
    if (chat_message_label_ != nullptr && message != nullptr && message[0] != '\0') {
        lv_label_set_text(chat_message_label_, message);
    }
    if (bottom_bar_ != nullptr && message != nullptr && message[0] != '\0' && !hide_subtitle_) {
        lv_obj_remove_flag(bottom_bar_, LV_OBJ_FLAG_HIDDEN);
    }
    if (countdown_timer_ != nullptr) {
        esp_timer_stop(countdown_timer_);
    }
}

void LcdDisplay::HideCountdown() {
    DisplayLockGuard lock(this);
    if (countdown_timer_ != nullptr) {
        esp_timer_stop(countdown_timer_);
    }
    HideCountdownLocked();
}

void LcdDisplay::SetFaceRecognitionStatus(const char* status) {
    if (!setup_ui_called_) {
        ESP_LOGW(TAG, "SetFaceRecognitionStatus('%s') called before SetupUI() - status will be lost!",
                 status ? status : "");
        return;
    }

    DisplayLockGuard lock(this);
    if (vision_face_label_ == nullptr) {
        return;
    }

    std::string text = "人脸识别：";
    text += (status != nullptr && status[0] != '\0') ? status : "未知";
    lv_label_set_text(vision_face_label_, text.c_str());
}

void LcdDisplay::SetFamilyMessageCount(int count) {
    const int safe_count = std::max(0, count);
    family_message_count_.store(safe_count);
    if (!setup_ui_called_) {
        return;
    }

    DisplayLockGuard lock(this);
    if (family_message_badge_label_ == nullptr) {
        return;
    }
    if (safe_count <= 0) {
        lv_obj_add_flag(family_message_badge_label_, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    char text[32];
    std::snprintf(text, sizeof(text), "家属留言 %d", safe_count);
    lv_label_set_text(family_message_badge_label_, text);
    lv_obj_remove_flag(family_message_badge_label_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(family_message_badge_label_);
}

void LcdDisplay::SetChatMessage(const char* role, const char* content) {
    if (!setup_ui_called_) {
        ESP_LOGW(TAG, "SetChatMessage('%s', '%s') called before SetupUI() - message will be lost!", role, content);
    }
    DisplayLockGuard lock(this);
    if (chat_message_label_ == nullptr) {
        if (setup_ui_called_) {
            ESP_LOGW(TAG, "SetChatMessage('%s', '%s') failed: chat_message_label_ is nullptr (SetupUI() was called but label not created)", role, content);
        }
        return;
    }
    lv_label_set_text(chat_message_label_, content);
    // Show bottom_bar_ only when there is content (and subtitle is not globally hidden)
    if (bottom_bar_ != nullptr) {
        if (content == nullptr || content[0] == '\0') {
            lv_obj_add_flag(bottom_bar_, LV_OBJ_FLAG_HIDDEN);
        } else if (!hide_subtitle_) {
            lv_obj_remove_flag(bottom_bar_, LV_OBJ_FLAG_HIDDEN);
        }
    }
#if CONFIG_USE_MULTILINE_CHAT_MESSAGE
    // Re-align bottom_bar_ after text change so it stays anchored to the bottom
    // as its height adapts to the wrapped content.
    if (bottom_bar_ != nullptr) {
        lv_obj_align(bottom_bar_, LV_ALIGN_BOTTOM_MID, 0, 0);
    }
#endif
}

void LcdDisplay::ClearChatMessages() {
    DisplayLockGuard lock(this);
    // In non-wechat mode, just clear the chat message label and hide the bar
    if (chat_message_label_ != nullptr) {
        lv_label_set_text(chat_message_label_, "");
    }
    if (bottom_bar_ != nullptr) {
        lv_obj_add_flag(bottom_bar_, LV_OBJ_FLAG_HIDDEN);
    }
}
#endif

void LcdDisplay::EnsureSettingsPage() {
    if (settings_root_ != nullptr) {
        return;
    }

    LvglTheme* lvgl_theme = static_cast<LvglTheme*>(current_theme_);
    auto text_font = lvgl_theme->text_font()->font();
    auto icon_font = lvgl_theme->icon_font()->font();

    settings_root_ = lv_obj_create(lv_screen_active());
    lv_obj_set_size(settings_root_, width_, height_);
    lv_obj_set_style_radius(settings_root_, 0, 0);
    lv_obj_set_style_border_width(settings_root_, 0, 0);
    lv_obj_set_style_pad_all(settings_root_, 0, 0);
    lv_obj_set_style_bg_color(settings_root_, lv_color_hex(0xF4F1EA), 0);
    lv_obj_set_style_bg_opa(settings_root_, LV_OPA_COVER, 0);
    lv_obj_set_scrollbar_mode(settings_root_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(settings_root_, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t* header_band = lv_obj_create(settings_root_);
    lv_obj_set_size(header_band, width_, 62);
    lv_obj_set_style_radius(header_band, 0, 0);
    lv_obj_set_style_border_width(header_band, 0, 0);
    lv_obj_set_style_bg_color(header_band, lv_color_hex(0x14313A), 0);
    lv_obj_set_style_bg_opa(header_band, LV_OPA_COVER, 0);
    lv_obj_align(header_band, LV_ALIGN_TOP_MID, 0, 0);

    lv_obj_t* status_chip = lv_obj_create(settings_root_);
    lv_obj_set_size(status_chip, 72, 24);
    lv_obj_set_style_radius(status_chip, 999, 0);
    lv_obj_set_style_border_width(status_chip, 0, 0);
    lv_obj_set_style_bg_color(status_chip, lv_color_hex(0xF2B36D), 0);
    lv_obj_set_style_bg_opa(status_chip, LV_OPA_COVER, 0);
    lv_obj_align(status_chip, LV_ALIGN_TOP_RIGHT, -12, 14);

    lv_obj_t* status_chip_label = lv_label_create(status_chip);
    lv_obj_set_style_text_font(status_chip_label, text_font, 0);
    lv_obj_set_style_text_color(status_chip_label, lv_color_hex(0x2E1F0B), 0);
    lv_label_set_text(status_chip_label, "CARE");
    lv_obj_center(status_chip_label);

    settings_title_label_ = lv_label_create(settings_root_);
    lv_obj_set_style_text_font(settings_title_label_, text_font, 0);
    lv_obj_set_style_text_color(settings_title_label_, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_text(settings_title_label_, "设置中心");
    lv_obj_align(settings_title_label_, LV_ALIGN_TOP_LEFT, 14, 11);

    settings_subtitle_label_ = lv_label_create(settings_root_);
    lv_obj_set_style_text_font(settings_subtitle_label_, text_font, 0);
    lv_obj_set_style_text_color(settings_subtitle_label_, lv_color_hex(0xBFD7D8), 0);
    lv_label_set_text(settings_subtitle_label_, "照护状态与设备控制");
    lv_obj_align(settings_subtitle_label_, LV_ALIGN_TOP_LEFT, 14, 36);

    settings_menu_box_ = lv_obj_create(settings_root_);
    lv_obj_set_size(settings_menu_box_, width_ - 24, height_ - 92);
    lv_obj_set_style_radius(settings_menu_box_, 10, 0);
    lv_obj_set_style_bg_color(settings_menu_box_, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(settings_menu_box_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(settings_menu_box_, 1, 0);
    lv_obj_set_style_border_color(settings_menu_box_, lv_color_hex(0xD9DDD4), 0);
    lv_obj_set_style_pad_all(settings_menu_box_, 7, 0);
    lv_obj_set_scrollbar_mode(settings_menu_box_, LV_SCROLLBAR_MODE_ACTIVE);
    lv_obj_set_scroll_dir(settings_menu_box_, LV_DIR_VER);
    lv_obj_align(settings_menu_box_, LV_ALIGN_BOTTOM_MID, 0, -22);

    settings_action_button_ = lv_obj_create(settings_menu_box_);
    lv_obj_set_size(settings_action_button_, 124, 32);
    lv_obj_set_style_radius(settings_action_button_, 8, 0);
    lv_obj_set_style_border_width(settings_action_button_, 1, 0);
    lv_obj_set_style_pad_all(settings_action_button_, 0, 0);
    lv_obj_set_scrollbar_mode(settings_action_button_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_align(settings_action_button_, LV_ALIGN_TOP_MID, 0, 5);
    lv_obj_add_flag(settings_action_button_, LV_OBJ_FLAG_HIDDEN);

    settings_action_label_ = lv_label_create(settings_action_button_);
    lv_obj_set_style_text_font(settings_action_label_, text_font, 0);
    lv_label_set_text(settings_action_label_, "");
    lv_obj_center(settings_action_label_);

    const int card_width = width_ - 46;
    const int card_height = 38;
    for (size_t i = 0; i < SETTINGS_UI_MAX_ITEMS; ++i) {
        settings_item_cards_[i] = lv_obj_create(settings_menu_box_);
        lv_obj_set_size(settings_item_cards_[i], card_width, card_height);
        lv_obj_set_style_radius(settings_item_cards_[i], 8, 0);
        lv_obj_set_style_border_width(settings_item_cards_[i], 1, 0);
        lv_obj_set_style_pad_left(settings_item_cards_[i], 8, 0);
        lv_obj_set_scrollbar_mode(settings_item_cards_[i], LV_SCROLLBAR_MODE_OFF);
        lv_obj_align(settings_item_cards_[i], LV_ALIGN_TOP_MID, 0, 6 + static_cast<int>(i) * (card_height + 7));

        settings_item_index_labels_[i] = lv_label_create(settings_item_cards_[i]);
        lv_obj_set_style_text_font(settings_item_index_labels_[i], text_font, 0);
        lv_obj_set_style_text_color(settings_item_index_labels_[i], lv_color_hex(0x5E6A63), 0);
        lv_label_set_text(settings_item_index_labels_[i], "");
        lv_obj_align(settings_item_index_labels_[i], LV_ALIGN_LEFT_MID, 0, 0);

        settings_item_labels_[i] = lv_label_create(settings_item_cards_[i]);
        lv_obj_set_width(settings_item_labels_[i], card_width - 52);
        lv_label_set_long_mode(settings_item_labels_[i], LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_font(settings_item_labels_[i], text_font, 0);
        lv_obj_set_style_text_color(settings_item_labels_[i], lv_color_hex(0x26312F), 0);
        lv_label_set_text(settings_item_labels_[i], "");
        lv_obj_align(settings_item_labels_[i], LV_ALIGN_LEFT_MID, 34, 0);
    }

    settings_detail_box_ = lv_obj_create(settings_root_);
    lv_obj_set_size(settings_detail_box_, width_ - 24, height_ - 92);
    lv_obj_set_style_radius(settings_detail_box_, 10, 0);
    lv_obj_set_style_bg_color(settings_detail_box_, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(settings_detail_box_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(settings_detail_box_, 1, 0);
    lv_obj_set_style_border_color(settings_detail_box_, lv_color_hex(0xC7D5CA), 0);
    lv_obj_set_style_pad_all(settings_detail_box_, 12, 0);
    lv_obj_set_scrollbar_mode(settings_detail_box_, LV_SCROLLBAR_MODE_ACTIVE);
    lv_obj_set_scroll_dir(settings_detail_box_, LV_DIR_VER);
    lv_obj_align(settings_detail_box_, LV_ALIGN_BOTTOM_MID, 0, -22);
    lv_obj_add_flag(settings_detail_box_, LV_OBJ_FLAG_HIDDEN);

    settings_detail_label_ = lv_label_create(settings_detail_box_);
    lv_obj_set_width(settings_detail_label_, width_ - 52);
    lv_obj_set_style_text_font(settings_detail_label_, text_font, 0);
    lv_obj_set_style_text_color(settings_detail_label_, lv_color_hex(0x26312F), 0);
    lv_label_set_long_mode(settings_detail_label_, LV_LABEL_LONG_WRAP);
    lv_label_set_text(settings_detail_label_, "");
    lv_obj_align(settings_detail_label_, LV_ALIGN_TOP_LEFT, 0, 0);

    settings_modal_mask_ = lv_obj_create(settings_root_);
    lv_obj_set_size(settings_modal_mask_, width_, height_);
    lv_obj_set_style_radius(settings_modal_mask_, 0, 0);
    lv_obj_set_style_border_width(settings_modal_mask_, 0, 0);
    lv_obj_set_style_pad_all(settings_modal_mask_, 0, 0);
    lv_obj_set_style_bg_color(settings_modal_mask_, lv_color_hex(0x14313A), 0);
    lv_obj_set_style_bg_opa(settings_modal_mask_, LV_OPA_70, 0);
    lv_obj_set_scrollbar_mode(settings_modal_mask_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(settings_modal_mask_, LV_OBJ_FLAG_HIDDEN);

    settings_modal_box_ = lv_obj_create(settings_modal_mask_);
    lv_obj_set_size(settings_modal_box_, width_ - 36, 164);
    lv_obj_set_style_radius(settings_modal_box_, 12, 0);
    lv_obj_set_style_border_width(settings_modal_box_, 2, 0);
    lv_obj_set_style_border_color(settings_modal_box_, lv_color_hex(0xE95555), 0);
    lv_obj_set_style_bg_color(settings_modal_box_, lv_color_hex(0xFFF8F2), 0);
    lv_obj_set_style_bg_opa(settings_modal_box_, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(settings_modal_box_, 12, 0);
    lv_obj_set_scrollbar_mode(settings_modal_box_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_align(settings_modal_box_, LV_ALIGN_CENTER, 0, 0);

    settings_modal_title_label_ = lv_label_create(settings_modal_box_);
    lv_obj_set_style_text_font(settings_modal_title_label_, text_font, 0);
    lv_obj_set_style_text_color(settings_modal_title_label_, lv_color_hex(0x4A1E1E), 0);
    lv_label_set_text(settings_modal_title_label_, "");
    lv_obj_align(settings_modal_title_label_, LV_ALIGN_TOP_LEFT, 0, 0);

    settings_modal_body_label_ = lv_label_create(settings_modal_box_);
    lv_obj_set_width(settings_modal_body_label_, width_ - 62);
    lv_obj_set_style_text_font(settings_modal_body_label_, text_font, 0);
    lv_obj_set_style_text_color(settings_modal_body_label_, lv_color_hex(0x5D514B), 0);
    lv_label_set_long_mode(settings_modal_body_label_, LV_LABEL_LONG_WRAP);
    lv_label_set_text(settings_modal_body_label_, "");
    lv_obj_align(settings_modal_body_label_, LV_ALIGN_TOP_LEFT, 0, 34);

    settings_modal_confirm_button_ = lv_obj_create(settings_modal_box_);
    lv_obj_set_size(settings_modal_confirm_button_, (width_ - 78) / 2, 32);
    lv_obj_set_style_radius(settings_modal_confirm_button_, 999, 0);
    lv_obj_set_style_border_width(settings_modal_confirm_button_, 0, 0);
    lv_obj_set_style_bg_color(settings_modal_confirm_button_, lv_color_hex(0xD83B3B), 0);
    lv_obj_set_style_bg_opa(settings_modal_confirm_button_, LV_OPA_COVER, 0);
    lv_obj_align(settings_modal_confirm_button_, LV_ALIGN_BOTTOM_LEFT, 0, 0);

    settings_modal_confirm_label_ = lv_label_create(settings_modal_confirm_button_);
    lv_obj_set_style_text_font(settings_modal_confirm_label_, text_font, 0);
    lv_obj_set_style_text_color(settings_modal_confirm_label_, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_text(settings_modal_confirm_label_, "");
    lv_obj_center(settings_modal_confirm_label_);

    settings_modal_cancel_button_ = lv_obj_create(settings_modal_box_);
    lv_obj_set_size(settings_modal_cancel_button_, (width_ - 78) / 2, 32);
    lv_obj_set_style_radius(settings_modal_cancel_button_, 999, 0);
    lv_obj_set_style_border_width(settings_modal_cancel_button_, 1, 0);
    lv_obj_set_style_border_color(settings_modal_cancel_button_, lv_color_hex(0xA7B4AA), 0);
    lv_obj_set_style_bg_color(settings_modal_cancel_button_, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(settings_modal_cancel_button_, LV_OPA_COVER, 0);
    lv_obj_align(settings_modal_cancel_button_, LV_ALIGN_BOTTOM_RIGHT, 0, 0);

    settings_modal_cancel_label_ = lv_label_create(settings_modal_cancel_button_);
    lv_obj_set_style_text_font(settings_modal_cancel_label_, text_font, 0);
    lv_obj_set_style_text_color(settings_modal_cancel_label_, lv_color_hex(0x26312F), 0);
    lv_label_set_text(settings_modal_cancel_label_, "");
    lv_obj_center(settings_modal_cancel_label_);

    settings_footer_label_ = lv_label_create(settings_root_);
    lv_obj_set_style_text_font(settings_footer_label_, icon_font, 0);
    lv_obj_set_style_text_color(settings_footer_label_, lv_color_hex(0x64736E), 0);
    lv_label_set_text(settings_footer_label_, "");
    lv_obj_align(settings_footer_label_, LV_ALIGN_BOTTOM_MID, 0, -4);
}

void LcdDisplay::ShowSettingsMenu(const char* title,
                                  const char* const* items,
                                  size_t item_count,
                                  size_t selected_index,
                                  const char* hint) {
    DisplayLockGuard lock(this);
    EnsureSettingsPage();

    lv_obj_remove_flag(settings_root_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(settings_menu_box_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(settings_action_button_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(settings_detail_box_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(settings_modal_mask_, LV_OBJ_FLAG_HIDDEN);

    lv_label_set_text(settings_title_label_, title ? title : "设置中心");
    lv_label_set_text(settings_subtitle_label_, "KEY3/KEY1 选择 · KEY2 进入");
    lv_label_set_text(settings_footer_label_, hint ? hint : "");

    const size_t shown_count = std::min(item_count, static_cast<size_t>(SETTINGS_UI_MAX_ITEMS));
    for (size_t i = 0; i < SETTINGS_UI_MAX_ITEMS; ++i) {
        if (i >= shown_count) {
            lv_obj_add_flag(settings_item_cards_[i], LV_OBJ_FLAG_HIDDEN);
            continue;
        }

        lv_obj_remove_flag(settings_item_cards_[i], LV_OBJ_FLAG_HIDDEN);
        lv_obj_align(settings_item_cards_[i], LV_ALIGN_TOP_MID, 0, 6 + static_cast<int>(i) * 45);
        char index_text[8] = {0};
        std::snprintf(index_text, sizeof(index_text), "%02u", static_cast<unsigned>(i + 1));
        lv_label_set_text(settings_item_index_labels_[i], index_text);
        lv_label_set_text(settings_item_labels_[i], items[i] ? items[i] : "");
        if (i == selected_index) {
            lv_obj_set_style_bg_color(settings_item_cards_[i], lv_color_hex(0x176B5B), 0);
            lv_obj_set_style_bg_opa(settings_item_cards_[i], LV_OPA_COVER, 0);
            lv_obj_set_style_border_color(settings_item_cards_[i], lv_color_hex(0xF2B36D), 0);
            lv_obj_set_style_text_color(settings_item_index_labels_[i], lv_color_hex(0xFAD7A4), 0);
            lv_obj_set_style_text_color(settings_item_labels_[i], lv_color_hex(0xFFFFFF), 0);
        } else {
            lv_obj_set_style_bg_color(settings_item_cards_[i], lv_color_hex(0xF8FAF6), 0);
            lv_obj_set_style_bg_opa(settings_item_cards_[i], LV_OPA_COVER, 0);
            lv_obj_set_style_border_color(settings_item_cards_[i], lv_color_hex(0xE2E7DE), 0);
            lv_obj_set_style_text_color(settings_item_index_labels_[i], lv_color_hex(0x8B968F), 0);
            lv_obj_set_style_text_color(settings_item_labels_[i], lv_color_hex(0x26312F), 0);
        }
    }
    if (selected_index < shown_count) {
        lv_obj_scroll_to_view_recursive(settings_item_cards_[selected_index], LV_ANIM_ON);
    }
    lv_obj_move_foreground(settings_root_);
}

void LcdDisplay::ShowSettingsActionMenu(const char* title,
                                        const char* action_text,
                                        const char* const* items,
                                        size_t item_count,
                                        size_t selected_index,
                                        const char* hint) {
    DisplayLockGuard lock(this);
    EnsureSettingsPage();

    lv_obj_remove_flag(settings_root_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(settings_menu_box_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(settings_action_button_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(settings_detail_box_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(settings_modal_mask_, LV_OBJ_FLAG_HIDDEN);

    lv_label_set_text(settings_title_label_, title ? title : "设置中心");
    lv_label_set_text(settings_subtitle_label_, "家属发来的未读消息");
    lv_label_set_text(settings_footer_label_, hint ? hint : "");
    lv_label_set_text(settings_action_label_, action_text ? action_text : "全部已读");

    const bool action_selected = selected_index == 0;
    lv_obj_set_style_bg_color(settings_action_button_,
                              lv_color_hex(action_selected ? 0x176B5B : 0xEEF5F1), 0);
    lv_obj_set_style_bg_opa(settings_action_button_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(settings_action_button_,
                                  lv_color_hex(action_selected ? 0xF2B36D : 0xB8C9C0), 0);
    lv_obj_set_style_text_color(settings_action_label_,
                                lv_color_hex(action_selected ? 0xFFFFFF : 0x176B5B), 0);

    const size_t shown_count = std::min(item_count, static_cast<size_t>(SETTINGS_UI_MAX_ITEMS));
    for (size_t i = 0; i < SETTINGS_UI_MAX_ITEMS; ++i) {
        if (i >= shown_count) {
            lv_obj_add_flag(settings_item_cards_[i], LV_OBJ_FLAG_HIDDEN);
            continue;
        }

        lv_obj_remove_flag(settings_item_cards_[i], LV_OBJ_FLAG_HIDDEN);
        lv_obj_align(settings_item_cards_[i], LV_ALIGN_TOP_MID, 0, 46 + static_cast<int>(i) * 45);
        char index_text[8] = {0};
        std::snprintf(index_text, sizeof(index_text), "%02u", static_cast<unsigned>(i + 1));
        lv_label_set_text(settings_item_index_labels_[i], index_text);
        lv_label_set_text(settings_item_labels_[i], items[i] ? items[i] : "");

        const bool item_selected = selected_index == i + 1;
        lv_obj_set_style_bg_color(settings_item_cards_[i],
                                  lv_color_hex(item_selected ? 0x176B5B : 0xF8FAF6), 0);
        lv_obj_set_style_bg_opa(settings_item_cards_[i], LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(settings_item_cards_[i],
                                      lv_color_hex(item_selected ? 0xF2B36D : 0xE2E7DE), 0);
        lv_obj_set_style_text_color(settings_item_index_labels_[i],
                                    lv_color_hex(item_selected ? 0xFAD7A4 : 0x8B968F), 0);
        lv_obj_set_style_text_color(settings_item_labels_[i],
                                    lv_color_hex(item_selected ? 0xFFFFFF : 0x26312F), 0);
    }

    if (action_selected) {
        lv_obj_scroll_to_view_recursive(settings_action_button_, LV_ANIM_ON);
    } else if (selected_index - 1 < shown_count) {
        lv_obj_scroll_to_view_recursive(settings_item_cards_[selected_index - 1], LV_ANIM_ON);
    }
    lv_obj_move_foreground(settings_root_);
}

void LcdDisplay::ShowSettingsDetail(const char* title, const char* body, const char* hint) {
    DisplayLockGuard lock(this);
    EnsureSettingsPage();

    lv_obj_remove_flag(settings_root_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(settings_menu_box_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(settings_detail_box_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(settings_modal_mask_, LV_OBJ_FLAG_HIDDEN);

    lv_label_set_text(settings_title_label_, title ? title : "设置详情");
    lv_label_set_text(settings_subtitle_label_, "只读状态 · KEY0 返回");
    lv_label_set_text(settings_detail_label_, body ? body : "");
    lv_label_set_text(settings_footer_label_, hint ? hint : "KEY0 返回");
    lv_obj_scroll_to_y(settings_detail_box_, 0, LV_ANIM_OFF);
    lv_obj_move_foreground(settings_root_);
}

void LcdDisplay::ShowSettingsConfirm(const char* title,
                                     const char* body,
                                     const char* confirm_text,
                                     const char* cancel_text,
                                     const char* hint) {
    DisplayLockGuard lock(this);
    EnsureSettingsPage();

    lv_obj_remove_flag(settings_root_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(settings_menu_box_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(settings_detail_box_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(settings_modal_mask_, LV_OBJ_FLAG_HIDDEN);

    lv_label_set_text(settings_title_label_, "安全确认");
    lv_label_set_text(settings_subtitle_label_, "请确认本次危险操作");
    lv_label_set_text(settings_modal_title_label_, title ? title : "请确认");
    lv_label_set_text(settings_modal_body_label_, body ? body : "");
    lv_label_set_text(settings_modal_cancel_label_, cancel_text ? cancel_text : "取消");
    lv_label_set_text(settings_modal_confirm_label_, confirm_text ? confirm_text : "确定");
    lv_label_set_text(settings_footer_label_, hint ? hint : "KEY2 确定 · KEY0 取消");

    lv_obj_move_foreground(settings_modal_mask_);
    lv_obj_move_foreground(settings_root_);
}

void LcdDisplay::ScrollSettingsDetail(int delta) {
    DisplayLockGuard lock(this);
    if (settings_detail_box_ == nullptr || lv_obj_has_flag(settings_detail_box_, LV_OBJ_FLAG_HIDDEN)) {
        return;
    }

    const int32_t step = 38;
    const int32_t current_y = lv_obj_get_scroll_y(settings_detail_box_);
    const int32_t target_y = std::max<int32_t>(0, current_y + static_cast<int32_t>(delta) * step);
    lv_obj_scroll_to_y(settings_detail_box_, target_y, LV_ANIM_ON);
}

void LcdDisplay::HideSettingsPage() {
    DisplayLockGuard lock(this);
    if (settings_root_ != nullptr) {
        lv_obj_add_flag(settings_root_, LV_OBJ_FLAG_HIDDEN);
    }
}

void LcdDisplay::SetEmotion(const char* emotion) {
    if (!setup_ui_called_) {
        ESP_LOGW(TAG, "SetEmotion('%s') called before SetupUI() - emotion will not be displayed!", emotion);
    }
    if (emoji_image_ == nullptr) {
        if (setup_ui_called_) {
            ESP_LOGW(TAG, "SetEmotion('%s') failed: emoji_image_ is nullptr (SetupUI() was called but emoji image not created)", emotion);
        }
        return;
    }

    auto emoji_collection = static_cast<LvglTheme*>(current_theme_)->emoji_collection();
    auto image = emoji_collection != nullptr ? emoji_collection->GetEmojiImage(emotion) : nullptr;
    if (image == nullptr) {
        const char* utf8 = font_awesome_get_utf8(emotion);
        if (utf8 != nullptr && emoji_label_ != nullptr) {
            DisplayLockGuard lock(this);
            if (gif_controller_) {
                gif_controller_->Stop();
                gif_controller_.reset();
            }
            lv_label_set_text(emoji_label_, utf8);
            lv_obj_add_flag(emoji_image_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(emoji_label_, LV_OBJ_FLAG_HIDDEN);
        }
        return;
    }

    DisplayLockGuard lock(this);
    // Stop any running GIF animation in the same lock scope as setting new image
    // to prevent LVGL from accessing freed image data between operations
    if (gif_controller_) {
        gif_controller_->Stop();
        gif_controller_.reset();
    }
    if (image->IsGif()) {
        // Create new GIF controller
        gif_controller_ = std::make_unique<LvglGif>(image->image_dsc());
        
        if (gif_controller_->IsLoaded()) {
            // Set up frame update callback
            gif_controller_->SetFrameCallback([this]() {
                lv_image_set_src(emoji_image_, gif_controller_->image_dsc());
            });
            
            // Set initial frame and start animation
            lv_image_set_src(emoji_image_, gif_controller_->image_dsc());
            gif_controller_->Start();
            
            // Show GIF, hide others
            lv_obj_add_flag(emoji_label_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(emoji_image_, LV_OBJ_FLAG_HIDDEN);
        } else {
            ESP_LOGE(TAG, "Failed to load GIF for emotion: %s", emotion);
            gif_controller_.reset();
        }
    } else {
        lv_image_set_src(emoji_image_, image->image_dsc());
        lv_obj_add_flag(emoji_label_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(emoji_image_, LV_OBJ_FLAG_HIDDEN);
    }

#if CONFIG_USE_WECHAT_MESSAGE_STYLE
    // In WeChat message style, if emotion is neutral, don't display it
    uint32_t child_count = lv_obj_get_child_cnt(content_);
    if (strcmp(emotion, "neutral") == 0 && child_count > 0) {
        // Stop GIF animation if running
        if (gif_controller_) {
            gif_controller_->Stop();
            gif_controller_.reset();
        }
        
        lv_obj_add_flag(emoji_image_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(emoji_label_, LV_OBJ_FLAG_HIDDEN);
    }
#endif
}

void LcdDisplay::SetTheme(Theme* theme) {
    DisplayLockGuard lock(this);
    
    auto lvgl_theme = static_cast<LvglTheme*>(theme);
    
    // Get the active screen
    lv_obj_t* screen = lv_screen_active();

    // Set font
    auto text_font = lvgl_theme->text_font()->font();
    auto icon_font = lvgl_theme->icon_font()->font();
    auto large_icon_font = lvgl_theme->large_icon_font()->font();

    if (text_font->line_height >= 40) {
        lv_obj_set_style_text_font(mute_label_, large_icon_font, 0);
        lv_obj_set_style_text_font(battery_label_, large_icon_font, 0);
        lv_obj_set_style_text_font(network_label_, large_icon_font, 0);
    } else {
        lv_obj_set_style_text_font(mute_label_, icon_font, 0);
        lv_obj_set_style_text_font(battery_label_, icon_font, 0);
        lv_obj_set_style_text_font(network_label_, icon_font, 0);
    }

    // Set parent text color
    lv_obj_set_style_text_font(screen, text_font, 0);
    lv_obj_set_style_text_color(screen, lvgl_theme->text_color(), 0);

    // Set background image
    if (lvgl_theme->background_image() != nullptr) {
        lv_obj_set_style_bg_image_src(container_, lvgl_theme->background_image()->image_dsc(), 0);
    } else {
        lv_obj_set_style_bg_image_src(container_, nullptr, 0);
        lv_obj_set_style_bg_color(container_, lvgl_theme->background_color(), 0);
    }
    
    // Update top bar background color with 50% opacity
    if (top_bar_ != nullptr) {
        lv_obj_set_style_bg_opa(top_bar_, LV_OPA_50, 0);
        lv_obj_set_style_bg_color(top_bar_, lvgl_theme->background_color(), 0);
    }
    
    // Update status bar elements
    lv_obj_set_style_text_color(network_label_, lvgl_theme->text_color(), 0);
    lv_obj_set_style_text_color(status_label_, lvgl_theme->text_color(), 0);
    lv_obj_set_style_text_color(notification_label_, lvgl_theme->text_color(), 0);
    lv_obj_set_style_text_color(mute_label_, lvgl_theme->text_color(), 0);
    lv_obj_set_style_text_color(battery_label_, lvgl_theme->text_color(), 0);
    if (vision_face_label_ != nullptr) {
        lv_obj_set_style_text_color(vision_face_label_, lvgl_theme->text_color(), 0);
    }
    lv_obj_set_style_text_color(emoji_label_, lvgl_theme->text_color(), 0);

    // If we have the chat message style, update all message bubbles
#if CONFIG_USE_WECHAT_MESSAGE_STYLE
    // Set content background opacity
    lv_obj_set_style_bg_opa(content_, LV_OPA_TRANSP, 0);

    // Iterate through all children of content (message containers or bubbles)
    uint32_t child_count = lv_obj_get_child_cnt(content_);
    for (uint32_t i = 0; i < child_count; i++) {
        lv_obj_t* obj = lv_obj_get_child(content_, i);
        if (obj == nullptr) continue;
        
        lv_obj_t* bubble = nullptr;
        
        // Check if this object is a container or bubble
        // If it's a container (user or system message), get its child as bubble
        // If it's a bubble (assistant message), use it directly
        if (lv_obj_get_child_cnt(obj) > 0) {
            // Might be a container, check if it's a user or system message container
            // User and system message containers are transparent
            lv_opa_t bg_opa = lv_obj_get_style_bg_opa(obj, LV_PART_MAIN);
            if (bg_opa == LV_OPA_TRANSP) {
                // This is a user or system message container
                bubble = lv_obj_get_child(obj, 0);
            } else {
                // This might be an assistant message bubble itself
                bubble = obj;
            }
        } else {
            // No child elements, might be other UI elements, skip
            continue;
        }
        
        if (bubble == nullptr) continue;
        
        // Use saved user data to identify bubble type
        void* bubble_type_ptr = lv_obj_get_user_data(bubble);
        if (bubble_type_ptr != nullptr) {
            const char* bubble_type = static_cast<const char*>(bubble_type_ptr);
            
            // Apply correct color based on bubble type
            if (strcmp(bubble_type, "user") == 0) {
                lv_obj_set_style_bg_color(bubble, lvgl_theme->user_bubble_color(), 0);
            } else if (strcmp(bubble_type, "assistant") == 0) {
                lv_obj_set_style_bg_color(bubble, lvgl_theme->assistant_bubble_color(), 0); 
            } else if (strcmp(bubble_type, "system") == 0) {
                lv_obj_set_style_bg_color(bubble, lvgl_theme->system_bubble_color(), 0);
            } else if (strcmp(bubble_type, "image") == 0) {
                lv_obj_set_style_bg_color(bubble, lvgl_theme->system_bubble_color(), 0);
            }
            
            // Update border color
            lv_obj_set_style_border_color(bubble, lvgl_theme->border_color(), 0);
            
            // Update text color for the message
            if (lv_obj_get_child_cnt(bubble) > 0) {
                lv_obj_t* text = lv_obj_get_child(bubble, 0);
                if (text != nullptr) {
                    // Set text color based on bubble type
                    if (strcmp(bubble_type, "system") == 0) {
                        lv_obj_set_style_text_color(text, lvgl_theme->system_text_color(), 0);
                    } else {
                        lv_obj_set_style_text_color(text, lvgl_theme->text_color(), 0);
                    }
                }
            }
        } else {
            ESP_LOGW(TAG, "child[%lu] Bubble type is not found", i);
        }
    }
#else
    // Simple UI mode - just update the main chat message
    if (chat_message_label_ != nullptr) {
        lv_obj_set_style_text_color(chat_message_label_, lvgl_theme->text_color(), 0);
    }
    
    if (emoji_label_ != nullptr) {
        lv_obj_set_style_text_color(emoji_label_, lvgl_theme->text_color(), 0);
    }
    
    // Update bottom bar background color with 50% opacity
    if (bottom_bar_ != nullptr) {
        lv_obj_set_style_bg_opa(bottom_bar_, LV_OPA_50, 0);
        lv_obj_set_style_bg_color(bottom_bar_, lvgl_theme->background_color(), 0);
    }

#if CONFIG_BOARD_TYPE_ELDERLY_GUARDIAN
    const lv_color_t care_shell = lv_color_hex(0xF4F1EA);
    const lv_color_t care_panel = lv_color_hex(0xFFFFFF);
    const lv_color_t care_header = lv_color_hex(0x14313A);
    const lv_color_t care_accent = lv_color_hex(0x176B5B);
    const lv_color_t care_gold = lv_color_hex(0xF2B36D);
    const lv_color_t care_text = lv_color_hex(0x26312F);
    const lv_color_t care_muted = lv_color_hex(0x64736E);

    if (container_ != nullptr) {
        lv_obj_set_style_bg_color(container_, care_shell, 0);
    }
    if (top_bar_ != nullptr) {
        lv_obj_set_style_bg_opa(top_bar_, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(top_bar_, care_header, 0);
    }
    if (status_label_ != nullptr) {
        lv_obj_set_style_text_color(status_label_, lv_color_hex(0xFFFFFF), 0);
    }
    if (notification_label_ != nullptr) {
        lv_obj_set_style_text_color(notification_label_, lv_color_hex(0xFFFFFF), 0);
    }
    if (network_label_ != nullptr) {
        lv_obj_set_style_text_color(network_label_, lv_color_hex(0xEAF6F0), 0);
    }
    if (mute_label_ != nullptr) {
        lv_obj_set_style_text_color(mute_label_, lv_color_hex(0xEAF6F0), 0);
    }
    if (battery_label_ != nullptr) {
        lv_obj_set_style_text_color(battery_label_, lv_color_hex(0xEAF6F0), 0);
    }
    if (vision_face_label_ != nullptr) {
        lv_obj_set_style_text_color(vision_face_label_, lv_color_hex(0xBFD7D8), 0);
    }
    if (side_bar_ != nullptr) {
        lv_obj_set_style_bg_color(side_bar_, care_panel, 0);
        lv_obj_set_style_border_color(side_bar_, lv_color_hex(0xD9DDD4), 0);
        lv_obj_set_style_shadow_color(side_bar_, lv_color_hex(0x223A31), 0);
    }
    if (hero_title_label_ != nullptr) {
        lv_obj_set_style_text_color(hero_title_label_, care_accent, 0);
    }
    if (hero_hint_label_ != nullptr) {
        lv_obj_set_style_text_color(hero_hint_label_, care_muted, 0);
    }
    if (state_badge_label_ != nullptr) {
        lv_obj_set_style_text_color(state_badge_label_, care_text, 0);
    }
    if (state_pulse_obj_ != nullptr) {
        lv_obj_set_style_bg_color(state_pulse_obj_, care_gold, 0);
    }
    if (emoji_box_ != nullptr) {
        lv_obj_set_style_bg_color(emoji_box_, lv_color_hex(0xEEF5EE), 0);
        lv_obj_set_style_shadow_color(emoji_box_, lv_color_hex(0x223A31), 0);
    }
    if (emoji_label_ != nullptr) {
        lv_obj_set_style_text_color(emoji_label_, care_accent, 0);
    }
    if (chat_message_label_ != nullptr) {
        lv_obj_set_style_text_color(chat_message_label_, care_text, 0);
    }
    if (bottom_bar_ != nullptr) {
        lv_obj_set_style_bg_opa(bottom_bar_, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(bottom_bar_, care_panel, 0);
    }
    if (countdown_panel_ != nullptr) {
        lv_obj_set_style_bg_color(countdown_panel_, lv_color_hex(0xF3FBFF), 0);
        lv_obj_set_style_border_color(countdown_panel_, lv_color_hex(0xBEE8F2), 0);
    }
    if (countdown_title_label_ != nullptr) {
        lv_obj_set_style_text_color(countdown_title_label_, lv_color_hex(0x557484), 0);
    }
    if (countdown_time_label_ != nullptr) {
        lv_obj_set_style_text_color(countdown_time_label_, lv_color_hex(0x17435A), 0);
    }
    if (countdown_message_label_ != nullptr) {
        lv_obj_set_style_text_color(countdown_message_label_, lv_color_hex(0x557484), 0);
    }
    if (countdown_bar_ != nullptr) {
        lv_obj_set_style_bg_color(countdown_bar_, lv_color_hex(0xD8EEF5), 0);
        lv_obj_set_style_bg_color(countdown_bar_, lv_color_hex(0x2AA8C6), LV_PART_INDICATOR);
    }
#endif
#endif
    
    // Update low battery popup
    lv_obj_set_style_bg_color(low_battery_popup_, lvgl_theme->low_battery_color(), 0);

    // No errors occurred. Save theme to settings
    Display::SetTheme(lvgl_theme);
}

void LcdDisplay::SetHideSubtitle(bool hide) {
    DisplayLockGuard lock(this);
    hide_subtitle_ = hide;
    
    // Immediately update UI visibility based on the setting
    if (bottom_bar_ != nullptr) {
        if (hide) {
            lv_obj_add_flag(bottom_bar_, LV_OBJ_FLAG_HIDDEN);
        } else {
            // Only show if there is actual content to display
            const char* text = (chat_message_label_ != nullptr) ? lv_label_get_text(chat_message_label_) : nullptr;
            if (text != nullptr && text[0] != '\0') {
                lv_obj_remove_flag(bottom_bar_, LV_OBJ_FLAG_HIDDEN);
            }
        }
    }
}
