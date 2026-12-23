#pragma once
#include <windows.h>
#include <atomic>
#include <functional>
#include <mutex>
#include <queue>
#include <string>
#include <unordered_map>
#include <vector>
#include "capture/source_list.hpp"
#include "capture/wasapi_audio.hpp"
#include "capture/wgc_capture.hpp"
#include "core/config.hpp"
#include "core/models.hpp"
#include "net/http_client.hpp"
#include "net/ws_client.hpp"
#include "renderer.hpp"
#include "core/updater.hpp"
#include "rtc/rtc_provider.hpp"
#include "rtc/native_runtime.hpp"
#include "rtc/volc_provider.hpp"
#include "rtc/agora_provider.hpp"
#include "rtc/zego_provider.hpp"

namespace piik::ui {

enum class View { Setup, Auth, Welcome, Lobby, Status, Room };
enum class Modal { None, CreateRoom, EditRoom, JoinInvite, Settings, NativeComponents, CapturePicker, Connection, Members, Help, RemoveRoom, Update, NativeInstall };

struct HitTarget {
  D2D1_RECT_F rect;
  std::function<void()> on_click;
  bool is_input = false;
  std::string input_id;
  bool hand_cursor = true;
};

struct SliderTarget {
  D2D1_RECT_F rect;
  int min_val = 0;
  int max_val = 100;
  std::function<void(int)> on_change;
};

class AppUI {
 public:
  AppUI(HWND hwnd, AppConfig config);
  ~AppUI();

  bool init(int width, int height, bool skip_auto_connect = false);
  void load_demo_view(const std::string& view_name);
  bool save_screenshot(const std::wstring& path);
  bool is_over_button() const { return over_interactive_; }
  bool is_over_input() const { return over_input_; }
  void resize(int width, int height);
  void set_dpi(UINT dpi);
  void tick();
  void render();

  void on_mouse_move(float x, float y);
  void on_mouse_down(float x, float y);
  void on_mouse_up(float x, float y);
  void on_mouse_wheel(float delta);
  void on_char(wchar_t ch);
  void on_key_down(WPARAM key);
  void on_context_menu(int screen_x, int screen_y);
  void on_command(UINT id);
  void on_native_edit_change(HWND edit);
  LRESULT on_ctlcolor_edit(HDC dc, HWND edit);
  void on_main_activated(WPARAM state, HWND active_window);
  void on_main_focus();
  void reposition_native_input();
  void on_fullscreen_toggle();
  void save_window_bounds();
  void shutdown();

  bool is_dirty() const { return dirty_.load(); }
  void mark_dirty() { dirty_.store(true); }

 private:
  void post_ui(std::function<void()> fn);
  void drain_ui_queue();
  void show_notice(const std::string& msg, bool error = false);
  const Theme& theme() const { return active_theme_; }
  float tween(uint64_t key, float target, float speed = 16.0f);
  float spring(uint64_t key, float target, float stiffness = 320.0f, float damping = 21.0f);
  static uint64_t anim_key(const char* tag, int64_t a, int64_t b = 0, const std::string& label = "");

  // Actions
  void connect_server(const std::string& url);
  void submit_auth();
  void confirm_name();
  void refresh_rooms();
  void refresh_service_status();
  void save_room();
  void join_room(const Room& room);
  void join_invite(const std::string& url);
  void remove_room(const Room& room);
  void leave_room();
  void open_capture_picker();
  void refresh_sources();
  void start_share(const CaptureSelection& sel);
  void stop_share();
  void select_participant(uint32_t uid);
  void sync_remote_subscription();
  void set_active_remote_stream(const std::string& stream_id);
  bool is_active_remote_stream(const std::string& stream_id) const;
  bool has_active_remote_stream() const;
  void send_presence();
  void copy_invite();
  void export_diagnostics();
  void check_update(bool manual);
  void start_update_install();
  void open_native_install(const std::string& provider, bool auto_enter_room, bool auto_share, bool auto_start = false);
  void start_native_install();
  void renew_rtc_token();
  rtc::IRtcProvider* rtc_for(const std::string& provider);
  rtc::IRtcProvider* active_rtc();
  void start_room_rtc();
  void start_room_rtc(const std::string& app_id, const std::string& token);

  // Drawing primitives
  void add_hit(const D2D1_RECT_F& r, std::function<void()> fn);
  void add_tooltip(const D2D1_RECT_F& r, const std::string& text, bool below = false);
  void draw_active_tooltip();
  void draw_button(const D2D1_RECT_F& r, const std::string& label, Icon icon, bool primary, bool danger, bool quiet, bool disabled, std::function<void()> fn, bool compact = false, bool quiet_ink = false);
  void draw_icon_btn(const D2D1_RECT_F& r, Icon icon, bool active, bool disabled, std::function<void()> fn, bool dark_overlay = false);
  void draw_input(const std::string& id, const D2D1_RECT_F& r, std::string& value, const std::string& placeholder, Icon icon, bool password = false, bool multiline = false, size_t max_len = 160);
  void draw_chip(const D2D1_RECT_F& r, const std::string& label, bool selected, bool disabled, std::function<void()> fn);
  void draw_dsc_chip(const D2D1_RECT_F& r, const std::string& label, bool selected, bool disabled, std::function<void()> fn);
  void draw_checkbox(const D2D1_RECT_F& r, const std::string& label, bool checked, bool disabled, std::function<void()> fn);
  void draw_switch(const D2D1_RECT_F& r, const std::string& label, Icon icon, bool checked, std::function<void()> fn);
  void draw_switch_item(const D2D1_RECT_F& r, const std::string& label, bool checked, std::function<void()> fn);
  void draw_segmented_tabs(const D2D1_RECT_F& r, const std::string& lbl0, Icon ic0, const std::string& lbl1, Icon ic1, int active_idx, std::function<void(int)> on_select);
  void draw_lang_toggle(const D2D1_RECT_F& r);
  void draw_slider(const D2D1_RECT_F& r, int value, int min_v, int max_v, std::function<void(int)> on_change, bool light_on_dark = false);
  void draw_progress(const D2D1_RECT_F& r, const UsageInfo& u);
  void draw_progress_raw(const D2D1_RECT_F& r, bool available, double remaining, double total, bool low_warn);
  void draw_name_tag(float x, float y, const std::string& name, const std::string& identity, float& out_w);

  // Views
  void draw_header();
  void draw_setup();
  void draw_auth();
  void draw_welcome();
  void draw_lobby();
  void draw_status_page();
  void draw_room();
  void draw_notice();

  // Modals
  void draw_modal_backdrop(const D2D1_RECT_F& card);
  void draw_modal_create_edit();
  void draw_modal_join_invite();
  void draw_modal_settings();
  void draw_modal_native_components();
  void draw_modal_capture();
  void draw_modal_connection();
  void draw_modal_members();
  void draw_modal_help();
  void draw_modal_remove();
  void draw_modal_update();
  void draw_modal_native_install();
  void draw_progress_bar(const D2D1_RECT_F& r, float progress);

  std::string* focused_value();
  void handle_escape();
  void cycle_native_input(bool reverse = false);
  void submit_native_input();
  HWND active_native_edit() const;
  HWND target_native_edit(bool multiline, bool password) const;
  std::wstring read_native_edit_text(HWND edit) const;
  void hide_native_input();
  void position_native_input(const D2D1_RECT_F& rect);
  void on_native_host_deactivated(HWND next_active);
  void sync_native_input();
  void update_native_input_theme();
  void update_native_input_font();
  static LRESULT CALLBACK native_input_host_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
  static LRESULT CALLBACK native_edit_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

  HWND hwnd_ = nullptr;
  AppConfig config_;
  Theme light_theme_ = Theme::light();
  Theme dark_theme_ = Theme::dark_mode();
  Theme active_theme_ = Theme::light();
  float theme_t_ = 0.0f;
  Renderer renderer_;
  net::HttpClient http_;
  net::WsClient ws_;
  capture::WgcCapture* wgc_ = nullptr;
  capture::WasapiAudioCapture audio_;
  rtc::VolcProvider volc_;
  rtc::AgoraProvider agora_;
  rtc::ZegoProvider zego_;

  std::mutex ui_queue_gate_;
  std::queue<std::function<void()>> ui_queue_;
  std::atomic<bool> dirty_{true};
  std::atomic<bool> busy_{false};
  std::atomic<bool> shutting_down_{false};

  View view_ = View::Setup;
  Modal modal_ = Modal::None;
  std::string notice_msg_;
  bool notice_error_ = false;
  int64_t notice_until_ms_ = 0;
  std::string inline_error_;

  // Auth state
  std::string auth_user_;
  std::string auth_pass_;
  bool auth_remember_ = true;
  std::string server_input_;
  std::string server_version_;
  std::string name_input_;

  // Lobby & status state
  std::string search_query_;
  std::vector<Room> rooms_;
  ServiceStatus status_;
  bool providers_configured_[4] = {false, false, false, false};
  bool any_provider_configured_ = false;

  // Room state
  Room current_room_;
  std::string session_key_;
  uint32_t my_uid_ = 0;
  uint32_t selected_uid_ = 0;
  std::atomic<uint32_t> selected_uid_atomic_{0};
  std::vector<Participant> participants_;
  std::string rtc_state_ = t("common.ready");
  bool rtc_connected_ = false;
  bool rtc_connecting_ = false;
  bool sharing_ = false;
  std::atomic<bool> paused_{false};
  bool fullscreen_ = false;
  WINDOWPLACEMENT saved_placement_{sizeof(WINDOWPLACEMENT)};
  std::string share_surface_ = "window";
  bool share_has_audio_ = false;
  mutable std::mutex remote_stream_gate_;
  std::string active_remote_stream_;
  std::string subscribed_video_stream_;
  std::string subscribed_audio_stream_;
  int64_t video_sub_started_ms_ = 0;
  int64_t last_keyframe_req_ms_ = 0;
  int video_keyframe_retries_ = 0;
  int video_resub_attempts_ = 0;
  std::mutex stats_gate_;
  LocalVideoStats local_stats_;
  RemoteVideoStats remote_stats_;
  double mem_mb_ = 0.0;
  double cpu_pct_ = 0.0;
  int64_t last_stats_ms_ = 0;
  int64_t last_status_ms_ = 0;
  int64_t last_heartbeat_ms_ = 0;
  int64_t last_source_refresh_ms_ = 0;
  float anim_time_ = 0.0f;

  // Modal drafts
  std::string edit_name_;
  std::string edit_desc_;
  std::string edit_provider_ = "volc";
  std::string invite_input_;
  Room removing_room_;
  Preferences draft_prefs_;
  int settings_tab_ = 0;  // 0 = 画面, 1 = 声音
  bool settings_details_open_ = false;
  bool show_troubleshoot_ = false;
  bool invite_popover_open_ = false;
  View status_return_view_ = View::Lobby;

  // Update check & self-updater state (.sw-native-gate / UpdatePrompt / VersionEntryPrompt)
  enum class UpdateDialogKind { None, Checking, Latest, Available, Installing, Error, BlockedVersion };
  UpdateDialogKind update_kind_ = UpdateDialogKind::None;
  core::UpdateCheckResult update_info_;
  std::string update_latest_version_;
  std::string update_download_url_;
  std::string update_error_;
  std::string update_blocked_min_;
  std::string update_blocked_room_;
  float update_progress_ = -1.0f;
  std::string update_progress_stage_;
  uint64_t update_downloaded_bytes_ = 0;
  uint64_t update_total_bytes_ = 0;
  double update_speed_bps_ = 0.0;
  bool update_busy_ = false;
  std::atomic<bool> update_cancel_{false};

  // Native RTC runtime installer state (NativeEntryPrompt / NativeComponentSettings / nativeSharePrompt)
  enum class NativeInstallStage { Confirm, Downloading, Done, Error };
  NativeInstallStage native_stage_ = NativeInstallStage::Confirm;
  std::string native_provider_;
  rtc::RuntimeStatus native_status_;
  bool native_enter_after_ = false;
  bool native_share_after_ = false;
  bool native_has_pending_room_ = false;
  Room native_pending_room_;
  std::string last_rtc_app_id_;
  std::string last_rtc_token_;
  float native_progress_ = -1.0f;
  std::string native_progress_stage_;
  uint64_t native_downloaded_bytes_ = 0;
  uint64_t native_total_bytes_ = 0;
  double native_speed_bps_ = 0.0;
  std::string native_error_;
  std::atomic<bool> native_cancel_{false};

  // Capture picker state
  std::string picker_tab_ = "window";
  std::string picker_selected_id_;
  std::string picker_res_ = "1080";
  int picker_fps_ = 30;
  bool picker_audio_ = true;
  bool picker_filter_voice_ = true;
  DWORD picker_filter_pid_ = 0;
  bool picker_filter_dropdown_open_ = false;
  capture::SourceListResult sources_;
  bool sources_loading_ = false;
  float picker_scroll_ = 0.0f;
  float target_picker_scroll_ = 0.0f;
  float max_picker_scroll_ = 0.0f;
  float lobby_scroll_ = 0.0f;
  float target_lobby_scroll_ = 0.0f;
  float max_lobby_scroll_ = 0.0f;
  float status_scroll_ = 0.0f;
  float target_status_scroll_ = 0.0f;
  float max_status_scroll_ = 0.0f;
  float modal_scroll_ = 0.0f;
  float target_modal_scroll_ = 0.0f;
  float max_modal_scroll_ = 0.0f;

  // Hover tooltip state (.lr-comic-tip.is-text)
  struct TooltipTarget {
    D2D1_RECT_F rect;
    std::string text;
    bool below = false;
  };
  std::vector<TooltipTarget> tooltips_;
  std::string hover_tip_text_;
  D2D1_RECT_F hover_tip_rect_{};
  bool hover_tip_below_ = false;
  float hover_tip_sec_ = 0.0f;
  float tip_alpha_ = 0.0f;

  // Motion & spring animation state
  struct AnimVal {
    float val = 0.0f;
    float vel = 0.0f;
    bool init = false;
  };
  std::unordered_map<uint64_t, AnimVal> anims_;
  float dt_ = 0.016f;
  int64_t last_qpc_ = 0;
  int64_t qpc_freq_ = 0;
  bool any_anim_active_ = false;
  float brand_anim_sec_ = 0.0f;
  bool brand_hover_prev_ = false;
  Modal prev_modal_ = Modal::None;
  float modal_anim_t_ = 1.0f;
  float notice_anim_t_ = 0.0f;
  bool prev_has_video_ = false;
  float crt_anim_t_ = 1.0f;
  float wide_t_ = 0.0f;
  View prev_view_ = View::Setup;

  // Interaction state
  float mouse_x_ = -1.0f;
  float mouse_y_ = -1.0f;
  bool mouse_down_ = false;
  std::vector<HitTarget> hits_;
  std::vector<SliderTarget> sliders_;
  std::string focused_input_;
  HWND native_host_ = nullptr;
  HWND native_edit_single_ = nullptr;
  HWND native_edit_password_ = nullptr;
  HWND native_edit_multi_ = nullptr;
  WNDPROC native_edit_single_old_ = nullptr;
  WNDPROC native_edit_password_old_ = nullptr;
  WNDPROC native_edit_multi_old_ = nullptr;
  HFONT native_font_ = nullptr;
  UINT native_font_dpi_ = 0;
  int native_line_height_px_ = 0;
  HBRUSH native_bg_brush_ = nullptr;
  COLORREF native_bg_color_ = 0;
  COLORREF native_fg_color_ = 0;
  COLORREF native_placeholder_color_ = 0;
  bool syncing_native_edit_ = false;
  bool native_input_showing_ = false;
  bool native_pending_valid_ = false;
  std::string native_pending_id_;
  D2D1_RECT_F native_pending_rect_{};
  D2D1_RECT_F native_pending_text_rect_{};
  std::string native_pending_placeholder_;
  bool native_pending_password_ = false;
  bool native_pending_multiline_ = false;
  size_t native_pending_max_len_ = 160;
  std::string native_active_id_;
  int native_active_kind_ = -1;
  RECT native_last_edit_rc_{};
  bool native_has_last_edit_rc_ = false;
  std::wstring native_applied_placeholder_;
  size_t native_applied_limit_ = 0;
  bool native_suppress_return_ = false;
  bool native_click_pending_ = false;
  float native_click_x_ = 0.0f;
  float native_click_y_ = 0.0f;
  D2D1::Matrix3x2F modal_transform_ = D2D1::Matrix3x2F::Identity();
  bool dragging_slider_active_ = false;
  bool over_interactive_ = false;
  bool over_input_ = false;
  SliderTarget dragging_slider_{};
  bool modal_click_consumed_ = false;
};

}  // namespace piik::ui
