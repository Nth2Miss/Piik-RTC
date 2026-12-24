#include "app_ui.hpp"
#include <commdlg.h>
#include <dwmapi.h>
#include <imm.h>
#include <shellapi.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <thread>
#include "core/util.hpp"

#ifndef PIIK_APP_VERSION
#define PIIK_APP_VERSION "1.2.8"
#endif

namespace piik::ui {

namespace {

constexpr wchar_t kNativeInputHostClass[] = L"PiikRtcNativeInputHost";

enum MenuCmd : UINT {
  kCmdServerSetup = 1001,
  kCmdForgetAuth = 1002,
  kCmdReload = 1003,
  kCmdCheckUpdate = 1004,
  kCmdExit = 1005,
};

bool pt_in_rect(float x, float y, const D2D1_RECT_F& r) {
  return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

UsageInfo parse_usage(const json::Value& v) {
  UsageInfo u;
  if (!v.is_object()) return u;
  u.status = v["status"].str("unavailable");
  if (v["remaining"].is_number()) { u.has_remaining = true; u.remaining = v["remaining"].as_number(); }
  if (v["total"].is_number()) { u.has_total = true; u.total = v["total"].as_number(); }
  if (v["used"].is_number()) { u.has_used = true; u.used = v["used"].as_number(); }
  if (v["localUsed"].is_number()) u.local_used = v["localUsed"].as_number();
  u.unit = v["unit"].str("分钟");
  if (is_english() && u.unit == "分钟") u.unit = "min";
  u.basis = v["basis"].str();
  u.kind = v["kind"].str();
  u.from = v["from"].str();
  u.to = v["to"].str();
  if (v["delayHours"].is_number()) u.delay_hours = v["delayHours"].as_int(-1);
  if (v.has("supplier") && v["supplier"].is_object()) {
    const auto& s = v["supplier"];
    u.has_supplier = true;
    u.supplier_status = s["status"].str("unavailable");
    u.supplier_kind = s["kind"].str();
    if (s["remaining"].is_number()) { u.supplier_has_remaining = true; u.supplier_remaining = s["remaining"].as_number(); }
    if (s["total"].is_number()) { u.supplier_has_total = true; u.supplier_total = s["total"].as_number(); }
    if (s["used"].is_number()) { u.supplier_has_used = true; u.supplier_used = s["used"].as_number(); }
    if (s["from"].is_string() && u.from.empty()) u.from = s["from"].str();
    if (s["to"].is_string() && u.to.empty()) u.to = s["to"].str();
    if (s["delayHours"].is_number() && u.delay_hours < 0) u.delay_hours = s["delayHours"].as_int(-1);
  }
  return u;
}

Room parse_room(const json::Value& v) {
  Room r;
  r.id = v["id"].str();
  r.name = v["name"].str();
  r.description = v["description"].str();
  r.provider = v["provider"].str("volc");
  r.invite_key = v["inviteKey"].str();
  r.min_version = v["minVersion"].str();
  r.joinable = v.has("joinable") ? v["joinable"].as_bool(true) : true;
  r.is_owner = v["isOwner"].as_bool(false);
  r.online_count = v["onlineCount"].as_int(0);
  r.created_at = v["createdAt"].as_int64(0);
  r.updated_at = v["updatedAt"].as_int64(0);
  r.closes_at = v["closesAt"].as_int64(0);
  return r;
}

std::string usage_message(const UsageInfo& u) {
  if (u.status == "loading") return piik::t("common.checking");
  if (u.status == "unconfigured") return piik::t("status.queryNotConfigured");
  if (u.status == "auth_expired") return piik::t("status.consoleExpiredShort");
  if (u.status == "forbidden") return piik::t("status.missingPermissionShort");
  if (u.status == "unavailable") return piik::t("status.queryNotIntegratedShort");
  return piik::t("status.queryFailedOrUnavailableShort");
}

std::string codec_label(int codec_type) {
  if (codec_type == 1) return "H.264";
  if (codec_type == 2) return "ByteVC1 (H.265)";
  return "—";
}

bool parse_semver(const std::string& raw, int out[3]) {
  std::string s = util::trim(raw);
  if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) s = s.substr(1);
  int vals[3] = {0, 0, 0};
  int idx = 0;
  bool any = false;
  for (size_t i = 0; i < s.size() && idx < 3; ++i) {
    char c = s[i];
    if (c >= '0' && c <= '9') {
      vals[idx] = vals[idx] * 10 + (c - '0');
      any = true;
    } else if (c == '.') {
      ++idx;
    } else {
      break;
    }
  }
  if (!any) return false;
  out[0] = vals[0];
  out[1] = vals[1];
  out[2] = vals[2];
  return true;
}

void pop_utf8_char(std::string& s) {
  while (!s.empty()) {
    unsigned char back = static_cast<unsigned char>(s.back());
    s.pop_back();
    if ((back & 0xC0) != 0x80) break;
  }
}

size_t utf8_len(const std::string& s) {
  size_t n = 0;
  for (unsigned char c : s) {
    if ((c & 0xC0) != 0x80) ++n;
  }
  return n;
}

void open_url(const std::string& url) {
  ShellExecuteW(nullptr, L"open", util::to_wide(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void set_dwm_dark(HWND hwnd, bool dark) {
  BOOL val = dark ? TRUE : FALSE;
  DwmSetWindowAttribute(hwnd, 20, &val, sizeof(val));
}

COLORREF to_colorref(const D2D1_COLOR_F& c) {
  auto channel = [](float v) {
    return static_cast<BYTE>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
  };
  return RGB(channel(c.r), channel(c.g), channel(c.b));
}

UINT host_dpi(HWND hwnd) {
  UINT dpi = hwnd ? GetDpiForWindow(hwnd) : 0;
  return dpi ? dpi : 96;
}

int dip_to_px(float dip, float scale) {
  return static_cast<int>(std::lround(dip * scale));
}

std::wstring normalize_crlf(const std::wstring& s) {
  std::wstring out;
  out.reserve(s.size() + 8);
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == L'\n' && (i == 0 || s[i - 1] != L'\r')) out.push_back(L'\r');
    out.push_back(s[i]);
  }
  return out;
}

std::wstring strip_cr(const std::wstring& s) {
  std::wstring out;
  out.reserve(s.size());
  for (wchar_t ch : s) {
    if (ch != L'\r') out.push_back(ch);
  }
  return out;
}

}  // namespace

AppUI::AppUI(HWND hwnd, AppConfig config) : hwnd_(hwnd), config_(std::move(config)) {
  server_input_ = config_.server_url.empty() ? "http://localhost:3000" : config_.server_url;
  name_input_ = config_.username;
  auth_remember_ = config_.remember_auth;
  draft_prefs_ = config_.prefs;
  theme_t_ = config_.dark_theme ? 1.0f : 0.0f;
  active_theme_ = Theme::lerp(light_theme_, dark_theme_, theme_t_);
  wide_t_ = config_.prefs.wide ? 1.0f : 0.0f;
  LARGE_INTEGER freq{}, now{};
  QueryPerformanceFrequency(&freq);
  QueryPerformanceCounter(&now);
  qpc_freq_ = freq.QuadPart;
  last_qpc_ = now.QuadPart;
}

uint64_t AppUI::anim_key(const char* tag, int64_t a, int64_t b, const std::string& label) {
  uint64_t h = 14695981039346656037ULL;
  auto mix_b = [&](uint64_t v) { h ^= v; h *= 1099511628211ULL; };
  for (const char* p = tag; *p; ++p) mix_b(static_cast<unsigned char>(*p));
  mix_b(static_cast<uint64_t>(a) & 0xFFFFFFFFULL);
  mix_b((static_cast<uint64_t>(a) >> 32) & 0xFFFFFFFFULL);
  mix_b(static_cast<uint64_t>(b) & 0xFFFFFFFFULL);
  mix_b((static_cast<uint64_t>(b) >> 32) & 0xFFFFFFFFULL);
  for (unsigned char c : label) mix_b(c);
  return h;
}

float AppUI::tween(uint64_t key, float target, float speed) {
  auto& a = anims_[key];
  if (!a.init) {
    a.val = target;
    a.vel = 0.0f;
    a.init = true;
    return target;
  }
  float diff = target - a.val;
  if (std::fabs(diff) <= 0.002f) {
    a.val = target;
    return target;
  }
  float factor = 1.0f - std::exp(-dt_ * speed);
  a.val += diff * factor;
  any_anim_active_ = true;
  return a.val;
}

float AppUI::spring(uint64_t key, float target, float stiffness, float damping) {
  auto& a = anims_[key];
  if (!a.init) {
    a.val = target;
    a.vel = 0.0f;
    a.init = true;
    return target;
  }
  float diff = target - a.val;
  if (std::fabs(diff) <= 0.002f && std::fabs(a.vel) <= 0.01f) {
    a.val = target;
    a.vel = 0.0f;
    return target;
  }
  // Sub-stepped semi-implicit Euler for rock-solid stability at any frame rate
  float step = std::min(dt_, 0.033f);
  int sub = 2;
  float h = step / static_cast<float>(sub);
  for (int i = 0; i < sub; ++i) {
    float acc = stiffness * (target - a.val) - damping * a.vel;
    a.vel += acc * h;
    a.val += a.vel * h;
  }
  any_anim_active_ = true;
  return a.val;
}

AppUI::~AppUI() {
  shutdown();
}

bool AppUI::init(int width, int height, bool skip_auto_connect) {
  if (!renderer_.init(hwnd_, width, height)) return false;
  HINSTANCE instance = GetModuleHandleW(nullptr);
  HWND edit_parent = hwnd_;
  if (!renderer_.uses_dcomp()) {
    WNDCLASSEXW host_class{};
    host_class.cbSize = sizeof(host_class);
    host_class.lpfnWndProc = &AppUI::native_input_host_proc;
    host_class.hInstance = instance;
    host_class.hCursor = LoadCursorW(nullptr, IDC_IBEAM);
    host_class.lpszClassName = kNativeInputHostClass;
    RegisterClassExW(&host_class);
    native_host_ = CreateWindowExW(WS_EX_TOOLWINDOW, kNativeInputHostClass, L"", WS_POPUP | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                                   0, 0, 1, 1, hwnd_, nullptr, instance, this);
    if (!native_host_) {
      util::log_write("failed to create native input host");
      return false;
    }
    DWORD ncrp = DWMNCRP_DISABLED;
    DwmSetWindowAttribute(native_host_, DWMWA_NCRENDERING_POLICY, &ncrp, sizeof(ncrp));
    DWORD corner_pref = 1;  // DWMWCP_DONOTROUND
    DwmSetWindowAttribute(native_host_, 33 /*DWMWA_WINDOW_CORNER_PREFERENCE*/, &corner_pref, sizeof(corner_pref));
    COLORREF no_border = 0xFFFFFFFE;  // DWMWA_COLOR_NONE
    DwmSetWindowAttribute(native_host_, 34 /*DWMWA_BORDER_COLOR*/, &no_border, sizeof(no_border));
    ShowWindow(native_host_, SW_HIDE);
    edit_parent = native_host_;
  }
  auto create_edit = [&](LONG style) {
    return CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_LEFT | ES_NOHIDESEL | style,
                           0, 0, 1, 1, edit_parent, nullptr, instance, nullptr);
  };
  native_edit_single_ = create_edit(ES_AUTOHSCROLL);
  native_edit_password_ = create_edit(ES_AUTOHSCROLL | ES_PASSWORD);
  native_edit_multi_ = create_edit(ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN);
  if (!native_edit_single_ || !native_edit_password_ || !native_edit_multi_) {
    util::log_write("failed to create native edit controls");
    if (native_edit_single_) DestroyWindow(native_edit_single_);
    if (native_edit_password_) DestroyWindow(native_edit_password_);
    if (native_edit_multi_) DestroyWindow(native_edit_multi_);
    if (native_host_) DestroyWindow(native_host_);
    native_host_ = nullptr;
    native_edit_single_ = nullptr;
    native_edit_password_ = nullptr;
    native_edit_multi_ = nullptr;
    return false;
  }
  for (HWND edit : {native_edit_single_, native_edit_password_, native_edit_multi_}) {
    SetWindowLongPtrW(edit, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
  }
  native_edit_single_old_ = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
      native_edit_single_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&AppUI::native_edit_proc)));
  native_edit_password_old_ = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
      native_edit_password_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&AppUI::native_edit_proc)));
  native_edit_multi_old_ = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
      native_edit_multi_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&AppUI::native_edit_proc)));
  update_native_input_font();
  update_native_input_theme();
  wgc_ = new capture::WgcCapture(renderer_.d3d_device(), renderer_.d3d_context());
  mem_mb_ = util::process_memory_mb();
  cpu_pct_ = util::process_cpu_percent();
  if (skip_auto_connect) {
    view_ = View::Setup;
    return true;
  }
  if (!config_.server_url.empty()) {
    connect_server(config_.server_url);
  } else {
    view_ = View::Setup;
    focused_input_ = "server";
  }
  if (!core::Updater::is_disabled()) {
    check_update(false);
  }
  return true;
}

void AppUI::load_demo_view(const std::string& view_name) {
  any_provider_configured_ = true;
  for (bool& b : providers_configured_) b = true;
  config_.username = "此恨绵绵无绝期";
  auto fill_status = [&] {
    status_.loaded = true;
    status_.updated_at = "2026-12-21T10:30:00Z";
    status_.cache_seconds = 60;
    for (int i = 0; i < 4; ++i) {
      auto& u = status_.providers[i];
      u.status = "ok";
      u.has_remaining = true;
      u.has_total = true;
      u.remaining = i == 0 ? 8420 : (i == 1 ? 9950 : (i == 2 ? 420 : 6200));
      u.total = 10000;
      u.local_used = i == 0 ? 1580 : (i == 1 ? 50 : (i == 2 ? 9580 : 3800));
      u.basis = piik::t("status.demoBasis");
      u.has_supplier = true;
      u.supplier_status = "ok";
      u.supplier_kind = (i == 3) ? "console_quota" : "usage_estimate";
      u.supplier_has_remaining = true;
      u.supplier_has_total = true;
      u.supplier_has_used = true;
      u.supplier_total = 10000;
      u.supplier_remaining = u.remaining;
      u.supplier_used = u.local_used;
      u.from = "2026-12-01";
      u.to = "2026-12-21";
      u.delay_hours = (i == 3) ? -1 : 2;
    }
  };
  if (view_name == "auth") {
    auth_user_ = "admin";
    auth_pass_ = "••••••••";
    view_ = View::Auth;
  } else if (view_name == "welcome") {
    name_input_ = "";
    view_ = View::Welcome;
  } else if (view_name == "status" || view_name == "status-dark") {
    if (view_name == "status-dark") config_.dark_theme = true;
    fill_status();
    status_return_view_ = View::Lobby;
    view_ = View::Status;
  } else if (view_name == "lobby" || view_name == "lobby-dark") {
    if (view_name == "lobby-dark") config_.dark_theme = true;
    rooms_.clear();
    Room r;
    r.id = "0f3d398ca83d";
    r.name = "work";
    r.description = piik::t("lobby.demoRoomDescWelcome");
    r.provider = "volc";
    r.online_count = 2;
    r.is_owner = true;
    rooms_.push_back(r);
    view_ = View::Lobby;
  } else if (view_name == "lobby-empty") {
    rooms_.clear();
    view_ = View::Lobby;
  } else if (view_name == "room" || view_name == "room-dark" || view_name == "room-wide" ||
             view_name == "room-sharing" || view_name == "room-connecting" || view_name == "room-invite") {
    if (view_name == "room-dark") config_.dark_theme = true;
    config_.prefs.wide = (view_name == "room-wide");
    wide_t_ = config_.prefs.wide ? 1.0f : 0.0f;
    current_room_.id = "0f3d398ca83d";
    current_room_.name = "work";
    current_room_.description = piik::t("room.defaultDescription");
    current_room_.provider = "volc";
    current_room_.is_owner = true;
    config_.server_url = "https://share.nth2miss.cn";
    my_uid_ = 2;
    selected_uid_ = 1;
    selected_uid_atomic_.store(1, std::memory_order_release);
    rtc_connected_ = (view_name != "room-connecting");
    rtc_connecting_ = (view_name == "room-connecting");
    sharing_ = (view_name == "room-sharing");
    invite_popover_open_ = (view_name == "room-invite");
    participants_.clear();
    participants_.push_back({1, "work", true, true, true, true, "s1"});
    participants_.push_back({2, "此恨绵绵无绝期", sharing_, false, sharing_, false, sharing_ ? "s2" : ""});
    view_ = View::Room;
  } else if (view_name == "settings" || view_name == "settings-dark" || view_name == "settings-hd" ||
             view_name == "settings-expanded" || view_name == "settings-sound") {
    load_demo_view(view_name == "settings-dark" ? "room-dark" : "room");
    draft_prefs_ = config_.prefs;
    settings_tab_ = (view_name == "settings-sound") ? 1 : 0;
    settings_details_open_ = (view_name == "settings-expanded" || view_name == "settings-hd");
    if (view_name == "settings-hd") {
      draft_prefs_.resolution = "1080";
      draft_prefs_.fps = 30;
      draft_prefs_.bitrate = 5000;
      draft_prefs_.bitrate_mode = "auto";
    }
    modal_ = Modal::Settings;
  } else if (view_name == "connection" || view_name == "connection-dark") {
    load_demo_view(view_name == "connection-dark" ? "room-dark" : "room");
    sharing_ = true;
    local_stats_.width = 1920; local_stats_.height = 1080;
    local_stats_.capture_fps = 60; local_stats_.send_fps = 59.8; local_stats_.encoder_fps = 60;
    local_stats_.codec_type = 1; local_stats_.encode_time_ms = 3;
    local_stats_.send_bitrate = 15800000; local_stats_.rtt_ms = 18;
    local_stats_.d3d11_zero_copy = true;
    modal_ = Modal::Connection;
  } else if (view_name == "create" || view_name == "create-dark" || view_name == "edit") {
    load_demo_view(view_name == "create-dark" ? "lobby-dark" : "lobby");
    edit_provider_ = "volc";
    if (view_name == "edit") {
      load_demo_view("room");
      edit_name_ = current_room_.name;
      edit_desc_ = current_room_.description;
      modal_ = Modal::EditRoom;
    } else {
      fill_status();
      modal_ = Modal::CreateRoom;
    }
  } else if (view_name == "join") {
    load_demo_view("lobby");
    invite_input_ = "https://share.nth2miss.cn/#room=0f3d398ca83d";
    modal_ = Modal::JoinInvite;
  } else if (view_name == "capture" || view_name == "capture-dark" || view_name == "capture-screen") {
    load_demo_view(view_name == "capture-dark" ? "room-dark" : "room");
    sources_.sources.clear();
    DesktopSource s1; s1.id = "w1"; s1.kind = "window"; s1.name = "Apex Legends"; s1.pid = 1001;
    DesktopSource s2; s2.id = "w2"; s2.kind = "window"; s2.name = "Visual Studio Code"; s2.pid = 1002;
    DesktopSource s3; s3.id = "w3"; s3.kind = "window"; s3.name = "Chrome - Piik-RTC"; s3.pid = 1003; s3.minimized = true;
    DesktopSource s4; s4.id = "m1"; s4.kind = "screen"; s4.name = piik::t("capture.display1"); s4.screen_index = 0;
    DesktopSource s5; s5.id = "m2"; s5.kind = "screen"; s5.name = piik::t("capture.display2"); s5.screen_index = 1;
    sources_.sources = {s1, s2, s3, s4, s5};
    sources_.apps.clear();
    sources_.apps.push_back({2001, "KOOK", "kook.exe", "KOOK", true, 1});
    sources_.apps.push_back({2002, "Oopz", "oopz.exe", "Oopz", true, 1});
    sources_.apps.push_back({1001, "Apex Legends", "r5apex.exe", "Apex Legends", false, 1});
    picker_filter_pid_ = 2001;
    picker_tab_ = (view_name == "capture-screen") ? "screen" : "window";
    picker_selected_id_ = (view_name == "capture-screen") ? "m1" : "w1";
    modal_ = Modal::CapturePicker;
  } else if (view_name == "lobby-multi") {
    load_demo_view("lobby");
    for (int i = 2; i <= 8; ++i) {
      Room r;
      r.id = "room-" + std::to_string(i);
      r.name = piik::t("lobby.demoRoomPrefix", {{"index", std::to_string(i)}});
      r.description = (i % 2 == 0) ? piik::t("lobby.demoRoomDescWatch") : piik::t("lobby.demoRoomDescCoding");
      r.provider = (i % 4 == 0) ? "volc2" : "volc";
      r.online_count = i;
      rooms_.push_back(r);
    }
    lobby_scroll_ = 0.0f;
  } else if (view_name == "members") {
    load_demo_view("room");
    modal_ = Modal::Members;
  } else if (view_name == "help" || view_name == "help-open") {
    load_demo_view("lobby");
    show_troubleshoot_ = (view_name == "help-open");
    modal_ = Modal::Help;
  } else if (view_name == "remove") {
    load_demo_view("lobby");
    removing_room_ = rooms_.front();
    modal_ = Modal::RemoveRoom;
  } else if (view_name == "update" || view_name == "update-available" || view_name == "update-error") {
    load_demo_view("lobby");
    if (view_name == "update-available") {
      update_kind_ = UpdateDialogKind::Available;
      update_latest_version_ = "1.2.9";
      update_download_url_ = "https://github.com/Nth2Miss/Piik-RTC/releases/latest";
      update_info_.state = "available";
      update_info_.latest_version = "1.2.9";
      update_info_.release.version = "1.2.9";
      update_info_.release.asset_urls.push_back("https://github.com/Nth2Miss/Piik-RTC/releases/download/v1.2.9/Piik-RTC-v1.2.9.exe");
    } else if (view_name == "update-error") {
      update_kind_ = UpdateDialogKind::Error;
      update_error_ = piik::t("updater.github403");
    } else {
      update_kind_ = UpdateDialogKind::Latest;
      update_latest_version_ = PIIK_APP_VERSION;
    }
    modal_ = Modal::Update;
  } else if (view_name == "native-install") {
    load_demo_view("lobby");
    native_provider_ = "agora";
    native_status_ = rtc::NativeRuntime::status("agora");
    native_stage_ = NativeInstallStage::Confirm;
    modal_ = Modal::NativeInstall;
  } else {
    view_ = View::Setup;
  }
  theme_t_ = config_.dark_theme ? 1.0f : 0.0f;
  active_theme_ = Theme::lerp(light_theme_, dark_theme_, theme_t_);
  mark_dirty();
}

bool AppUI::save_screenshot(const std::wstring& path) {
  theme_t_ = config_.dark_theme ? 1.0f : 0.0f;
  active_theme_ = Theme::lerp(light_theme_, dark_theme_, theme_t_);
  modal_anim_t_ = 1.0f;
  prev_modal_ = modal_;
  brand_anim_sec_ = 2.0f;
  crt_anim_t_ = 1.0f;
  render();
  return renderer_.save_backbuffer_png(path);
}

void AppUI::shutdown() {
  if (shutting_down_.exchange(true)) return;
  auto teardown_edit = [](HWND& edit, WNDPROC& old_proc) {
    if (!edit) return;
    SetWindowLongPtrW(edit, GWLP_USERDATA, 0);
    if (old_proc) {
      SetWindowLongPtrW(edit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(old_proc));
      old_proc = nullptr;
    }
    DestroyWindow(edit);
    edit = nullptr;
  };
  teardown_edit(native_edit_single_, native_edit_single_old_);
  teardown_edit(native_edit_password_, native_edit_password_old_);
  teardown_edit(native_edit_multi_, native_edit_multi_old_);
  if (native_host_) {
    DestroyWindow(native_host_);
    native_host_ = nullptr;
  }
  if (native_font_) {
    DeleteObject(native_font_);
    native_font_ = nullptr;
  }
  native_font_dpi_ = 0;
  native_line_height_px_ = 0;
  if (native_bg_brush_) {
    DeleteObject(native_bg_brush_);
    native_bg_brush_ = nullptr;
  }
  update_cancel_.store(true);
  native_cancel_.store(true);
  stop_share();
  ws_.disconnect();
  volc_.leave();
  agora_.leave();
  zego_.leave();
  delete wgc_;
  wgc_ = nullptr;
}

void AppUI::save_window_bounds() {
  if (fullscreen_) return;
  WINDOWPLACEMENT wp{sizeof(WINDOWPLACEMENT)};
  if (GetWindowPlacement(hwnd_, &wp)) {
    RECT rc = wp.rcNormalPosition;
    config_.x = rc.left;
    config_.y = rc.top;
    config_.width = std::max(980, static_cast<int>(rc.right - rc.left));
    config_.height = std::max(640, static_cast<int>(rc.bottom - rc.top));
    config_.save();
  }
}

void AppUI::resize(int width, int height) {
  renderer_.resize(width, height);
  reposition_native_input();
  mark_dirty();
}

void AppUI::set_dpi(UINT dpi) {
  renderer_.set_dpi(dpi);
  update_native_input_font();
  reposition_native_input();
  mark_dirty();
}

void AppUI::post_ui(std::function<void()> fn) {
  std::lock_guard<std::mutex> lock(ui_queue_gate_);
  ui_queue_.push(std::move(fn));
  dirty_.store(true);
}

void AppUI::drain_ui_queue() {
  std::queue<std::function<void()>> local;
  {
    std::lock_guard<std::mutex> lock(ui_queue_gate_);
    std::swap(local, ui_queue_);
  }
  while (!local.empty()) {
    auto fn = std::move(local.front());
    local.pop();
    if (fn) fn();
  }
}

void AppUI::show_notice(const std::string& msg, bool error) {
  notice_msg_ = msg;
  notice_error_ = error;
  notice_until_ms_ = util::now_ms() + 8000;
  notice_anim_t_ = 0.0f;
  mark_dirty();
}

void AppUI::tick() {
  drain_ui_queue();
  int64_t now = util::now_ms();
  LARGE_INTEGER qpc{};
  QueryPerformanceCounter(&qpc);
  if (qpc_freq_ > 0 && last_qpc_ > 0) {
    dt_ = std::clamp(static_cast<float>(qpc.QuadPart - last_qpc_) / static_cast<float>(qpc_freq_), 0.001f, 0.05f);
  } else {
    dt_ = 0.016f;
  }
  last_qpc_ = qpc.QuadPart;
  anim_time_ += dt_;

  // Theme smooth 300ms crossfade
  float theme_target = config_.dark_theme ? 1.0f : 0.0f;
  if (std::fabs(theme_target - theme_t_) > 0.002f) {
    theme_t_ += (theme_target - theme_t_) * (1.0f - std::exp(-dt_ * 12.0f));
    if (std::fabs(theme_target - theme_t_) <= 0.002f) theme_t_ = theme_target;
    active_theme_ = Theme::lerp(light_theme_, dark_theme_, theme_t_);
    mark_dirty();
  }

  // View transition triggers one-shot BrandMark wink animation
  if (view_ != prev_view_) {
    prev_view_ = view_;
    brand_anim_sec_ = 0.0f;
    mark_dirty();
  }
  if (brand_anim_sec_ < 1.65f) {
    brand_anim_sec_ += dt_;
    mark_dirty();
  }

  // Modal pop-in spring
  if (modal_ != prev_modal_) {
    prev_modal_ = modal_;
    modal_anim_t_ = (modal_ != Modal::None) ? 0.0f : 1.0f;
    modal_scroll_ = 0.0f;
    target_modal_scroll_ = 0.0f;
    max_modal_scroll_ = 0.0f;
    if (modal_ != Modal::None) invite_popover_open_ = false;
    mark_dirty();
  }
  if (modal_ != Modal::None && modal_anim_t_ < 0.998f) {
    modal_anim_t_ += (1.0f - modal_anim_t_) * (1.0f - std::exp(-dt_ * 20.0f));
    if (modal_anim_t_ >= 0.998f) modal_anim_t_ = 1.0f;
    mark_dirty();
  }

  // TV CRT unfold when video stream turns on
  bool has_vid = renderer_.has_video();
  if (has_vid && !prev_has_video_) {
    crt_anim_t_ = 0.0f;
    mark_dirty();
  }
  prev_has_video_ = has_vid;
  if (has_vid && crt_anim_t_ < 0.998f) {
    crt_anim_t_ = std::min(1.0f, crt_anim_t_ + dt_ / 0.36f);
    mark_dirty();
  }

  // Smooth 240ms ease-out transition for Wide/Theater mode (.lr-tv transition: width 240ms ease-out)
  float wide_target = config_.prefs.wide ? 1.0f : 0.0f;
  if (std::fabs(wide_target - wide_t_) > 0.002f) {
    wide_t_ += (wide_target - wide_t_) * (1.0f - std::exp(-dt_ * 14.0f));
    if (std::fabs(wide_target - wide_t_) <= 0.002f) wide_t_ = wide_target;
    mark_dirty();
  }

  // Toast slide-in / fade-out animation
  if (!notice_msg_.empty()) {
    int64_t rem = notice_until_ms_ - now;
    if (rem <= 0) {
      notice_msg_.clear();
      notice_anim_t_ = 0.0f;
      mark_dirty();
    } else if (rem < 260) {
      notice_anim_t_ = std::clamp(static_cast<float>(rem) / 260.0f, 0.0f, 1.0f);
      mark_dirty();
    } else if (notice_anim_t_ < 0.998f) {
      notice_anim_t_ += (1.0f - notice_anim_t_) * (1.0f - std::exp(-dt_ * 18.0f));
      if (notice_anim_t_ >= 0.998f) notice_anim_t_ = 1.0f;
      mark_dirty();
    }
  }

  // Smooth scroll easing (strictly clamped to [0, max_*_scroll_])
  target_lobby_scroll_ = std::clamp(target_lobby_scroll_, 0.0f, max_lobby_scroll_);
  if (std::fabs(target_lobby_scroll_ - lobby_scroll_) > 0.25f) {
    lobby_scroll_ += (target_lobby_scroll_ - lobby_scroll_) * (1.0f - std::exp(-dt_ * 18.0f));
    mark_dirty();
  } else {
    lobby_scroll_ = target_lobby_scroll_;
  }
  target_picker_scroll_ = std::clamp(target_picker_scroll_, 0.0f, max_picker_scroll_);
  if (std::fabs(target_picker_scroll_ - picker_scroll_) > 0.25f) {
    picker_scroll_ += (target_picker_scroll_ - picker_scroll_) * (1.0f - std::exp(-dt_ * 18.0f));
    mark_dirty();
  } else {
    picker_scroll_ = target_picker_scroll_;
  }
  target_status_scroll_ = std::clamp(target_status_scroll_, 0.0f, max_status_scroll_);
  if (std::fabs(target_status_scroll_ - status_scroll_) > 0.25f) {
    status_scroll_ += (target_status_scroll_ - status_scroll_) * (1.0f - std::exp(-dt_ * 18.0f));
    mark_dirty();
  } else {
    status_scroll_ = target_status_scroll_;
  }
  target_modal_scroll_ = std::clamp(target_modal_scroll_, 0.0f, max_modal_scroll_);
  if (std::fabs(target_modal_scroll_ - modal_scroll_) > 0.25f) {
    modal_scroll_ += (target_modal_scroll_ - modal_scroll_) * (1.0f - std::exp(-dt_ * 18.0f));
    mark_dirty();
  } else {
    modal_scroll_ = target_modal_scroll_;
  }

  // Hover tooltip delay (260ms intent delay) + 160ms fade-in/out (.lr-comic-tip)
  {
    std::string found_tip;
    D2D1_RECT_F found_rect{};
    bool found_below = false;
    if (!mouse_down_) {
      for (auto it = tooltips_.rbegin(); it != tooltips_.rend(); ++it) {
        if (pt_in_rect(mouse_x_, mouse_y_, it->rect)) {
          found_tip = it->text;
          found_rect = it->rect;
          found_below = it->below;
          break;
        }
      }
    }
    if (!found_tip.empty()) {
      if (found_tip == hover_tip_text_) {
        hover_tip_sec_ += dt_;
        hover_tip_rect_ = found_rect;
        hover_tip_below_ = found_below;
      } else {
        hover_tip_text_ = found_tip;
        hover_tip_rect_ = found_rect;
        hover_tip_below_ = found_below;
        hover_tip_sec_ = 0.0f;
      }
      if (hover_tip_sec_ < 0.30f) mark_dirty();
    } else {
      hover_tip_sec_ = 0.0f;
      if (tip_alpha_ <= 0.01f) hover_tip_text_.clear();
    }
    float target_tip = (!found_tip.empty() && hover_tip_sec_ >= 0.26f) ? 1.0f : 0.0f;
    if (std::fabs(target_tip - tip_alpha_) > 0.005f) {
      tip_alpha_ += (target_tip - tip_alpha_) * (1.0f - std::exp(-dt_ * 18.0f));
      if (std::fabs(target_tip - tip_alpha_) <= 0.005f) tip_alpha_ = target_tip;
      mark_dirty();
    }
  }

  // Keep animations alive when springs are moving, living pawns are visible, connecting, or video playing
  if (any_anim_active_ || view_ == View::Room || rtc_connecting_ || sources_loading_ ||
      (has_active_remote_stream() && !paused_.load(std::memory_order_acquire)) ||
      (sharing_ && selected_uid_ == my_uid_ && !paused_.load(std::memory_order_acquire))) {
    mark_dirty();
  }

  // Ensure remote first frame appears promptly without requiring a manual sofa switch:
  // ask for IDR keyframes after subscription settles, and auto-resubscribe if still blank.
  if (view_ == View::Room && !subscribed_video_stream_.empty() && !paused_.load(std::memory_order_acquire)) {
    if (renderer_.has_video()) {
      video_resub_attempts_ = 0;
      video_keyframe_retries_ = 0;
    } else if (auto* rtc = active_rtc(); rtc && rtc->is_joined() && video_sub_started_ms_ > 0) {
      int64_t elapsed = now - video_sub_started_ms_;
      int64_t kf_wait = (video_keyframe_retries_ == 0) ? 250 : 650;
      if (video_keyframe_retries_ < 3 && now - last_keyframe_req_ms_ >= kf_wait) {
        rtc->request_key_frame(subscribed_video_stream_);
        last_keyframe_req_ms_ = now;
        video_keyframe_retries_++;
      } else if (video_resub_attempts_ < 2 && elapsed >= (video_resub_attempts_ == 0 ? 3200 : 7000)) {
        std::string s = subscribed_video_stream_;
        video_resub_attempts_++;
        video_keyframe_retries_ = 0;
        last_keyframe_req_ms_ = now;
        util::log_write("Viewer auto-resubscribing for missing first frame: " + s + " attempt=" + std::to_string(video_resub_attempts_));
        rtc->subscribe_video(s, false);
        if (rtc->subscribe_video(s, true)) {
          rtc->request_key_frame(s);
        }
      }
    }
  }

  // Periodic system resource sampling (CPU & RAM)
  if (now - last_stats_ms_ >= 1500) {
    last_stats_ms_ = now;
    mem_mb_ = util::process_memory_mb();
    cpu_pct_ = util::process_cpu_percent();
    if (modal_ == Modal::Connection) mark_dirty();
  }

  // Periodic service status refresh in lobby/status/create modal
  if ((view_ == View::Lobby || view_ == View::Status || modal_ == Modal::CreateRoom) &&
      !config_.server_url.empty() && now - last_status_ms_ >= 30000) {
    refresh_service_status();
  }

  // Heartbeat fallback when in room and WS isn't connected
  if (view_ == View::Room && !session_key_.empty() && now - last_heartbeat_ms_ >= 10000) {
    last_heartbeat_ms_ = now;
    if (!ws_.is_connected()) send_presence();
  }

  // Refresh capture picker thumbnails every 3 seconds while open
  if (modal_ == Modal::CapturePicker && !sources_loading_ && now - last_source_refresh_ms_ >= 3000) {
    refresh_sources();
  }
}

void AppUI::connect_server(const std::string& raw_url) {
  std::string origin = util::normalize_origin(raw_url);
  if (origin.empty()) {
    inline_error_ = piik::t("setup.invalidUrl");
    view_ = View::Setup;
    mark_dirty();
    return;
  }
  inline_error_.clear();
  busy_.store(true);
  mark_dirty();
  http_.set_origin(origin);

  std::string saved_u, saved_p;
  if (AppConfig::load_credential(origin, saved_u, saved_p)) {
    http_.set_basic_auth(saved_u, saved_p);
    auth_user_ = saved_u;
  }

  std::thread([this, origin] {
    auto cfg = http_.get("/api/config");
    auto version = http_.get("/api/version");
    if (shutting_down_.load()) return;
    post_ui([this, origin, cfg, version] {
      busy_.store(false);
      if (cfg.auth_required) {
        view_ = View::Auth;
        focused_input_ = auth_user_.empty() ? "auth_user" : "auth_pass";
        inline_error_.clear();
        mark_dirty();
        return;
      }
      if (!cfg.ok()) {
        view_ = View::Setup;
        inline_error_ = cfg.error.empty() ? piik::t("setup.connectFailed") : cfg.error;
        mark_dirty();
        return;
      }
      auto j = cfg.json();
      server_version_ = version.ok() ? version.json()["version"].str() : "—";
      any_provider_configured_ = j["configured"].as_bool(false);
      const auto& p = j["providers"];
      for (int i = 0; i < 4; ++i) providers_configured_[i] = p[kProviderOrder[i]].as_bool(false);
      config_.server_url = origin;
      server_input_ = origin;
      config_.save();
      refresh_service_status();

      // Check existing profile on server
      std::thread([this] {
        auto prof = http_.get("/api/profile");
        if (shutting_down_.load()) return;
        post_ui([this, prof] {
          std::string server_name = prof.ok() ? prof.json()["name"].str() : "";
          if (!server_name.empty()) {
            config_.username = server_name;
            name_input_ = server_name;
            config_.save();
            view_ = View::Lobby;
            focused_input_.clear();
            refresh_rooms();
          } else {
            view_ = View::Welcome;
            focused_input_ = "username";
          }
          mark_dirty();
        });
      }).detach();
    });
  }).detach();
}

void AppUI::submit_auth() {
  if (auth_pass_.empty()) {
    inline_error_ = piik::t("auth.enterPassword");
    mark_dirty();
    return;
  }
  inline_error_.clear();
  busy_.store(true);
  http_.set_basic_auth(util::trim(auth_user_), auth_pass_);
  std::string origin = http_.origin();
  config_.remember_auth = auth_remember_;
  if (auth_remember_) AppConfig::save_credential(origin, util::trim(auth_user_), auth_pass_);
  else AppConfig::remove_credential(origin);
  config_.save();

  std::thread([this, origin] {
    auto cfg = http_.get("/api/config");
    if (shutting_down_.load()) return;
    post_ui([this, origin, cfg] {
      busy_.store(false);
      if (cfg.auth_required) {
        inline_error_ = piik::t("auth.invalidCredentials");
        mark_dirty();
        return;
      }
      if (!cfg.ok()) {
        inline_error_ = cfg.error;
        mark_dirty();
        return;
      }
      connect_server(origin);
    });
  }).detach();
}

void AppUI::confirm_name() {
  std::string err = util::username_error(name_input_);
  if (!err.empty()) {
    inline_error_ = err;
    mark_dirty();
    return;
  }
  inline_error_.clear();
  busy_.store(true);
  std::string name = util::trim(name_input_);
  std::thread([this, name] {
    json::Value body = json::Value::object();
    body["name"] = name;
    auto resp = http_.post("/api/profile", body);
    if (shutting_down_.load()) return;
    post_ui([this, resp, name] {
      busy_.store(false);
      if (!resp.ok()) {
        inline_error_ = resp.error;
        mark_dirty();
        return;
      }
      config_.username = name;
      config_.save();
      view_ = View::Lobby;
      focused_input_.clear();
      lobby_scroll_ = 0.0f;
      target_lobby_scroll_ = 0.0f;
      refresh_rooms();
    });
  }).detach();
}

void AppUI::refresh_rooms() {
  std::thread([this] {
    auto resp = http_.get("/api/rooms");
    if (shutting_down_.load()) return;
    post_ui([this, resp] {
      if (resp.status == 401 && !resp.auth_required) {
        view_ = View::Welcome;
        focused_input_ = "username";
        mark_dirty();
        return;
      }
      if (!resp.ok()) {
        show_notice(resp.error, true);
        return;
      }
      rooms_.clear();
      json::Value parsed = resp.json();
      const auto& arr = parsed["rooms"].as_array();
      for (const auto& item : arr) rooms_.push_back(parse_room(item));
      mark_dirty();
    });
  }).detach();
}

void AppUI::refresh_service_status() {
  last_status_ms_ = util::now_ms();
  std::thread([this] {
    auto resp = http_.get("/api/service-status");
    if (shutting_down_.load()) return;
    post_ui([this, resp] {
      if (!resp.ok()) {
        status_.error = true;
        mark_dirty();
        return;
      }
      auto j = resp.json();
      for (int i = 0; i < 4; ++i) status_.providers[i] = parse_usage(j[kProviderOrder[i]]);
      status_.updated_at = j["updatedAt"].str();
      status_.cache_seconds = j["cacheSeconds"].as_int(60);
      status_.loaded = true;
      status_.error = false;
      if (modal_ == Modal::CreateRoom && status_.find(edit_provider_).is_low_balance()) {
        for (int i = 0; i < 4; ++i) {
          if (providers_configured_[i] && !status_.providers[i].is_low_balance()) {
            edit_provider_ = kProviderOrder[i];
            break;
          }
        }
      }
      mark_dirty();
    });
  }).detach();
}

void AppUI::save_room() {
  bool editing = (modal_ == Modal::EditRoom);
  if (editing && util::trim(edit_name_).empty()) {
    show_notice(piik::t("room.enterRoomNamePeriod"), true);
    return;
  }
  if (!editing && status_.find(edit_provider_).is_low_balance()) {
    show_notice(piik::t("lobby.providerLimitSelected"), true);
    return;
  }
  busy_.store(true);
  json::Value body = json::Value::object();
  body["name"] = util::trim(edit_name_);
  body["description"] = util::trim(edit_desc_);
  if (!editing) body["provider"] = edit_provider_;
  std::string path = editing ? "/api/rooms/" + current_room_.id : "/api/rooms";

  std::thread([this, editing, path, body] {
    auto resp = editing ? http_.patch(path, body) : http_.post(path, body);
    if (shutting_down_.load()) return;
    post_ui([this, editing, resp] {
      busy_.store(false);
      if (!resp.ok()) {
        show_notice(resp.error, true);
        return;
      }
      Room room = parse_room(resp.json());
      modal_ = Modal::None;
      focused_input_.clear();
      if (editing) {
        current_room_ = room;
        show_notice(piik::t("room.roomUpdated"));
      } else {
        join_room(room);
      }
      mark_dirty();
    });
  }).detach();
}

rtc::IRtcProvider* AppUI::rtc_for(const std::string& provider) {
  if (provider == "volc" || provider == "volc2") return &volc_;
  if (provider == "agora") return &agora_;
  if (provider == "zego") return &zego_;
  return nullptr;
}

rtc::IRtcProvider* AppUI::active_rtc() {
  return rtc_for(current_room_.provider);
}

void AppUI::start_room_rtc() {
  start_room_rtc(last_rtc_app_id_, last_rtc_token_);
}

void AppUI::start_room_rtc(const std::string& app_id, const std::string& token) {
  rtc::IRtcProvider* rtc = active_rtc();
  if (!rtc) {
    rtc_connecting_ = false;
    rtc_state_ = piik::t("provider.unsupported");
    show_notice(piik::t("provider.unsupportedInClient", {{"provider", provider_label(current_room_.provider)}}), true);
    return;
  }
  if (rtc != &volc_) volc_.leave();
  if (rtc != &agora_) agora_.leave();
  if (rtc != &zego_) zego_.leave();

  auto rt = rtc::NativeRuntime::status(current_room_.provider);
  if (rt.supported && !rt.available) {
    rtc_connecting_ = false;
    rtc_state_ = piik::t("native.requiredBadge");
    open_native_install(current_room_.provider, false, false);
    return;
  }
  if (app_id.empty() || token.empty()) {
    rtc_connecting_ = false;
    rtc_state_ = piik::t("auth.missingCredentials");
    show_notice(piik::t("room.missingCredentials"), true);
    return;
  }

  rtc::RtcCallbacks cb;
  cb.on_connection = [this](const std::string& st) {
    post_ui([this, st] {
      if (st == "CONNECTED") {
        rtc_connected_ = true;
        rtc_connecting_ = false;
        rtc_state_ = piik::t("conn.connected");
        sync_remote_subscription();
      }
      else if (st == "RECONNECTING") { rtc_connected_ = false; rtc_connecting_ = true; rtc_state_ = piik::t("conn.reconnecting"); }
      else if (st == "FAILED") { rtc_connected_ = false; rtc_connecting_ = false; rtc_state_ = piik::t("conn.connectionFailedSimple"); }
      else { rtc_connected_ = false; rtc_connecting_ = false; rtc_state_ = piik::t("conn.disconnected"); }
      mark_dirty();
    });
  };
  cb.on_token_will_expire = [this] { post_ui([this] { renew_rtc_token(); }); };
  cb.on_publication = [this](uint32_t uid, const std::string& stream_id, bool is_video, bool published) {
    post_ui([this, uid, stream_id, is_video, published] {
      if (uid == my_uid_) return;
      Participant* found = nullptr;
      for (auto& p : participants_) if (p.uid == uid) { found = &p; break; }
      if (!found) {
        participants_.push_back({uid, piik::t("room.memberFallback", {{"uid", std::to_string(uid)}}), published && is_video, false, published && is_video, published && !is_video, published ? stream_id : ""});
        found = &participants_.back();
      }
      if (is_video) {
        found->has_video = published;
        found->sharing = published;
        if (published) found->stream_id = stream_id;
      } else {
        found->has_audio = published;
        if (published && found->stream_id.empty()) found->stream_id = stream_id;
      }
      if (!found->has_video && !found->has_audio) {
        found->stream_id.clear();
      }
      if (is_video) {
        bool selected_has_video = false;
        if (selected_uid_ == my_uid_) {
          selected_has_video = sharing_;
        } else if (selected_uid_ != 0) {
          for (const auto& p : participants_) {
            if (p.uid == selected_uid_) {
              selected_has_video = p.has_video && !p.stream_id.empty();
              break;
            }
          }
        }
        if (published && selected_uid_ == uid) {
          sync_remote_subscription();
        } else if (published && !selected_has_video) {
          select_participant(uid);
        } else if (!published && selected_uid_ == uid) {
          selected_uid_ = 0;
          selected_uid_atomic_.store(0, std::memory_order_release);
          sync_remote_subscription();
          renderer_.clear_video();
          for (const auto& p : participants_) {
            if (p.uid != my_uid_ && p.has_video && !p.stream_id.empty()) { select_participant(p.uid); break; }
          }
        } else if (selected_uid_ == uid) {
          sync_remote_subscription();
        }
      } else if (selected_uid_ == uid) {
        sync_remote_subscription();
      }
      mark_dirty();
    });
  };
  cb.on_user_left = [this](uint32_t uid) {
    post_ui([this, uid] {
      bool was_sel = (selected_uid_ == uid);
      participants_.erase(std::remove_if(participants_.begin(), participants_.end(),
                                         [uid](const Participant& p) { return p.uid == uid; }),
                          participants_.end());
      if (was_sel) {
        selected_uid_ = 0;
        selected_uid_atomic_.store(0, std::memory_order_release);
        sync_remote_subscription();
        renderer_.clear_video();
        for (const auto& p : participants_) {
          if (p.uid != my_uid_ && p.has_video && !p.stream_id.empty()) { select_participant(p.uid); break; }
        }
      }
      mark_dirty();
    });
  };
  cb.on_local_stats = [this](const LocalVideoStats& st) {
    std::lock_guard<std::mutex> lock(stats_gate_);
    local_stats_ = st;
  };
  cb.on_remote_stats = [this](const RemoteVideoStats& st) {
    std::lock_guard<std::mutex> lock(stats_gate_);
    remote_stats_ = st;
  };
  cb.on_error = [this](const std::string& msg) {
    post_ui([this, msg] { show_notice(msg, true); });
  };
  cb.on_remote_frame = [this](const RawFrameI420& frame) {
    if (shutting_down_.load() || paused_.load(std::memory_order_acquire) || !is_active_remote_stream(frame.stream_id)) return;
    renderer_.upload_remote_i420(frame);
    dirty_.store(true);
  };

  subscribed_video_stream_.clear();
  subscribed_audio_stream_.clear();
  video_sub_started_ms_ = 0;
  last_keyframe_req_ms_ = 0;
  video_keyframe_retries_ = 0;
  video_resub_attempts_ = 0;
  set_active_remote_stream("");
  rtc_connecting_ = true;
  rtc_state_ = piik::t("setup.connecting");
  std::string err;
  if (!rtc->join(app_id, current_room_.id, token, my_uid_,
                 renderer_.d3d_device(), renderer_.d3d_context(), cb, err)) {
    rtc_connecting_ = false;
    rtc_state_ = piik::t("native.unavailableBadge");
    show_notice(err, true);
  }
  rtc->set_playback_volume(0);
}

void AppUI::join_room(const Room& room) {
  if (!room.joinable) {
    update_kind_ = UpdateDialogKind::BlockedVersion;
    update_blocked_min_ = room.min_version;
    update_blocked_room_ = room.name;
    if (update_download_url_.empty()) {
      update_download_url_ = "https://github.com/Nth2Miss/Piik-RTC/releases/latest";
    }
    modal_ = Modal::Update;
    if (!update_busy_ && update_info_.state.empty()) check_update(false);
    mark_dirty();
    return;
  }
  auto rt = rtc::NativeRuntime::status(room.provider);
  if (rt.supported && !rt.available) {
    native_pending_room_ = room;
    native_has_pending_room_ = true;
    open_native_install(room.provider, true, false);
    return;
  }
  native_has_pending_room_ = false;
  busy_.store(true);
  rtc_connecting_ = true;
  rtc_state_ = piik::t("setup.connecting");
  mark_dirty();

  std::thread([this, room] {
    rtc::NativeRuntime::prepare_load_directory(room.provider);
    json::Value body = json::Value::object();
    auto resp = http_.post("/api/rooms/" + room.id + "/token", body);
    if (shutting_down_.load()) return;
    post_ui([this, room, resp] {
      busy_.store(false);
      if (!resp.ok()) {
        rtc_connecting_ = false;
        rtc_state_ = piik::t("conn.connectionFailedSimple");
        show_notice(resp.error, true);
        return;
      }
      auto j = resp.json();
      current_room_ = parse_room(j["room"]);
      session_key_ = j["sessionKey"].str();
      my_uid_ = static_cast<uint32_t>(j["uid"].as_int64());
      selected_uid_ = 0;
      selected_uid_atomic_.store(0, std::memory_order_release);
      paused_.store(false, std::memory_order_release);
      participants_.clear();
      participants_.push_back({my_uid_, config_.username, false, current_room_.is_owner, false, false, ""});
      subscribed_video_stream_.clear();
      subscribed_audio_stream_.clear();
      set_active_remote_stream("");
      renderer_.clear_video();
      view_ = View::Room;
      focused_input_.clear();
      last_heartbeat_ms_ = util::now_ms();

      // Connect WebSocket signaling
      ws_.connect(http_.origin(), http_.identity_cookie(), http_.basic_auth_header(),
                  current_room_.id, session_key_, [this](const json::Value& msg) {
                    post_ui([this, msg] {
                      std::string type = msg["type"].str();
                      if (type == "room") {
                        current_room_ = parse_room(msg["room"]);
                        std::vector<Participant> next;
                        for (const auto& p : msg["participants"].as_array()) {
                          Participant item;
                          item.uid = static_cast<uint32_t>(p["uid"].as_int64());
                          item.name = p["name"].str();
                          item.sharing = p["sharing"].as_bool(false);
                          item.is_owner = p["isOwner"].as_bool(false);
                          for (const auto& old : participants_) {
                            if (old.uid == item.uid) {
                              item.has_video = old.has_video;
                              item.has_audio = old.has_audio;
                              item.stream_id = old.stream_id;
                              if (old.has_video) item.sharing = true;
                              break;
                            }
                          }
                          next.push_back(std::move(item));
                        }
                        participants_ = std::move(next);
                        if (selected_uid_ != 0) {
                          bool still_here = false;
                          for (const auto& p : participants_) if (p.uid == selected_uid_) { still_here = true; break; }
                          if (!still_here) {
                            selected_uid_ = 0;
                            selected_uid_atomic_.store(0, std::memory_order_release);
                            sync_remote_subscription();
                            renderer_.clear_video();
                            for (const auto& p : participants_) {
                              if (p.uid != my_uid_ && p.has_video && !p.stream_id.empty()) { select_participant(p.uid); break; }
                            }
                          }
                        } else {
                          for (const auto& p : participants_) {
                            if (p.uid != my_uid_ && p.has_video && !p.stream_id.empty()) { select_participant(p.uid); break; }
                          }
                        }
                        mark_dirty();
                      } else if (type == "closed") {
                        std::string reason = msg["reason"].str(piik::t("lobby.roomClosed"));
                        leave_room();
                        show_notice(reason, true);
                      } else if (type == "expired") {
                        leave_room();
                        show_notice(piik::t("room.sessionExpired"), true);
                      }
                    });
                  });

      std::string app_id = j["appId"].is_number() ? std::to_string(j["appId"].as_int64()) : j["appId"].str();
      std::string token = j["token"].str();
      last_rtc_app_id_ = app_id;
      last_rtc_token_ = token;
      start_room_rtc(app_id, token);
      mark_dirty();
    });
  }).detach();
}

void AppUI::join_invite(const std::string& raw) {
  std::string id = util::trim(raw);
  size_t hash = id.find("#room=");
  if (hash != std::string::npos) id = id.substr(hash + 6);
  size_t amp = id.find_first_of("&#?/ ");
  if (amp != std::string::npos) id = id.substr(0, amp);
  if (id.empty()) {
    show_notice(piik::t("lobby.invalidInviteFormat"), true);
    return;
  }
  busy_.store(true);
  std::thread([this, id] {
    auto resp = http_.get("/api/rooms/" + id);
    if (shutting_down_.load()) return;
    post_ui([this, resp] {
      busy_.store(false);
      if (!resp.ok()) { show_notice(resp.error, true); return; }
      modal_ = Modal::None;
      focused_input_.clear();
      join_room(parse_room(resp.json()));
    });
  }).detach();
}

void AppUI::remove_room(const Room& room) {
  busy_.store(true);
  std::thread([this, room] {
    auto resp = http_.del("/api/rooms/" + room.id);
    if (shutting_down_.load()) return;
    post_ui([this, resp] {
      busy_.store(false);
      modal_ = Modal::None;
      if (!resp.ok()) { show_notice(resp.error, true); return; }
      show_notice(piik::t("lobby.roomClosed"));
      refresh_rooms();
    });
  }).detach();
}

void AppUI::leave_room() {
  if (fullscreen_) on_fullscreen_toggle();
  stop_share();
  ws_.disconnect();
  if (auto* rtc = active_rtc()) rtc->leave();
  std::string room_id = current_room_.id;
  std::string skey = session_key_;
  session_key_.clear();
  last_rtc_app_id_.clear();
  last_rtc_token_.clear();
  subscribed_video_stream_.clear();
  subscribed_audio_stream_.clear();
  video_sub_started_ms_ = 0;
  last_keyframe_req_ms_ = 0;
  video_keyframe_retries_ = 0;
  video_resub_attempts_ = 0;
  set_active_remote_stream("");
  renderer_.clear_video();
  participants_.clear();
  rtc_connected_ = false;
  rtc_connecting_ = false;
  selected_uid_ = 0;
  selected_uid_atomic_.store(0, std::memory_order_release);
  paused_.store(false, std::memory_order_release);
  view_ = View::Lobby;
  modal_ = Modal::None;
  invite_popover_open_ = false;
  lobby_scroll_ = 0.0f;
  target_lobby_scroll_ = 0.0f;
  focused_input_.clear();
  if (!room_id.empty() && !skey.empty()) {
    std::thread([this, room_id, skey] {
      json::Value body = json::Value::object();
      body["sessionKey"] = skey;
      http_.post("/api/rooms/" + room_id + "/leave", body);
    }).detach();
  }
  refresh_rooms();
  mark_dirty();
}

void AppUI::open_capture_picker() {
  auto rt = rtc::NativeRuntime::status(current_room_.provider);
  if (rt.supported && !rt.available) {
    open_native_install(current_room_.provider, false, true);
    return;
  }
  auto* rtc = active_rtc();
  if (!rtc || !rtc->is_joined()) {
    show_notice(piik::t("rtc.mediaNotReadyWait"), true);
    return;
  }
  picker_res_ = config_.prefs.resolution;
  picker_fps_ = config_.prefs.fps;
  picker_audio_ = config_.prefs.audio;
  picker_filter_voice_ = config_.prefs.filter_voice;
  picker_filter_dropdown_open_ = false;
  picker_scroll_ = 0.0f;
  target_picker_scroll_ = 0.0f;
  if (current_room_.provider == "zego" && (picker_res_ == "1440" || picker_res_ == "native")) picker_res_ = "1080";
  modal_ = Modal::CapturePicker;
  refresh_sources();
  mark_dirty();
}

void AppUI::refresh_sources() {
  sources_loading_ = true;
  last_source_refresh_ms_ = util::now_ms();
  HWND self = hwnd_;
  std::thread([this, self] {
    auto res = capture::SourceList::enumerate(self);
    if (shutting_down_.load()) return;
    post_ui([this, res = std::move(res)]() mutable {
      renderer_.clear_bitmap_cache();
      sources_ = std::move(res);
      sources_loading_ = false;
      if (picker_filter_pid_ == 0) {
        for (const auto& a : sources_.apps) {
          if (a.voice) { picker_filter_pid_ = a.pid; break; }
        }
      }
      if (picker_selected_id_.empty()) {
        for (const auto& s : sources_.sources) {
          if (s.kind == picker_tab_) { picker_selected_id_ = s.id; break; }
        }
      }
      mark_dirty();
    });
  }).detach();
}

void AppUI::start_share(const CaptureSelection& sel) {
  rtc::IRtcProvider* rtc = active_rtc();
  if (!rtc || !rtc->is_joined() || !wgc_) {
    show_notice(piik::t("conn.nativeNotReady"), true);
    return;
  }
  stop_share();

  config_.prefs.resolution = picker_res_;
  config_.prefs.fps = picker_fps_;
  config_.prefs.audio = picker_audio_;
  config_.prefs.filter_voice = picker_filter_voice_;
  config_.save();

  auto [tw, th] = config_.prefs.target_dimensions();
  int bitrate = config_.prefs.effective_bitrate();
  if (current_room_.provider == "zego") bitrate = std::min(bitrate, kZegoMaxBitrate);

  share_surface_ = sel.kind == "screen" ? "monitor" : "window";
  share_has_audio_ = (sel.audio_mode != "none");

  std::string err;
  wgc_->set_on_size_changed([rtc](int w, int h) {
    rtc->update_video_size(w, h);
  });
  bool ok = wgc_->start(
      sel,
      tw, th, config_.prefs.fps,
      rtc->prefer_nv12_capture(),
      [this, rtc](ID3D11Texture2D* tex, int w, int h, int64_t ts_us, bool is_nv12) {
        bool accepted = rtc->push_d3d11_texture(tex, w, h, ts_us, is_nv12);
        if (!accepted && rtc->needs_bgra_fallback() && wgc_) {
          wgc_->set_readback_enabled(true);
        }
        // Render local preview (both NV12 and BGRA) directly on GPU when visible and viewing self
        if (!paused_.load(std::memory_order_acquire) && selected_uid_atomic_.load(std::memory_order_acquire) == my_uid_ && !IsIconic(hwnd_)) {
          renderer_.update_local_texture(tex, w, h, is_nv12);
          dirty_.store(true);
        }
      },
      [this, rtc](const uint8_t* data, int stride, int w, int h, int64_t ts_us) {
        rtc->push_bgra_frame(data, stride, w, h, ts_us);
        if (!paused_.load(std::memory_order_acquire) && selected_uid_atomic_.load(std::memory_order_acquire) == my_uid_ && !IsIconic(hwnd_)) {
          renderer_.upload_local_bgra(data, stride, w, h);
          dirty_.store(true);
        }
      },
      [this](const std::string& reason) {
        post_ui([this, reason] {
          stop_share();
          show_notice(reason, true);
        });
      },
      err);

  if (!ok) {
    show_notice(err, true);
    return;
  }

  bool audio_ready = false;
  if (sel.audio_mode != "none") {
    capture::AudioMode amode = capture::AudioMode::System;
    DWORD pid = 0;
    if (sel.audio_mode == "app") { amode = capture::AudioMode::Include; pid = sel.pid; }
    else if (sel.filter_pid > 0) { amode = capture::AudioMode::Exclude; pid = sel.filter_pid; }
    std::string aerr;
    if (audio_.start(
            amode, pid,
            [rtc](const int16_t* pcm, size_t frames, int rate, int ch) {
              rtc->push_pcm_audio(pcm, frames, rate, ch);
            },
            [this](const std::string& msg) {
              post_ui([this, msg] { show_notice(piik::t("capture.audioNotice", {{"message", msg}}), true); });
            },
            aerr)) {
      audio_ready = true;
    } else {
      share_has_audio_ = false;
      show_notice(piik::t("capture.desktopAudioFailedVideoOnly", {{"error", aerr}}), true);
    }
  }

  int enc_w = wgc_->width() > 0 ? wgc_->width() : tw;
  int enc_h = wgc_->height() > 0 ? wgc_->height() : th;
  if (!rtc->start_video(enc_w, enc_h, config_.prefs.fps, bitrate, config_.prefs.optimization, err)) {
    audio_.stop();
    wgc_->stop();
    show_notice(err, true);
    return;
  }
  if (rtc->needs_bgra_fallback() && wgc_) {
    wgc_->set_readback_enabled(true);
  }
  if (audio_ready) {
    rtc->start_audio();
  }

  sharing_ = true;
  bool selected_remote_has_video = false;
  if (selected_uid_ != 0 && selected_uid_ != my_uid_) {
    for (const auto& p : participants_) {
      if (p.uid == selected_uid_) {
        selected_remote_has_video = p.has_video && !p.stream_id.empty();
        break;
      }
    }
  }
  if (!selected_remote_has_video) {
    selected_uid_ = my_uid_;
    selected_uid_atomic_.store(my_uid_, std::memory_order_release);
    paused_.store(false, std::memory_order_release);
    sync_remote_subscription();
  }
  send_presence();
  modal_ = Modal::None;
  // Release picker thumbnails while sharing to keep RAM low during gameplay
  sources_.sources.clear();
  sources_.apps.clear();
  renderer_.clear_bitmap_cache();
  show_notice(piik::t("room.gpuShareStarted", {{"name", sel.name}}));
  mark_dirty();
}

void AppUI::stop_share() {
  audio_.stop();
  if (auto* rtc = active_rtc()) rtc->stop_audio();
  if (wgc_) {
    wgc_->set_on_size_changed(nullptr);
    wgc_->stop();
  }
  if (auto* rtc = active_rtc()) rtc->stop_video();
  if (sharing_) {
    sharing_ = false;
    if (selected_uid_ == my_uid_) {
      selected_uid_ = 0;
      selected_uid_atomic_.store(0, std::memory_order_release);
      renderer_.clear_video();
    }
    send_presence();
    mark_dirty();
  }
}

void AppUI::set_active_remote_stream(const std::string& stream_id) {
  std::lock_guard<std::mutex> lock(remote_stream_gate_);
  active_remote_stream_ = stream_id;
}

bool AppUI::is_active_remote_stream(const std::string& stream_id) const {
  std::lock_guard<std::mutex> lock(remote_stream_gate_);
  return !active_remote_stream_.empty() && active_remote_stream_ == stream_id;
}

bool AppUI::has_active_remote_stream() const {
  std::lock_guard<std::mutex> lock(remote_stream_gate_);
  return !active_remote_stream_.empty();
}

void AppUI::sync_remote_subscription() {
  rtc::IRtcProvider* rtc = active_rtc();
  const Participant* target = nullptr;
  if (selected_uid_ != 0 && selected_uid_ != my_uid_) {
    for (const auto& p : participants_) {
      if (p.uid == selected_uid_) {
        target = &p;
        break;
      }
    }
  }

  const bool is_paused = paused_.load(std::memory_order_acquire);
  const std::string want_video = (target && target->has_video && !target->stream_id.empty()) ? target->stream_id : "";
  const std::string want_audio =
      (target && target->has_audio && !target->stream_id.empty() && !is_paused && !config_.prefs.muted) ? target->stream_id : "";

  set_active_remote_stream(want_video);

  if (subscribed_video_stream_ != want_video) {
    if (!subscribed_video_stream_.empty() && rtc) {
      rtc->subscribe_video(subscribed_video_stream_, false);
    }
    subscribed_video_stream_.clear();
    video_sub_started_ms_ = 0;
    last_keyframe_req_ms_ = 0;
    video_keyframe_retries_ = 0;
    video_resub_attempts_ = 0;
    renderer_.clear_video();
    if (!want_video.empty() && rtc) {
      if (rtc->subscribe_video(want_video, true)) {
        subscribed_video_stream_ = want_video;
        video_sub_started_ms_ = util::now_ms();
        last_keyframe_req_ms_ = video_sub_started_ms_;
        rtc->request_key_frame(want_video);
      }
    }
  }

  if (subscribed_audio_stream_ != want_audio) {
    if (!subscribed_audio_stream_.empty() && rtc) {
      rtc->subscribe_audio(subscribed_audio_stream_, false);
    }
    subscribed_audio_stream_.clear();
    if (!want_audio.empty() && rtc) {
      if (rtc->subscribe_audio(want_audio, true)) {
        subscribed_audio_stream_ = want_audio;
      }
    }
  }

  if (rtc) {
    int vol = (subscribed_audio_stream_.empty() || is_paused || config_.prefs.muted) ? 0 : config_.prefs.volume;
    rtc->set_playback_volume(vol);
  }
}

void AppUI::select_participant(uint32_t uid) {
  if (selected_uid_ == uid) return;
  selected_uid_ = uid;
  selected_uid_atomic_.store(uid, std::memory_order_release);
  paused_.store(false, std::memory_order_release);
  renderer_.clear_video();
  sync_remote_subscription();
  send_presence();
  mark_dirty();
}

void AppUI::send_presence() {
  if (current_room_.id.empty() || session_key_.empty()) return;
  LocalVideoStats ls;
  RemoteVideoStats rs;
  {
    std::lock_guard<std::mutex> lock(stats_gate_);
    ls = local_stats_;
    rs = remote_stats_;
  }
  json::Value media = json::Value::object();
  media["connected"] = rtc_connected_ || rtc_connecting_ || sharing_ || selected_uid_ != 0;
  if (selected_uid_ != 0) media["selected"] = static_cast<int64_t>(selected_uid_);
  if (rs.width > 0 && rs.height > 0) {
    media["width"] = rs.width;
    media["height"] = rs.height;
  }
  if (sharing_ && ls.width > 0 && ls.height > 0) {
    media["publishWidth"] = ls.width;
    media["publishHeight"] = ls.height;
  }
  json::Value body = json::Value::object();
  body["type"] = "presence";
  body["sessionKey"] = session_key_;
  body["sharing"] = sharing_;
  body["media"] = std::move(media);
  if (!ws_.send_json(body)) {
    std::string rid = current_room_.id;
    std::string skey = session_key_;
    std::thread([this, rid, skey, body] {
      auto resp = http_.post("/api/rooms/" + rid + "/presence", body);
      if (shutting_down_.load()) return;
      if (!resp.ok() && (resp.status == 403 || resp.status == 404)) {
        std::string msg = resp.error.empty() ? piik::t("lobby.roomClosed") : resp.error;
        post_ui([this, rid, skey, msg] {
          if (view_ == View::Room && current_room_.id == rid && session_key_ == skey) {
            leave_room();
            show_notice(msg, true);
          }
        });
      }
    }).detach();
  }
}

void AppUI::renew_rtc_token() {
  if (current_room_.id.empty() || session_key_.empty()) return;
  std::string rid = current_room_.id;
  std::string skey = session_key_;
  std::thread([this, rid, skey] {
    json::Value body = json::Value::object();
    body["sessionKey"] = skey;
    auto resp = http_.post("/api/rooms/" + rid + "/token", body);
    if (resp.ok()) {
      std::string token = resp.json()["token"].str();
      post_ui([this, token] {
        last_rtc_token_ = token;
        if (auto* rtc = active_rtc()) rtc->renew_token(token);
      });
    }
  }).detach();
}

void AppUI::copy_invite() {
  if (current_room_.id.empty()) return;
  std::string url = config_.server_url + "/#room=" + current_room_.id;
  util::copy_to_clipboard(hwnd_, url);
  show_notice(piik::t("room.inviteCopied"));
}

void AppUI::export_diagnostics() {
  LocalVideoStats ls;
  RemoteVideoStats rs;
  {
    std::lock_guard<std::mutex> lock(stats_gate_);
    ls = local_stats_;
    rs = remote_stats_;
  }
  auto* rtc = active_rtc();
  json::Value rep = json::Value::object();
  rep["app"] = "Piik-RTC Native C++";
  rep["version"] = PIIK_APP_VERSION;
  rep["sdkVersion"] = rtc ? rtc->sdk_version() : "";
  rep["memoryWorkingSetMb"] = mem_mb_;
  rep["processCpuPercent"] = cpu_pct_;
  rep["provider"] = current_room_.provider;
  rep["sharing"] = sharing_;
  rep["encoderPath"] = ls.encoder_path.empty() ? (rtc ? rtc->encoder_path() : "—") : ls.encoder_path;
  rep["d3d11ZeroCopy"] = ls.d3d11_zero_copy;
  rep["codec"] = codec_label(ls.codec_type);
  rep["encodeTimeMs"] = ls.encode_time_ms;
  rep["sendWidth"] = ls.width;
  rep["sendHeight"] = ls.height;
  rep["captureFps"] = ls.capture_fps;
  rep["encoderFps"] = ls.encoder_fps;
  rep["sendFps"] = ls.send_fps;
  rep["sendBitrateBps"] = ls.send_bitrate;
  rep["rttMs"] = ls.rtt_ms;
  rep["remoteWidth"] = rs.width;
  rep["remoteHeight"] = rs.height;
  rep["remoteDecodeFps"] = rs.decode_fps;
  rep["remoteRenderFps"] = rs.render_fps;
  std::wstring out = util::data_directory() + L"\\piik-native-diagnostics.json";
  util::write_text_file(out, rep.dump());
  util::copy_to_clipboard(hwnd_, rep.dump());
  show_notice(piik::t("help.diagCopiedNotice"));
}

void AppUI::check_update(bool manual) {
  if (manual) {
    update_kind_ = UpdateDialogKind::Checking;
    update_error_.clear();
    modal_ = Modal::Update;
    mark_dirty();
  }
  std::thread([this, manual] {
    auto res = core::Updater::check(http_, manual, shutting_down_);
    if (shutting_down_.load()) return;
    post_ui([this, manual, res = std::move(res)] {
      update_info_ = res;
      bool keep_blocked = (modal_ == Modal::Update && update_kind_ == UpdateDialogKind::BlockedVersion);
      if (res.state == "disabled") {
        if (manual && !keep_blocked) {
          update_latest_version_ = PIIK_APP_VERSION;
          update_kind_ = UpdateDialogKind::Latest;
          modal_ = Modal::Update;
          mark_dirty();
        }
        return;
      }
      if (res.state == "error") {
        update_error_ = res.error.empty() ? piik::t("updater.checkLatestFailed") : res.error;
        if (manual && !keep_blocked) {
          update_kind_ = UpdateDialogKind::Error;
          modal_ = Modal::Update;
          mark_dirty();
        }
        return;
      }
      update_latest_version_ = res.latest_version;
      update_download_url_ = res.html_url;
      if (keep_blocked) {
        mark_dirty();
        return;
      }
      if (res.state == "available") {
        update_kind_ = UpdateDialogKind::Available;
        modal_ = Modal::Update;
        mark_dirty();
      } else if (manual) {
        update_kind_ = UpdateDialogKind::Latest;
        modal_ = Modal::Update;
        mark_dirty();
      }
    });
  }).detach();
}

void AppUI::start_update_install() {
  if (update_busy_) return;
  if (update_info_.release.asset_urls.empty()) {
    open_url(update_download_url_.empty() ? "https://github.com/Nth2Miss/Piik-RTC/releases/latest" : update_download_url_);
    modal_ = Modal::None;
    mark_dirty();
    return;
  }
  update_busy_ = true;
  update_cancel_.store(false);
  update_kind_ = UpdateDialogKind::Installing;
  update_error_.clear();
  update_progress_ = -1.0f;
  update_progress_stage_ = piik::t("updater.benchmarkingMirrors");
  update_downloaded_bytes_ = 0;
  update_total_bytes_ = 0;
  update_speed_bps_ = 0.0;
  modal_ = Modal::Update;
  mark_dirty();

  core::ReleaseInfo rel = update_info_.release;
  std::thread([this, rel] {
    std::wstring target_path;
    std::string err;
    bool ok = core::Updater::install(
        http_, rel, update_cancel_,
        [this](const core::UpdateProgress& p) {
          post_ui([this, p] {
            if (update_kind_ != UpdateDialogKind::Installing) return;
            if (p.phase == "probing") update_progress_stage_ = piik::t("native.probingMirrors");
            else if (p.phase == "downloading") update_progress_stage_ = piik::t("updater.downloadingClient");
            else if (p.phase == "verifying") update_progress_stage_ = piik::t("native.verifyingFileChecksum");
            else if (p.phase == "starting") update_progress_stage_ = piik::t("updater.verifiedRestarting");
            update_progress_ = (p.percent >= 0) ? (static_cast<float>(p.percent) / 100.0f) : -1.0f;
            update_speed_bps_ = p.bytes_per_sec;
            mark_dirty();
          });
        },
        target_path, err);
    if (shutting_down_.load()) return;
    post_ui([this, ok, target_path, err] {
      update_busy_ = false;
      if (update_cancel_.load()) {
        update_kind_ = UpdateDialogKind::Available;
        if (modal_ == Modal::Update) modal_ = Modal::None;
        mark_dirty();
        return;
      }
      if (!ok) {
        update_kind_ = UpdateDialogKind::Error;
        update_error_ = err.empty() ? piik::t("updater.downloadOrVerifyFailed") : err;
        modal_ = Modal::Update;
        mark_dirty();
        return;
      }
      std::string launch_err;
      if (!core::Updater::handoff_and_launch(target_path, launch_err)) {
        update_kind_ = UpdateDialogKind::Error;
        update_error_ = launch_err.empty() ? piik::t("updater.launchManualDesktop") : launch_err;
        modal_ = Modal::Update;
        mark_dirty();
        return;
      }
      shutdown();
      PostMessageW(hwnd_, WM_CLOSE, 0, 0);
    });
  }).detach();
}

void AppUI::open_native_install(const std::string& provider, bool auto_enter_room, bool auto_share, bool auto_start) {
  native_provider_ = rtc::NativeRuntime::canonical_key(provider);
  native_status_ = rtc::NativeRuntime::status(native_provider_);
  native_enter_after_ = auto_enter_room;
  native_share_after_ = auto_share;
  native_stage_ = NativeInstallStage::Confirm;
  native_error_.clear();
  native_progress_ = -1.0f;
  native_progress_stage_.clear();
  native_downloaded_bytes_ = 0;
  native_total_bytes_ = 0;
  native_speed_bps_ = 0.0;
  native_cancel_.store(false);
  modal_ = Modal::NativeInstall;
  mark_dirty();
  if (auto_start) start_native_install();
}

void AppUI::start_native_install() {
  if (native_stage_ == NativeInstallStage::Downloading) return;
  native_cancel_.store(false);
  native_stage_ = NativeInstallStage::Downloading;
  native_error_.clear();
  native_progress_ = 0.0f;
  native_progress_stage_ = piik::t("native.connectingCdn");
  native_downloaded_bytes_ = 0;
  native_total_bytes_ = 0;
  native_speed_bps_ = 0.0;
  modal_ = Modal::NativeInstall;
  mark_dirty();

  std::string prov = native_provider_;
  std::thread([this, prov] {
    std::string err;
    bool ok = rtc::NativeRuntime::install(
        http_, prov, native_cancel_,
        [this](const rtc::RuntimeProgress& p) {
          post_ui([this, p] {
            if (modal_ != Modal::NativeInstall || native_stage_ != NativeInstallStage::Downloading) return;
            if (p.phase == "downloading") native_progress_stage_ = piik::t("native.downloadingRuntime");
            else if (p.phase == "verifying") native_progress_stage_ = piik::t("native.verifyingChecksum");
            else if (p.phase == "extracting") native_progress_stage_ = piik::t("native.extractingLibs");
            else if (p.phase == "done") native_progress_stage_ = piik::t("native.installComplete");
            native_progress_ = (p.percent >= 0) ? (static_cast<float>(p.percent) / 100.0f) : -1.0f;
            native_downloaded_bytes_ = static_cast<uint64_t>(std::max<int64_t>(0, p.received));
            native_total_bytes_ = static_cast<uint64_t>(std::max<int64_t>(0, p.total));
            native_speed_bps_ = p.bytes_per_sec;
            mark_dirty();
          });
        },
        err);
    if (shutting_down_.load()) return;
    post_ui([this, prov, ok, err] {
      if (native_cancel_.load()) {
        bool had_pending_room = native_has_pending_room_;
        modal_ = Modal::None;
        native_stage_ = NativeInstallStage::Confirm;
        native_has_pending_room_ = false;
        if (had_pending_room) refresh_rooms();
        mark_dirty();
        return;
      }
      if (!ok) {
        native_stage_ = NativeInstallStage::Error;
        native_error_ = err.empty() ? piik::t("native.downloadOrExtractFailed") : err;
        modal_ = Modal::NativeInstall;
        mark_dirty();
        return;
      }
      native_status_ = rtc::NativeRuntime::status(prov);
      modal_ = Modal::None;
      show_notice(piik::t("native.readyNotice", {{"title", native_status_.title}}));
      if (native_enter_after_ && native_has_pending_room_) {
        Room next = native_pending_room_;
        native_has_pending_room_ = false;
        native_enter_after_ = false;
        join_room(next);
      } else if (view_ == View::Room && rtc::NativeRuntime::canonical_key(current_room_.provider) == prov) {
        if (auto* rtc = active_rtc()) {
          if (!rtc->is_joined() && !last_rtc_app_id_.empty() && !last_rtc_token_.empty()) {
            start_room_rtc();
          }
        }
        if (native_share_after_) {
          native_share_after_ = false;
          open_capture_picker();
        }
      }
      mark_dirty();
    });
  }).detach();
}

void AppUI::on_fullscreen_toggle() {
  fullscreen_ = !fullscreen_;
  if (fullscreen_) {
    GetWindowPlacement(hwnd_, &saved_placement_);
    LONG_PTR style = GetWindowLongPtrW(hwnd_, GWL_STYLE);
    SetWindowLongPtrW(hwnd_, GWL_STYLE, style & ~(WS_OVERLAPPEDWINDOW));
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi);
    SetWindowPos(hwnd_, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                 mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                 SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
  } else {
    LONG_PTR style = GetWindowLongPtrW(hwnd_, GWL_STYLE);
    SetWindowLongPtrW(hwnd_, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
    SetWindowPlacement(hwnd_, &saved_placement_);
    SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
  }
  mark_dirty();
}

void AppUI::on_context_menu(int screen_x, int screen_y) {
  HMENU menu = CreatePopupMenu();
  if (config_.server_locked) {
    std::wstring label = util::to_wide(piik::t("tray.serverPrefix", {{"url", config_.server_url}}));
    AppendMenuW(menu, MF_STRING | MF_GRAYED, kCmdServerSetup, label.c_str());
  } else {
    AppendMenuW(menu, MF_STRING, kCmdServerSetup, util::to_wide(piik::t("tray.serverSettings")).c_str());
  }
  AppendMenuW(menu, MF_STRING, kCmdForgetAuth, util::to_wide(piik::t("tray.clearAuth")).c_str());
  AppendMenuW(menu, MF_STRING, kCmdReload, util::to_wide(piik::t("tray.reload")).c_str());
  AppendMenuW(menu, MF_STRING, kCmdCheckUpdate, util::to_wide(piik::t("tray.checkUpdate")).c_str());
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, kCmdExit, util::to_wide(piik::t("tray.exit")).c_str());
  TrackPopupMenu(menu, TPM_RIGHTBUTTON, screen_x, screen_y, 0, hwnd_, nullptr);
  DestroyMenu(menu);
}

void AppUI::on_command(UINT id) {
  switch (id) {
    case kCmdServerSetup:
      if (config_.server_locked) break;
      leave_room();
      view_ = View::Setup;
      focused_input_ = "server";
      mark_dirty();
      break;
    case kCmdForgetAuth:
      AppConfig::remove_credential(config_.server_url);
      http_.clear_basic_auth();
      show_notice(piik::t("auth.clearedCredentials"));
      break;
    case kCmdReload:
      if (!config_.server_url.empty()) connect_server(config_.server_url);
      break;
    case kCmdCheckUpdate:
      check_update(true);
      break;
    case kCmdExit:
      PostMessageW(hwnd_, WM_CLOSE, 0, 0);
      break;
  }
}

HWND AppUI::target_native_edit(bool multiline, bool password) const {
  if (multiline) return native_edit_multi_;
  return password ? native_edit_password_ : native_edit_single_;
}

HWND AppUI::active_native_edit() const {
  if (native_active_kind_ < 0) return nullptr;
  return target_native_edit(native_active_kind_ == 2, native_active_kind_ == 1);
}

LRESULT AppUI::on_ctlcolor_edit(HDC dc, HWND edit) {
  if (!dc || !edit || !native_bg_brush_) return 0;
  if (edit != native_edit_single_ && edit != native_edit_password_ && edit != native_edit_multi_) return 0;
  SetTextColor(dc, native_fg_color_);
  SetBkColor(dc, native_bg_color_);
  return reinterpret_cast<LRESULT>(native_bg_brush_);
}

void AppUI::on_main_focus() {
  if (!native_input_showing_) return;
  HWND target = active_native_edit();
  if (target && IsWindowVisible(target) && GetFocus() != target) {
    SetFocus(target);
  }
}

void AppUI::on_native_edit_change(HWND edit) {
  if (syncing_native_edit_ || !edit || native_active_id_.empty()) return;
  if (edit != native_edit_single_ && edit != native_edit_password_ && edit != native_edit_multi_) return;
  HWND wanted = active_native_edit();
  if (edit != wanted) return;
  auto* value = focused_value();
  if (!value) return;
  std::wstring text = read_native_edit_text(edit);
  if (edit == native_edit_multi_) text = strip_cr(text);
  *value = util::to_utf8(text);
  if (focused_input_ == "search") {
    lobby_scroll_ = 0.0f;
    target_lobby_scroll_ = 0.0f;
  }
  native_suppress_return_ = false;
  mark_dirty();
}

std::wstring AppUI::read_native_edit_text(HWND edit) const {
  int length = GetWindowTextLengthW(edit);
  if (length <= 0) return {};
  std::wstring text(static_cast<size_t>(length) + 1, L'\0');
  int copied = GetWindowTextW(edit, text.data(), length + 1);
  if (copied <= 0) return {};
  text.resize(static_cast<size_t>(copied));
  return text;
}

void AppUI::update_native_input_font() {
  if (!native_edit_single_ || !native_edit_password_ || !native_edit_multi_) return;
  UINT dpi = host_dpi(hwnd_);
  if (native_font_ && native_font_dpi_ == dpi) return;
  LOGFONTW lf{};
  // DirectWrite font size (14.0f) is in DIPs (96 DPI base), not typographic points (72 DPI).
  lf.lfHeight = -MulDiv(14, static_cast<int>(dpi), 96);
  lf.lfWeight = FW_NORMAL;
  lf.lfCharSet = DEFAULT_CHARSET;
  lf.lfQuality = CLEARTYPE_QUALITY;
  lf.lfFaceName[0] = L'\0';
  wcscpy_s(lf.lfFaceName, L"Microsoft YaHei UI");
  HFONT next = CreateFontIndirectW(&lf);
  if (!next) return;
  int line_h = ::MulDiv(19, static_cast<int>(dpi), 96);
  if (HDC hdc = GetDC(hwnd_)) {
    HGDIOBJ prev = SelectObject(hdc, next);
    TEXTMETRICW tm{};
    if (GetTextMetricsW(hdc, &tm) && tm.tmHeight > 0) {
      line_h = tm.tmHeight + tm.tmExternalLeading;
    }
    if (prev) SelectObject(hdc, prev);
    ReleaseDC(hwnd_, hdc);
  }
  int margin = std::max(1, ::MulDiv(2, static_cast<int>(dpi), 96));
  for (HWND edit : {native_edit_single_, native_edit_password_, native_edit_multi_}) {
    SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(next), TRUE);
    SendMessageW(edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(margin, margin));
  }
  if (native_font_) DeleteObject(native_font_);
  native_font_ = next;
  native_font_dpi_ = dpi;
  native_line_height_px_ = line_h;
}

void AppUI::update_native_input_theme() {
  if (!native_edit_single_ || !native_edit_password_ || !native_edit_multi_) return;
  COLORREF bg = to_colorref(theme().paper);
  COLORREF fg = to_colorref(theme().ink);
  COLORREF ph = to_colorref(mix(theme().ink, theme().paper, 0.62f));
  bool changed = false;
  if (!native_bg_brush_ || bg != native_bg_color_) {
    HBRUSH next = CreateSolidBrush(bg);
    if (!next) return;
    if (native_bg_brush_) DeleteObject(native_bg_brush_);
    native_bg_brush_ = next;
    native_bg_color_ = bg;
    if (native_host_) InvalidateRect(native_host_, nullptr, TRUE);
    changed = true;
  }
  if (fg != native_fg_color_ || ph != native_placeholder_color_) {
    native_fg_color_ = fg;
    native_placeholder_color_ = ph;
    changed = true;
  }
  if (changed) {
    for (HWND edit : {native_edit_single_, native_edit_password_, native_edit_multi_}) {
      InvalidateRect(edit, nullptr, TRUE);
    }
  }
}

void AppUI::hide_native_input() {
  HWND focus = GetFocus();
  if (focus == native_edit_single_ || focus == native_edit_password_ || focus == native_edit_multi_) {
    if (!native_host_ || GetActiveWindow() == native_host_ || GetActiveWindow() == hwnd_) {
      SetFocus(hwnd_);
    }
  }
  for (HWND edit : {native_edit_single_, native_edit_password_, native_edit_multi_}) {
    if (edit && IsWindowVisible(edit)) ShowWindow(edit, SW_HIDE);
  }
  if (native_host_ && IsWindowVisible(native_host_)) {
    ShowWindow(native_host_, SW_HIDE);
  }
  native_input_showing_ = false;
  native_active_id_.clear();
  native_active_kind_ = -1;
  native_has_last_edit_rc_ = false;
  native_pending_valid_ = false;
  native_click_pending_ = false;
  native_suppress_return_ = false;
}

void AppUI::position_native_input(const D2D1_RECT_F& rect) {
  if (!hwnd_) return;
  if (IsIconic(hwnd_) || !IsWindowVisible(hwnd_)) {
    if (native_host_) ShowWindow(native_host_, SW_HIDE);
    for (HWND edit : {native_edit_single_, native_edit_password_, native_edit_multi_}) {
      if (edit && IsWindowVisible(edit)) ShowWindow(edit, SW_HIDE);
    }
    native_has_last_edit_rc_ = false;
    return;
  }
  UINT dpi = host_dpi(hwnd_);
  float scale = renderer_.dpi_scale();
  D2D1_POINT_2F tl = D2D1::Point2F(rect.left, rect.top) * modal_transform_;
  D2D1_POINT_2F br = D2D1::Point2F(rect.right, rect.bottom) * modal_transform_;
  int margin_px = std::max(1, ::MulDiv(2, static_cast<int>(dpi), 96));
  int left_px = dip_to_px(tl.x, scale) - margin_px;
  int top_px = dip_to_px(tl.y, scale);
  int right_px = dip_to_px(br.x, scale) + margin_px;
  int bottom_px = dip_to_px(br.y, scale);

  if (!native_pending_multiline_) {
    int avail_h = bottom_px - top_px;
    int pad_v = std::max(3, ::MulDiv(4, static_cast<int>(dpi), 96));
    int max_edit_h = std::max(1, avail_h - pad_v * 2);
    int line_h = native_line_height_px_ > 0 ? native_line_height_px_ : ::MulDiv(19, static_cast<int>(dpi), 96);
    int edit_h = std::min(max_edit_h, line_h + std::max(2, ::MulDiv(2, static_cast<int>(dpi), 96)));
    top_px = top_px + (avail_h - edit_h) / 2;
    bottom_px = top_px + edit_h;
  }

  RECT parent_rc{};
  GetClientRect(hwnd_, &parent_rc);
  int left = std::clamp<int>(left_px, 0, parent_rc.right);
  int top = std::clamp<int>(top_px, 0, parent_rc.bottom);
  int right = std::clamp<int>(right_px, 0, parent_rc.right);
  int bottom = std::clamp<int>(bottom_px, 0, parent_rc.bottom);
  if (right <= left || bottom <= top) {
    if (native_host_) ShowWindow(native_host_, SW_HIDE);
    for (HWND edit : {native_edit_single_, native_edit_password_, native_edit_multi_}) {
      if (edit && IsWindowVisible(edit)) ShowWindow(edit, SW_HIDE);
    }
    native_has_last_edit_rc_ = false;
    return;
  }

  int w = right - left;
  int h = bottom - top;
  HWND edit = target_native_edit(native_pending_multiline_, native_pending_password_);
  for (HWND candidate : {native_edit_single_, native_edit_password_, native_edit_multi_}) {
    if (candidate && candidate != edit && IsWindowVisible(candidate)) ShowWindow(candidate, SW_HIDE);
  }
  RECT target_rc{left, top, right, bottom};
  bool changed = !native_input_showing_ || !native_has_last_edit_rc_ ||
                 !IsWindowVisible(edit) ||
                 !EqualRect(&native_last_edit_rc_, &target_rc);

  if (native_host_) {
    POINT s0{left, top}, s1{right, bottom};
    ClientToScreen(hwnd_, &s0);
    ClientToScreen(hwnd_, &s1);
    if (changed) {
      SetWindowPos(native_host_, HWND_TOP, s0.x, s0.y, w, h, SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
      SetWindowPos(edit, nullptr, 0, 0, w, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
  } else if (changed) {
    SetWindowPos(edit, HWND_TOP, left, top, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  }

  if (changed && native_pending_multiline_) {
    RECT fmt{margin_px, 0, std::max(margin_px + 1, w - margin_px), h};
    SendMessageW(edit, EM_SETRECTNP, 0, reinterpret_cast<LPARAM>(&fmt));
  }
  native_last_edit_rc_ = target_rc;
  native_has_last_edit_rc_ = true;
  native_input_showing_ = true;
}

void AppUI::reposition_native_input() {
  if (!native_input_showing_ || !native_pending_valid_) return;
  update_native_input_font();
  update_native_input_theme();
  position_native_input(native_pending_text_rect_);
}

void AppUI::on_main_activated(WPARAM state, HWND active_window) {
  if (native_host_) {
    if (state == WA_INACTIVE) on_native_host_deactivated(active_window);
    return;
  }
  if (LOWORD(state) != WA_INACTIVE && native_input_showing_) {
    HWND target = active_native_edit();
    if (target && IsWindowVisible(target) && GetFocus() != target) {
      SetFocus(target);
    }
  }
}

void AppUI::on_native_host_deactivated(HWND next_active) {
  if (!native_host_ || next_active == native_host_ || IsChild(native_host_, next_active)) return;
  if (!native_input_showing_ && native_active_id_.empty()) return;
  if (next_active == hwnd_) return;
  focused_input_.clear();
  hide_native_input();
  mark_dirty();
}

void AppUI::sync_native_input() {
  if (!native_edit_single_ || !native_edit_password_ || !native_edit_multi_) return;
  update_native_input_font();
  update_native_input_theme();
  std::string* value = focused_value();
  if (!native_pending_valid_ || focused_input_.empty() || !value) {
    if (native_input_showing_ || !native_active_id_.empty()) hide_native_input();
    return;
  }
  HWND target = target_native_edit(native_pending_multiline_, native_pending_password_);
  int kind = native_pending_multiline_ ? 2 : (native_pending_password_ ? 1 : 0);
  bool switched = (native_active_id_ != focused_input_ || native_active_kind_ != kind);
  std::wstring desired = util::to_wide(*value);
  if (native_pending_multiline_) desired = normalize_crlf(desired);
  std::wstring actual = read_native_edit_text(target);
  bool external_change = false;
  if (switched) {
    for (HWND candidate : {native_edit_single_, native_edit_password_, native_edit_multi_}) {
      if (candidate && candidate != target && IsWindowVisible(candidate)) ShowWindow(candidate, SW_HIDE);
    }
    native_active_id_ = focused_input_;
    native_active_kind_ = kind;
    native_has_last_edit_rc_ = false;
    external_change = true;
    native_applied_placeholder_.clear();
    native_applied_limit_ = 0;
  } else if (actual != desired) {
    external_change = true;
  }
  if (external_change) {
    syncing_native_edit_ = true;
    if (actual != desired) {
      SetWindowTextW(target, desired.c_str());
    }
    syncing_native_edit_ = false;
    if (switched) {
      SendMessageW(target, EM_EMPTYUNDOBUFFER, 0, 0);
    }
  }
  std::wstring placeholder = util::to_wide(native_pending_placeholder_);
  if (native_applied_placeholder_ != placeholder) {
    if (!native_pending_multiline_) {
      SendMessageW(target, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(placeholder.c_str()));
    }
    native_applied_placeholder_ = placeholder;
    if (native_pending_multiline_) InvalidateRect(target, nullptr, TRUE);
  }
  if (native_applied_limit_ != native_pending_max_len_) {
    SendMessageW(target, EM_SETLIMITTEXT, static_cast<WPARAM>(native_pending_max_len_), 0);
    native_applied_limit_ = native_pending_max_len_;
  }
  position_native_input(native_pending_text_rect_);
  if ((switched || external_change) && !native_click_pending_) {
    SendMessageW(target, EM_SETSEL, static_cast<WPARAM>(-1), static_cast<LPARAM>(-1));
  }
  if (native_input_showing_ && GetFocus() != target) {
    HWND active = GetActiveWindow();
    HWND main_foreground = GetForegroundWindow();
    if (active == hwnd_ || (native_host_ && active == native_host_) ||
        main_foreground == hwnd_ || (native_host_ && main_foreground == native_host_)) {
      SetFocus(target);
    }
  }
  if (native_click_pending_) {
    RECT edit_rc{};
    GetClientRect(target, &edit_rc);
    float scale = renderer_.dpi_scale();
    D2D1_POINT_2F click = D2D1::Point2F(native_click_x_, native_click_y_) * modal_transform_;
    POINT local{dip_to_px(click.x, scale), dip_to_px(click.y, scale)};
    MapWindowPoints(hwnd_, target, &local, 1);
    local.x = std::clamp<LONG>(local.x, 0, std::max<LONG>(0, edit_rc.right - 1));
    local.y = std::clamp<LONG>(local.y, 0, std::max<LONG>(0, edit_rc.bottom - 1));
    LRESULT index = SendMessageW(target, EM_CHARFROMPOS, 0, MAKELPARAM(local.x, local.y));
    int char_index = static_cast<int>(LOWORD(index));
    if (char_index < 0) char_index = 0;
    int text_len = GetWindowTextLengthW(target);
    if (char_index > text_len) char_index = text_len;
    SendMessageW(target, EM_SETSEL, static_cast<WPARAM>(char_index), static_cast<LPARAM>(char_index));
    native_click_pending_ = false;
  }
}

void AppUI::handle_escape() {
  if (modal_ != Modal::None) {
    if (picker_filter_dropdown_open_) {
      picker_filter_dropdown_open_ = false;
    } else {
      if (modal_ == Modal::Update && update_kind_ == UpdateDialogKind::Installing) {
        update_cancel_.store(true);
        update_busy_ = false;
      }
      if (modal_ == Modal::NativeInstall && native_stage_ == NativeInstallStage::Downloading) {
        native_cancel_.store(true);
      }
      modal_ = Modal::None;
    }
    focused_input_.clear();
    hide_native_input();
    mark_dirty();
  } else if (focused_input_ == "search") {
    focused_input_.clear();
    hide_native_input();
    mark_dirty();
  } else if (invite_popover_open_) {
    invite_popover_open_ = false;
    mark_dirty();
  } else if (fullscreen_) {
    on_fullscreen_toggle();
  } else if (config_.prefs.wide && view_ == View::Room) {
    config_.prefs.wide = false;
    config_.save();
    mark_dirty();
  }
}

void AppUI::cycle_native_input(bool reverse) {
  (void)reverse;
  if (view_ == View::Setup && !config_.server_locked && focused_input_.empty()) {
    focused_input_ = "server";
    native_click_pending_ = false;
    mark_dirty();
  } else if (view_ == View::Auth) {
    focused_input_ = (focused_input_ == "auth_user") ? "auth_pass" : "auth_user";
    native_click_pending_ = false;
    mark_dirty();
  } else if (view_ == View::Welcome && focused_input_.empty()) {
    focused_input_ = "username";
    native_click_pending_ = false;
    mark_dirty();
  } else if (modal_ == Modal::CreateRoom || modal_ == Modal::EditRoom) {
    focused_input_ = (focused_input_ == "room_name") ? "room_desc" : "room_name";
    native_click_pending_ = false;
    mark_dirty();
  } else if (modal_ == Modal::JoinInvite && focused_input_.empty()) {
    focused_input_ = "invite";
    native_click_pending_ = false;
    mark_dirty();
  }
}

void AppUI::submit_native_input() {
  if (view_ == View::Setup) connect_server(server_input_);
  else if (view_ == View::Auth) submit_auth();
  else if (view_ == View::Welcome) confirm_name();
  else if (modal_ == Modal::CreateRoom || modal_ == Modal::EditRoom) save_room();
  else if (modal_ == Modal::JoinInvite) join_invite(invite_input_);
}

LRESULT CALLBACK AppUI::native_input_host_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* app = reinterpret_cast<AppUI*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (msg == WM_NCCREATE) {
    auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
    app = cs ? static_cast<AppUI*>(cs->lpCreateParams) : nullptr;
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
    return DefWindowProcW(hwnd, msg, wp, lp);
  }
  switch (msg) {
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: {
      HDC dc = reinterpret_cast<HDC>(wp);
      if (app && app->native_bg_brush_) {
        SetTextColor(dc, app->native_fg_color_);
        SetBkColor(dc, app->native_bg_color_);
        return reinterpret_cast<LRESULT>(app->native_bg_brush_);
      }
      break;
    }
    case WM_ERASEBKGND: {
      if (app && app->native_bg_brush_) {
        HDC dc = reinterpret_cast<HDC>(wp);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        FillRect(dc, &rc, app->native_bg_brush_);
        return 1;
      }
      break;
    }
    case WM_COMMAND:
      if (app && HIWORD(wp) == EN_CHANGE) {
        HWND edit = reinterpret_cast<HWND>(lp);
        if (edit) app->on_native_edit_change(edit);
      }
      return 0;
    case WM_ACTIVATE:
      if (app && LOWORD(wp) == WA_INACTIVE) {
        HWND next = reinterpret_cast<HWND>(lp);
        // Activating the owner is a click on the main window; its mouse handler
        // decides whether to keep or move input focus. Leaving for another app
        // or minimizing must not leave a tool popup floating on screen.
        if (next != app->hwnd_) app->on_native_host_deactivated(next);
      }
      return 0;
    case WM_NCDESTROY:
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
      break;
    default:
      break;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK AppUI::native_edit_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* app = reinterpret_cast<AppUI*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  WNDPROC old = nullptr;
  if (app) {
    if (hwnd == app->native_edit_single_) old = app->native_edit_single_old_;
    else if (hwnd == app->native_edit_password_) old = app->native_edit_password_old_;
    else if (hwnd == app->native_edit_multi_) old = app->native_edit_multi_old_;
  }
  if (msg == WM_NCDESTROY) {
    LRESULT result = old ? CallWindowProcW(old, hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
    return result;
  }
  if (!app || !old) return DefWindowProcW(hwnd, msg, wp, lp);
  if (msg == WM_GETDLGCODE) {
    // Keep Tab and Escape in the editor; Enter is handled explicitly below.
    return DLGC_WANTALLKEYS | DLGC_WANTCHARS;
  }
  if (msg == WM_MOUSEWHEEL && hwnd != app->native_edit_multi_) {
    float delta = static_cast<float>(static_cast<short>(HIWORD(wp))) / WHEEL_DELTA;
    app->on_mouse_wheel(delta);
    return 0;
  }
  if (msg == WM_KEYDOWN) {
    bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
    bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    if (ctrl && !alt && !shift && (wp == 'A' || wp == 'a')) {
      SendMessageW(hwnd, EM_SETSEL, 0, -1);
      return 0;
    }
    if (ctrl && !alt && !shift && wp == VK_BACK) {
      DWORD s = 0, e = 0;
      SendMessageW(hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&s), reinterpret_cast<LPARAM>(&e));
      if (s == e && s > 0) {
        std::wstring text = app->read_native_edit_text(hwnd);
        size_t pos = std::min<size_t>(s, text.size());
        auto is_sep = [](wchar_t ch) {
          return ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n' || ch == L'/' || ch == L'\\' || ch == L'.' || ch == L'-' || ch == L'_';
        };
        while (pos > 0 && is_sep(text[pos - 1])) --pos;
        while (pos > 0 && !is_sep(text[pos - 1])) --pos;
        SendMessageW(hwnd, EM_SETSEL, static_cast<WPARAM>(pos), static_cast<LPARAM>(s));
        SendMessageW(hwnd, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L""));
      } else if (s != e) {
        SendMessageW(hwnd, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L""));
      }
      return 0;
    }
    if (wp == VK_ESCAPE) {
      app->handle_escape();
      return 0;
    }
    if (wp == VK_TAB) {
      app->cycle_native_input(shift);
      return 0;
    }
    if (wp == VK_RETURN) {
      bool multiline = hwnd == app->native_edit_multi_;
      bool composing = false;
      HIMC imc = ImmGetContext(hwnd);
      if (imc) {
        composing = ImmGetCompositionStringW(imc, GCS_COMPSTR, nullptr, 0) > 0;
        ImmReleaseContext(hwnd, imc);
      }
      if (!composing && ((!multiline && !shift) || (multiline && ctrl))) {
        app->native_suppress_return_ = true;
        app->submit_native_input();
        return 0;
      }
    }
  }
  if (msg == WM_CHAR && (wp == 1 || wp == 0x7F)) return 0;
  if (msg == WM_CHAR && (wp == '\r' || wp == '\n') && app->native_suppress_return_) {
    app->native_suppress_return_ = false;
    return 0;
  }
  if (msg == WM_CHAR && wp == '\t') return 0;
  if (msg == WM_PAINT && hwnd == app->native_edit_multi_ && !wp &&
      GetWindowTextLengthW(hwnd) == 0 && !app->native_applied_placeholder_.empty()) {
    LRESULT res = CallWindowProcW(old, hwnd, msg, wp, lp);
    if (HDC dc = GetDC(hwnd)) {
      RECT fmt{};
      SendMessageW(hwnd, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&fmt));
      HGDIOBJ prev = app->native_font_ ? SelectObject(dc, app->native_font_) : nullptr;
      SetBkMode(dc, TRANSPARENT);
      SetTextColor(dc, app->native_placeholder_color_);
      DrawTextW(dc, app->native_applied_placeholder_.c_str(), -1, &fmt, DT_LEFT | DT_TOP | DT_WORDBREAK | DT_NOPREFIX);
      if (prev) SelectObject(dc, prev);
      ReleaseDC(hwnd, dc);
    }
    return res;
  }
  return CallWindowProcW(old, hwnd, msg, wp, lp);
}

void AppUI::add_hit(const D2D1_RECT_F& r, std::function<void()> fn) {
  hits_.push_back({r, std::move(fn), false, "", true});
}

void AppUI::add_tooltip(const D2D1_RECT_F& r, const std::string& text, bool below) {
  if (!text.empty()) tooltips_.push_back({r, text, below});
}

void AppUI::draw_active_tooltip() {
  if (tip_alpha_ <= 0.01f || hover_tip_text_.empty()) return;
  renderer_.draw_tooltip(hover_tip_rect_, hover_tip_text_, tip_alpha_, hover_tip_below_, theme());
}

void AppUI::draw_button(const D2D1_RECT_F& r, const std::string& label, Icon icon, bool primary, bool danger, bool quiet, bool disabled, std::function<void()> fn, bool compact, bool quiet_ink) {
  const Theme& t = theme();
  bool hover = !disabled && pt_in_rect(mouse_x_, mouse_y_, r);
  bool pressed = hover && mouse_down_;
  uint64_t kh = anim_key("btnh", static_cast<int64_t>(std::lround(r.left)), static_cast<int64_t>(std::lround(r.top)), label);
  uint64_t kbg = anim_key("btbg", static_cast<int64_t>(std::lround(r.left)), static_cast<int64_t>(std::lround(r.top)), label);
  uint64_t kp = anim_key("btnp", static_cast<int64_t>(std::lround(r.left)), static_cast<int64_t>(std::lround(r.top)), label);
  float ht = spring(kh, hover ? 1.0f : 0.0f, 340.0f, 22.0f);
  float bg_t = tween(kbg, hover ? 1.0f : 0.0f, 24.0f);
  float pt_v = tween(kp, pressed ? 1.0f : 0.0f, 32.0f);

  float h = r.bottom - r.top;
  float rad = quiet ? 12.0f : h * 0.5f;
  D2D1_RECT_F dr = r;
  float dy_off = -2.0f * ht + (quiet ? 2.5f : 4.0f) * pt_v;
  dr.top += dy_off;
  dr.bottom += dy_off;

  D2D1_COLOR_F hover_bg = primary ? mix(t.primary, hex(0x000000), 0.88f)
                        : danger ? mix(t.danger, t.paper, 0.10f)
                                 : t.control_hover;
  D2D1_COLOR_F base_bg = primary ? t.primary : quiet ? D2D1::ColorF(hover_bg.r, hover_bg.g, hover_bg.b, 0.0f) : t.paper;
  D2D1_COLOR_F bg = mix(hover_bg, base_bg, bg_t);
  D2D1_COLOR_F quiet_fg = quiet_ink ? t.ink : mix(t.ink, t.muted, bg_t);
  D2D1_COLOR_F danger_fg = quiet ? t.danger : mix(t.danger, t.ink, 0.70f);
  D2D1_COLOR_F fg = primary ? t.primary_ink : danger ? danger_fg : (quiet ? quiet_fg : t.ink);
  D2D1_COLOR_F edge = primary ? bg : danger ? t.danger : mix(t.ink, t.control_edge, bg_t);
  if (disabled) { bg.a *= 0.45f; fg.a *= 0.45f; edge.a *= 0.45f; }

  float shadow_y = 3.0f * (1.0f - pt_v);
  if (!quiet && !disabled && shadow_y > 0.2f) {
    renderer_.fill_round(D2D1::RectF(dr.left, dr.top + shadow_y, dr.right, dr.bottom + shadow_y), rad, t.surface_shade);
  }
  if (bg.a > 0.01f) renderer_.fill_round(dr, rad, bg);
  if (!quiet) renderer_.stroke_round(dr, rad, edge, 2.0f);

  float font_sz = compact ? 12.5f : 13.0f;
  float icon_sz = compact ? 16.0f : 17.0f;
  float cx = (dr.left + dr.right) * 0.5f;
  float cy = (dr.top + dr.bottom) * 0.5f;

  if (icon != Icon::None && !label.empty()) {
    float tw = renderer_.measure_text_width(label, font_sz, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    float total = icon_sz + 7.0f + tw;
    float sx = cx - total * 0.5f;
    renderer_.draw_icon(icon, sx + icon_sz * 0.5f, cy, icon_sz, fg, 1.9f);
    renderer_.draw_text(label, D2D1::RectF(sx + icon_sz + 7.0f, dr.top, dr.right, dr.bottom), fg, font_sz, DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Left);
  } else if (icon != Icon::None) {
    renderer_.draw_icon(icon, cx, cy, icon_sz, fg, 1.9f);
  } else {
    renderer_.draw_text(label, dr, fg, font_sz, DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Center);
  }

  if (!disabled && fn) add_hit(r, std::move(fn));
}

void AppUI::draw_icon_btn(const D2D1_RECT_F& r, Icon icon, bool active, bool disabled, std::function<void()> fn, bool dark_overlay) {
  const Theme& t = theme();
  bool hover = !disabled && pt_in_rect(mouse_x_, mouse_y_, r);
  bool pressed = hover && mouse_down_;
  float ht = tween(anim_key("icnh", static_cast<int64_t>(std::lround(r.left)) * 31 + static_cast<int64_t>(icon), static_cast<int64_t>(std::lround(r.top))), hover ? 1.0f : 0.0f, 20.0f);
  float pt_v = tween(anim_key("icnp", static_cast<int64_t>(std::lround(r.left)) * 31 + static_cast<int64_t>(icon), static_cast<int64_t>(std::lround(r.top))), pressed ? 1.0f : 0.0f, 30.0f);
  float rad = 10.0f;
  D2D1_RECT_F dr{r.left, r.top + pt_v * 1.2f, r.right, r.bottom + pt_v * 1.2f};
  // Exact match to Web .sw-playback .lr-btn.is-quiet: transparent at rest, translucent highlight on hover/active
  D2D1_COLOR_F bg = dark_overlay
                        ? (active ? hex(0xFFFFFF, 0.24f) : (ht > 0.01f ? hex(0xFFFFFF, 0.14f * ht) : D2D1::ColorF(0, 0, 0, 0)))
                        : (active ? t.control_selected : D2D1::ColorF(t.control_hover.r, t.control_hover.g, t.control_hover.b, ht));
  D2D1_COLOR_F fg = dark_overlay
                        ? hex(0xFFFFFF, active ? 0.98f : (0.68f + 0.30f * ht))
                        : (active ? t.control_selected_ink : mix(t.ink, t.muted, ht));
  if (disabled) fg.a *= 0.42f;
  if (bg.a > 0.005f) renderer_.fill_round(dr, rad, bg);
  float isz = (icon == Icon::Help) ? 18.0f : 16.0f;
  renderer_.draw_icon(icon, (dr.left + dr.right) * 0.5f, (dr.top + dr.bottom) * 0.5f, isz, fg, dark_overlay ? 1.65f : 1.70f);
  if (!disabled && fn) add_hit(r, std::move(fn));
}

void AppUI::draw_input(const std::string& id, const D2D1_RECT_F& r, std::string& value, const std::string& placeholder, Icon icon, bool password, bool multiline, size_t max_len) {
  const Theme& t = theme();
  bool focused = (focused_input_ == id);
  float rad = 18.0f;
  if (focused) {
    renderer_.stroke_round(D2D1::RectF(r.left - 3, r.top - 3, r.right + 3, r.bottom + 3), rad + 3, hex(0x3478E5, 0.35f), 3.0f);
  }
  renderer_.fill_round(r, rad, t.paper);
  renderer_.stroke_round(r, rad, focused ? t.action : t.control_edge, 2.0f);

  float tx = r.left + 16.0f;
  if (icon != Icon::None) {
    renderer_.draw_icon(icon, r.left + 22.0f, (r.top + r.bottom) * 0.5f, 17.0f, t.muted, 1.8f);
    tx = r.left + 40.0f;
  }

  D2D1_RECT_F tr{tx, r.top + (multiline ? 12.0f : 0.0f), r.right - 16.0f, r.bottom - (multiline ? 12.0f : 0.0f)};
  // The focused field is rendered by a borderless native EDIT control aligned inside the D2D shell.
  if (!focused) {
    std::string shown = password ? std::string(utf8_len(value), '*') : value;
    renderer_.set_clip(tr);
    if (shown.empty()) renderer_.draw_text(placeholder, tr, mix(t.ink, t.paper, 0.62f), 14.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Left, !multiline, true, false, multiline);
    else renderer_.draw_text(shown, tr, t.ink, 14.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Left, !multiline, false, false, multiline);
    renderer_.pop_clip();
  } else {
    native_pending_valid_ = true;
    native_pending_id_ = id;
    native_pending_rect_ = r;
    native_pending_text_rect_ = tr;
    native_pending_placeholder_ = placeholder;
    native_pending_password_ = password;
    native_pending_multiline_ = multiline;
    native_pending_max_len_ = max_len;
  }

  hits_.push_back({r, [this, id] { focused_input_ = id; mark_dirty(); }, true, id, false});
}

void AppUI::draw_chip(const D2D1_RECT_F& r, const std::string& label, bool selected, bool disabled, std::function<void()> fn) {
  const Theme& t = theme();
  bool hover = !disabled && pt_in_rect(mouse_x_, mouse_y_, r);
  bool pressed = hover && mouse_down_;
  float ht = spring(anim_key("chph", static_cast<int64_t>(std::lround(r.left)), static_cast<int64_t>(std::lround(r.top)), label), hover ? 1.0f : 0.0f, 340.0f, 22.0f);
  float pt_v = tween(anim_key("chpp", static_cast<int64_t>(std::lround(r.left)), static_cast<int64_t>(std::lround(r.top)), label), pressed ? 1.0f : 0.0f, 32.0f);
  float st = tween(anim_key("chps", static_cast<int64_t>(std::lround(r.left)), static_cast<int64_t>(std::lround(r.top)), label), selected ? 1.0f : 0.0f, 22.0f);
  float rad = (r.bottom - r.top) * 0.5f;
  float dy_off = -2.0f * ht + 4.0f * pt_v;
  D2D1_RECT_F dr{r.left, r.top + dy_off, r.right, r.bottom + dy_off};
  float hc = std::clamp(ht, 0.0f, 1.0f);
  D2D1_COLOR_F unsel_bg = mix(t.control_hover, t.paper, hc);
  D2D1_COLOR_F bg = mix(t.control_selected, unsel_bg, st);
  D2D1_COLOR_F fg = mix(t.control_selected_ink, t.ink, st);
  D2D1_COLOR_F edge = mix(t.action, t.control_edge, st);
  if (disabled) { bg.a *= 0.45f; fg.a *= 0.45f; edge.a *= 0.45f; }
  float sy = 2.5f * (1.0f - pt_v);
  if (!disabled && sy > 0.2f) {
    renderer_.fill_round(D2D1::RectF(dr.left, dr.top + sy, dr.right, dr.bottom + sy), rad, t.surface_shade);
  }
  renderer_.fill_round(dr, rad, bg);
  renderer_.stroke_round(dr, rad, edge, 2.0f);
  renderer_.draw_text(label, dr, fg, 12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Center);
  if (!disabled && fn) add_hit(r, std::move(fn));
}

void AppUI::draw_dsc_chip(const D2D1_RECT_F& r, const std::string& label, bool selected, bool disabled, std::function<void()> fn) {
  // Exact .dsc-chip from capture-picker.css: 10px radius, 1px border, flat (no bottom shadow), scale(.97) on press
  const Theme& t = theme();
  bool hover = !disabled && pt_in_rect(mouse_x_, mouse_y_, r);
  bool pressed = hover && mouse_down_;
  float ht = tween(anim_key("dchph", static_cast<int64_t>(std::lround(r.left)), static_cast<int64_t>(std::lround(r.top)), label), hover ? 1.0f : 0.0f, 18.0f);
  float pt_v = tween(anim_key("dchpp", static_cast<int64_t>(std::lround(r.left)), static_cast<int64_t>(std::lround(r.top)), label), pressed ? 1.0f : 0.0f, 30.0f);
  float st = tween(anim_key("dchps", static_cast<int64_t>(std::lround(r.left)), static_cast<int64_t>(std::lround(r.top)), label), selected ? 1.0f : 0.0f, 22.0f);
  float sc = 1.0f - 0.03f * pt_v;
  float cw = (r.right - r.left) * sc, ch = (r.bottom - r.top) * sc;
  float cx = (r.left + r.right) * 0.5f, cy = (r.top + r.bottom) * 0.5f;
  D2D1_RECT_F dr{cx - cw * 0.5f, cy - ch * 0.5f, cx + cw * 0.5f, cy + ch * 0.5f};
  D2D1_COLOR_F bg = mix(t.control_selected, mix(t.control_hover, t.paper, ht), st);
  D2D1_COLOR_F fg = mix(t.control_selected_ink, t.ink, st);
  D2D1_COLOR_F edge = mix(t.action, t.control_edge, st);
  if (disabled) { bg.a *= 0.45f; fg.a *= 0.45f; edge.a *= 0.45f; }
  renderer_.fill_round(dr, 10.0f, bg);
  renderer_.stroke_round(dr, 10.0f, edge, 1.0f);
  renderer_.draw_text(label, dr, fg, 12.0f, selected ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Center);
  if (!disabled && fn) add_hit(r, std::move(fn));
}

void AppUI::draw_checkbox(const D2D1_RECT_F& r, const std::string& label, bool checked, bool disabled, std::function<void()> fn) {
  // Exact .dsc-check from capture-picker.css: 16x16 accent checkbox + 8px gap + 13px label
  const Theme& t = theme();
  float cy = (r.top + r.bottom) * 0.5f;
  D2D1_RECT_F box{r.left, cy - 8.0f, r.left + 16.0f, cy + 8.0f};
  float ct = tween(anim_key("chkb", static_cast<int64_t>(std::lround(r.left)), static_cast<int64_t>(std::lround(r.top)), label), checked ? 1.0f : 0.0f, 24.0f);
  D2D1_COLOR_F bg = mix(t.action, t.paper, ct);
  D2D1_COLOR_F edge = mix(t.action, t.control_edge, ct);
  D2D1_COLOR_F fg = t.ink;
  if (disabled) { bg.a *= 0.55f; edge.a *= 0.55f; fg.a *= 0.55f; }
  renderer_.fill_round(box, 4.0f, bg);
  renderer_.stroke_round(box, 4.0f, edge, 1.4f);
  if (ct > 0.1f) {
    D2D1_COLOR_F chk{t.action_ink.r, t.action_ink.g, t.action_ink.b, t.action_ink.a * ct};
    renderer_.draw_icon(Icon::Check, (box.left + box.right) * 0.5f, cy, 12.0f, chk, 2.2f);
  }
  renderer_.draw_text(label, D2D1::RectF(box.right + 8.0f, r.top, r.right, r.bottom), fg, 13.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Left);
  if (!disabled && fn) add_hit(r, std::move(fn));
}

void AppUI::draw_switch(const D2D1_RECT_F& r, const std::string& label, Icon icon, bool checked, std::function<void()> fn) {
  const Theme& t = theme();
  bool hover = pt_in_rect(mouse_x_, mouse_y_, r);
  bool pressed = hover && mouse_down_;
  float ct = spring(anim_key("swtc", static_cast<int64_t>(std::lround(r.left)), static_cast<int64_t>(std::lround(r.top)), label), checked ? 1.0f : 0.0f, 340.0f, 22.0f);
  float stretch = tween(anim_key("swtp", static_cast<int64_t>(std::lround(r.left)), static_cast<int64_t>(std::lround(r.top)), label), pressed ? 1.0f : 0.0f, 28.0f);
  float ctc = std::clamp(ct, 0.0f, 1.0f);
  float cy = (r.top + r.bottom) * 0.5f;
  float x = r.left;
  if (icon != Icon::None) {
    renderer_.draw_icon(icon, x + 9.0f, cy, 16.0f, t.muted);
    x += 26.0f;
  }
  renderer_.draw_text(label, D2D1::RectF(x, r.top, r.right - 64.0f, r.bottom), t.ink, 13.0f, DWRITE_FONT_WEIGHT_MEDIUM, TextAlign::Left);
  // Exact .lr-switch: 58x34, spring-sliding 24px knob + --action-deep checked fill + active stretch
  D2D1_RECT_F track{r.right - 56.0f, cy - 16.0f, r.right, cy + 16.0f};
  D2D1_COLOR_F tbg = mix(t.action_deep, t.paper, ctc);
  D2D1_COLOR_F tedge = mix(t.action_deep, t.control_edge, ctc);
  D2D1_COLOR_F kcol = mix(t.action_ink, t.ink, ctc);
  renderer_.fill_round(track, 16.0f, tbg);
  renderer_.stroke_round(track, 16.0f, tedge, 2.0f);
  float kx = (track.left + 15.0f) + (track.right - track.left - 30.0f) * ct;
  float krx = 11.0f * (1.0f + 0.18f * stretch);
  renderer_.fill_round(D2D1::RectF(kx - krx, cy - 11.0f, kx + krx, cy + 11.0f), 11.0f, kcol);
  if (fn) add_hit(r, std::move(fn));
}

void AppUI::draw_switch_item(const D2D1_RECT_F& r, const std::string& label, bool checked, std::function<void()> fn) {
  // Exact Web SwitchItem (.lr-switch-item): 58x34 pill switch on LEFT + 9px gap + label
  const Theme& t = theme();
  bool hover = pt_in_rect(mouse_x_, mouse_y_, r);
  bool pressed = hover && mouse_down_;
  float ct = spring(anim_key("swic", static_cast<int64_t>(std::lround(r.left)), static_cast<int64_t>(std::lround(r.top)), label), checked ? 1.0f : 0.0f, 340.0f, 22.0f);
  float stretch = tween(anim_key("swip", static_cast<int64_t>(std::lround(r.left)), static_cast<int64_t>(std::lround(r.top)), label), pressed ? 1.0f : 0.0f, 28.0f);
  float ctc = std::clamp(ct, 0.0f, 1.0f);
  float cy = (r.top + r.bottom) * 0.5f;
  D2D1_RECT_F track{r.left, cy - 17.0f, r.left + 58.0f, cy + 17.0f};
  D2D1_COLOR_F tbg = mix(t.action_deep, t.paper, ctc);
  D2D1_COLOR_F tedge = mix(t.action_deep, t.control_edge, ctc);
  D2D1_COLOR_F kcol = mix(t.action_ink, t.ink, ctc);
  renderer_.fill_round(track, 17.0f, tbg);
  renderer_.stroke_round(track, 17.0f, tedge, 2.0f);
  float kx = (track.left + 15.0f) + (track.right - track.left - 30.0f) * ct;
  float krx = 11.5f * (1.0f + 0.18f * stretch);
  renderer_.fill_round(D2D1::RectF(kx - krx, cy - 11.5f, kx + krx, cy + 11.5f), 11.5f, kcol);
  renderer_.draw_text(label, D2D1::RectF(track.right + 10.0f, r.top, r.right, r.bottom), t.ink, 12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Left);
  if (fn) add_hit(r, std::move(fn));
}

void AppUI::draw_segmented_tabs(const D2D1_RECT_F& r, const std::string& lbl0, Icon ic0, const std::string& lbl1, Icon ic1, int active_idx, std::function<void(int)> on_select) {
  // Exact .lr-toggle from segmented-control.css: outer pill + spring-sliding selected pill with 2px action ring
  const Theme& t = theme();
  float h = r.bottom - r.top;
  float half = (r.right - r.left - 8.0f) * 0.5f;
  renderer_.fill_round(D2D1::RectF(r.left, r.top + 3.0f, r.right, r.bottom + 3.0f), h * 0.5f, t.surface_shade);
  renderer_.fill_round(r, h * 0.5f, t.paper);
  renderer_.stroke_round(r, h * 0.5f, t.control_edge, 2.0f);

  float st = spring(anim_key("segt", static_cast<int64_t>(std::lround(r.left)), static_cast<int64_t>(std::lround(r.top))), static_cast<float>(active_idx), 340.0f, 22.0f);
  float px = r.left + 4.0f + st * half;
  D2D1_RECT_F pill{px, r.top + 4.0f, px + half, r.bottom - 4.0f};
  renderer_.fill_round(pill, (h - 8.0f) * 0.5f, t.control_selected);
  renderer_.stroke_round(pill, (h - 8.0f) * 0.5f, t.action, 2.0f);

  const std::string* lbls[2] = {&lbl0, &lbl1};
  Icon ics[2] = {ic0, ic1};
  for (int i = 0; i < 2; ++i) {
    D2D1_RECT_F sr{r.left + 4.0f + i * half, r.top + 4.0f, r.left + 4.0f + (i + 1) * half, r.bottom - 4.0f};
    bool sel = (active_idx == i);
    bool hov = !sel && pt_in_rect(mouse_x_, mouse_y_, sr);
    if (hov) renderer_.fill_round(sr, (h - 8.0f) * 0.5f, t.control_hover);
    D2D1_COLOR_F fg = sel ? t.control_selected_ink : (hov ? t.ink : mix(t.ink, t.paper, 0.68f));
    float tw = renderer_.measure_text_width(*lbls[i], 12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    float total = 18.0f + 7.0f + tw;
    float sx = (sr.left + sr.right - total) * 0.5f;
    renderer_.draw_icon(ics[i], sx + 9.0f, (sr.top + sr.bottom) * 0.5f, 17.0f, fg, 1.9f);
    renderer_.draw_text(*lbls[i], D2D1::RectF(sx + 25.0f, sr.top, sr.right, sr.bottom), fg, 12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Left);
    add_hit(sr, [on_select, i] { if (on_select) on_select(i); });
  }
}

void AppUI::draw_lang_toggle(const D2D1_RECT_F& r) {
  const Theme& t = theme();
  bool en = (config_.lang == "en");
  float h = r.bottom - r.top;
  float seg = (r.right - r.left - 8.0f) * 0.5f;
  renderer_.fill_round(D2D1::RectF(r.left, r.top + 2.0f, r.right, r.bottom + 2.0f), h * 0.5f, t.surface_shade);
  renderer_.fill_round(r, h * 0.5f, t.paper);
  renderer_.stroke_round(r, h * 0.5f, t.control_edge, 2.0f);

  float st = spring(anim_key("langt", 0, 0), en ? 1.0f : 0.0f, 340.0f, 22.0f);
  float px = r.left + 4.0f + st * seg;
  D2D1_RECT_F pill{px, r.top + 4.0f, px + seg, r.bottom - 4.0f};
  renderer_.fill_round(pill, (h - 8.0f) * 0.5f, t.control_selected);
  renderer_.stroke_round(pill, (h - 8.0f) * 0.5f, t.action, 2.0f);

  const char* lbls[2] = {"中", "EN"};
  for (int i = 0; i < 2; ++i) {
    D2D1_RECT_F sr{r.left + 4.0f + i * seg, r.top + 4.0f, r.left + 4.0f + (i + 1) * seg, r.bottom - 4.0f};
    bool sel = (en == (i == 1));
    bool hov = !sel && pt_in_rect(mouse_x_, mouse_y_, sr);
    if (hov) renderer_.fill_round(sr, (h - 8.0f) * 0.5f, t.control_hover);
    D2D1_COLOR_F fg = sel ? t.control_selected_ink : (hov ? t.ink : mix(t.ink, t.paper, 0.68f));
    renderer_.draw_text(lbls[i], sr, fg, 12.0f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Center);
    add_hit(sr, [this, i] {
      config_.lang = (i == 1) ? "en" : "zh";
      set_english(i == 1);
      config_.save();
      if (rtc_connected_) rtc_state_ = piik::t("conn.connected");
      else if (rtc_connecting_) rtc_state_ = piik::t("setup.connecting");
      else if (rtc_state_ == "准备就绪" || rtc_state_ == "Ready") rtc_state_ = piik::t("common.ready");
      else if (rtc_state_ == "已断开" || rtc_state_ == "Disconnected") rtc_state_ = piik::t("conn.disconnected");
      mark_dirty();
    });
  }
}

void AppUI::draw_slider(const D2D1_RECT_F& r, int value, int min_v, int max_v, std::function<void(int)> on_change, bool light_on_dark) {
  const Theme& t = theme();
  float cy = (r.top + r.bottom) * 0.5f;
  float frac = max_v > min_v ? std::clamp(static_cast<float>(value - min_v) / static_cast<float>(max_v - min_v), 0.0f, 1.0f) : 0.0f;
  D2D1_RECT_F bar{r.left, cy - 3.0f, r.right, cy + 3.0f};
  renderer_.fill_round(bar, 3.0f, light_on_dark ? hex(0xFFFFFF, 0.30f) : t.wall2);
  float kx = bar.left + (bar.right - bar.left) * frac;
  renderer_.fill_round(D2D1::RectF(bar.left, bar.top, kx, bar.bottom), 3.0f, light_on_dark ? hex(0xFFFFFF) : t.action);
  if (light_on_dark) {
    renderer_.draw_circle(kx, cy, 7.0f, hex(0xFFFFFF));
  } else {
    // Exact .lr-sharing-panel input[type="range"]::-webkit-slider-thumb: 20px thumb, 3px paper border, 1px action ring
    bool hov = pt_in_rect(mouse_x_, mouse_y_, r) || (dragging_slider_active_ && std::fabs(dragging_slider_.rect.left - r.left) < 1.0f);
    float sc = hov ? 1.10f : 1.0f;
    renderer_.draw_circle(kx, cy, 10.5f * sc, t.action);
    renderer_.draw_circle(kx, cy, 9.5f * sc, t.paper);
    renderer_.draw_circle(kx, cy, 6.8f * sc, t.action);
  }
  sliders_.push_back({r, min_v, max_v, std::move(on_change)});
}

void AppUI::draw_progress_raw(const D2D1_RECT_F& r, bool available, double remaining, double total, bool low_warn) {
  const Theme& t = theme();
  float h = r.bottom - r.top;
  renderer_.fill_round(r, h * 0.5f, available ? t.line : D2D1::ColorF(t.line.r, t.line.g, t.line.b, t.line.a * 0.45f));
  if (!available || total <= 0.0) return;
  float frac = std::clamp(static_cast<float>(remaining / total), 0.0f, 1.0f);
  D2D1_COLOR_F c = (low_warn || frac <= 0.2f) ? t.danger : (frac <= 0.5f ? t.warn : t.live);
  float fw = std::max(h, (r.right - r.left) * frac);
  renderer_.fill_round(D2D1::RectF(r.left, r.top, r.left + fw, r.bottom), h * 0.5f, c);
}

void AppUI::draw_progress(const D2D1_RECT_F& r, const UsageInfo& u) {
  bool avail = (u.status == "ok" && u.has_remaining && u.has_total && u.total > 0.0);
  draw_progress_raw(r, avail, u.remaining, u.total, u.is_low_balance());
}

void AppUI::draw_name_tag(float x, float y, const std::string& name, const std::string& identity, float& out_w) {
  // Exact match to .lr-name-tag: height 40px, border 2.5px solid var(--ink), pill radius, participantColor(identity) dot
  const Theme& t = theme();
  float tw = std::min(140.0f, renderer_.measure_text_width(name, 13.0f, DWRITE_FONT_WEIGHT_BOLD));
  out_w = 28.0f + tw + 13.0f;
  D2D1_RECT_F pill{x, y, x + out_w, y + 40.0f};
  renderer_.fill_round(pill, 20.0f, t.paper);
  renderer_.stroke_round(pill, 20.0f, t.ink, 2.5f);
  D2D1_COLOR_F dot = participant_color(identity);
  renderer_.draw_circle(x + 15.5f, y + 20.0f, 4.5f, dot);
  renderer_.draw_text(name, D2D1::RectF(x + 25.0f, y, pill.right - 10.0f, pill.bottom), t.ink, 13.0f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Left);
}

void AppUI::draw_header() {
  const Theme& t = theme();
  float W = renderer_.width();
  // Left brand button with hover bg, press bounce & BrandMark wink animation
  D2D1_RECT_F brand_r{18, 12, view_ == View::Room ? 82.0f : 60.0f, 56};
  bool brand_hover = modal_ == Modal::None && pt_in_rect(mouse_x_, mouse_y_, brand_r);
  if (brand_hover && !brand_hover_prev_ && brand_anim_sec_ >= 1.55f) {
    brand_anim_sec_ = 0.0f;  // Replay cute wink + sparkles on hover!
  }
  brand_hover_prev_ = brand_hover;
  float bh = tween(anim_key("brdh", 0, 0), brand_hover ? 1.0f : 0.0f, 18.0f);
  float bp = tween(anim_key("brdp", 0, 0), (brand_hover && mouse_down_) ? 1.0f : 0.0f, 28.0f);
  if (bh > 0.01f) {
    renderer_.fill_round(brand_r, 12.0f, D2D1::ColorF(t.wall2.r, t.wall2.g, t.wall2.b, bh));
  }
  float bscale = 1.0f - 0.08f * bp;
  if (view_ == View::Room) {
    renderer_.draw_icon(Icon::ChevronLeft, 29, 34, 15, t.muted);
    renderer_.draw_brand_mark(56, 34, 34 * bscale, t.ink, brand_anim_sec_, t.dark);
    add_hit(brand_r, [this] { leave_room(); });
    add_tooltip(brand_r, piik::t("header.backToLobby"), true);
  } else {
    renderer_.draw_brand_mark(39, 34, 34 * bscale, t.ink, brand_anim_sec_, t.dark);
  }

  float rx = W - 18.0f;
  // Help button (.lr-btn.is-compact.is-quiet: 44x44)
  D2D1_RECT_F help_r{rx - 44, 12, rx, 56};
  draw_icon_btn(help_r, Icon::Help, modal_ == Modal::Help, false, [this] { modal_ = Modal::Help; show_troubleshoot_ = false; mark_dirty(); });
  add_tooltip(help_r, piik::t("help.subtitleDesktop"), true);
  rx -= 52.0f;

  // Theme toggle (.lr-btn.is-compact: height 44px)
  std::string theme_lbl = config_.dark_theme ? piik::t("header.themeLight") : piik::t("header.themeDark");
  float theme_w = std::max(76.0f, 44.0f + renderer_.measure_text_width(theme_lbl, 12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD) + 12.0f);
  D2D1_RECT_F theme_r{rx - theme_w, 12, rx, 56};
  draw_button(theme_r, theme_lbl, config_.dark_theme ? Icon::Sun : Icon::Moon, false, false, false, false, [this] {
    config_.dark_theme = !config_.dark_theme;
    config_.theme_overridden = true;
    config_.save();
    set_dwm_dark(hwnd_, config_.dark_theme);
    mark_dirty();
  }, true);
  add_tooltip(theme_r, config_.dark_theme ? piik::t("header.switchToLight") : piik::t("header.switchToDark"), true);
  rx -= theme_w + 10.0f;

  // Language toggle (.lr-lang: 中 | EN)
  float lang_w = 76.0f;
  D2D1_RECT_F lang_r{rx - lang_w, 12, rx, 56};
  draw_lang_toggle(lang_r);
  add_tooltip(lang_r, piik::t("header.switchLang"), true);
  rx -= lang_w + 10.0f;

  // Native component manager shortcut
  if (view_ != View::Welcome && view_ != View::Setup && view_ != View::Auth) {
    std::string comp_lbl = piik::t("header.addOns");
    float comp_w = std::max(100.0f, 44.0f + renderer_.measure_text_width(comp_lbl, 12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD) + 14.0f);
    D2D1_RECT_F component_r{rx - comp_w, 12, rx, 56};
    draw_button(component_r, comp_lbl, Icon::Download, false, false, false, false, [this] {
      settings_tab_ = 0;
      settings_details_open_ = true;
      modal_ = Modal::NativeComponents;
      mark_dirty();
    }, true);
    add_tooltip(component_r, piik::t("header.addOnsSubShort"), true);
    rx -= comp_w + 10.0f;
  }

  // Service status button (outside room)
  if (view_ != View::Room && view_ != View::Welcome && view_ != View::Setup && view_ != View::Auth) {
    std::string st_lbl = piik::t("header.statusShort");
    float st_w = std::max(84.0f, 44.0f + renderer_.measure_text_width(st_lbl, 12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD) + 14.0f);
    D2D1_RECT_F st_r{rx - st_w, 12, rx, 56};
    draw_button(st_r, st_lbl, Icon::Gauge, false, false, false, false, [this] {
      if (view_ == View::Status) {
        view_ = status_return_view_;
      } else {
        status_return_view_ = view_;
        status_scroll_ = 0.0f;
        target_status_scroll_ = 0.0f;
        view_ = View::Status;
        refresh_service_status();
      }
      mark_dirty();
    }, true);
    add_tooltip(st_r, piik::t("status.subtitleShort"), true);
    rx -= st_w + 10.0f;
  }

  // Name tag (.lr-name-tag: height 40px, identity matches Web String(uid || name))
  if (view_ != View::Welcome && view_ != View::Setup && view_ != View::Auth && !config_.username.empty()) {
    std::string ident = (view_ == View::Room && my_uid_ != 0) ? std::to_string(my_uid_) : config_.username;
    float tw = 0;
    float est = 28.0f + std::min(140.0f, renderer_.measure_text_width(config_.username, 13.0f, DWRITE_FONT_WEIGHT_BOLD)) + 13.0f;
    D2D1_RECT_F name_r{rx - est, 14, rx, 54};
    draw_name_tag(name_r.left, name_r.top, config_.username, ident, tw);
    add_hit(name_r, [this] {
      if (view_ == View::Room) return;
      name_input_ = config_.username;
      view_ = View::Welcome;
      focused_input_ = "username";
      mark_dirty();
    });
    if (view_ != View::Room) add_tooltip(name_r, piik::t("header.changeUsername"), true);
    rx -= est + 10.0f;
  }

  // Provider live LED pill inside Room with smooth chase / beat keyframes (.sw-header-provider)
  if (view_ == View::Room) {
    std::string label = provider_label(current_room_.provider);
    float pw = 46.0f + renderer_.measure_text_width(label, 11.5f, DWRITE_FONT_WEIGHT_BOLD);
    D2D1_RECT_F pill{rx - pw, 18, rx, 50};
    renderer_.fill_round(pill, 16.0f, t.wall2);
    for (int i = 0; i < 3; ++i) {
      float dx = pill.left + 15.0f + i * 7.0f;
      float dy = 34.0f;
      float rad = 2.8f;
      D2D1_COLOR_F col = t.live;
      if (rtc_connecting_) {
        col = (i < 2) ? t.warn : mix(t.ink, t.wall2, 0.58f);
        if (i < 2) {
          float ph = std::fmod(anim_time_ + (i == 1 ? 0.15f : 0.0f), 1.0f);
          dy -= 2.4f * std::sin(ph * 3.14159265f);
        }
      } else if (!rtc_connected_) {
        col = (i < 2) ? t.warn : mix(t.ink, t.wall2, 0.58f);
        if (i < 2) {
          float beat = 1.0f - 0.22f * std::sin(std::fmod(anim_time_, 1.1f) / 1.1f * 3.14159265f);
          rad *= beat;
        }
      }
      renderer_.draw_circle(dx, dy, rad, col);
    }
    renderer_.draw_text(label, D2D1::RectF(pill.left + 36.0f, pill.top, pill.right - 10.0f, pill.bottom), t.muted, 11.5f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Left);
    add_tooltip(pill, rtc_state_, true);
  }
}

void AppUI::draw_setup() {
  const Theme& t = theme();
  draw_header();
  float W = renderer_.width(), H = renderer_.height();
  float cw = std::min(500.0f, W - 40.0f);
  float cx = W * 0.5f;
  float top = std::max(64.0f, H * 0.5f - 245.0f);

  // Exact .lr-client-launch-brand inline horizontal lockup: BrandMark(62) + "Piik-RTC" + "." + subtitle
  std::string sub_txt = piik::t("room.screenShareTitle");
  std::string tag_txt = piik::t("welcome.tagline");
  float title_w = renderer_.measure_text_width("Piik-RTC", 36.0f, DWRITE_FONT_WEIGHT_BOLD);
  float dot_w = renderer_.measure_text_width(".", 36.0f, DWRITE_FONT_WEIGHT_BOLD);
  float sub_w = renderer_.measure_text_width(sub_txt, 15.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
  float brand_sz = 62.0f;
  float lockup_w = brand_sz + 14.0f + title_w + dot_w + 6.0f + sub_w;
  float bx = cx - lockup_w * 0.5f;
  renderer_.draw_brand_mark(bx + brand_sz * 0.5f, top + 28.0f, brand_sz, t.ink, brand_anim_sec_, t.dark);
  float tx = bx + brand_sz + 14.0f;
  renderer_.draw_text("Piik-RTC", D2D1::RectF(tx, top + 4.0f, tx + title_w + 8.0f, top + 52.0f), t.ink, 36.0f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Left);
  renderer_.draw_text(".", D2D1::RectF(tx + title_w, top + 4.0f, tx + title_w + dot_w + 8.0f, top + 52.0f), t.dot_accent, 36.0f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Left);
  renderer_.draw_text(sub_txt, D2D1::RectF(tx + title_w + dot_w + 6.0f, top + 19.0f, bx + lockup_w + 14.0f, top + 52.0f), t.muted, 15.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Left);

  float sp_w = renderer_.measure_text_width("✦", 14.0f);
  float wt_w = renderer_.measure_text_width(tag_txt, 14.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
  float wx = cx - (sp_w + 6.0f + wt_w) * 0.5f;
  renderer_.draw_text("✦", D2D1::RectF(wx, top + 68.0f, wx + sp_w + 6.0f, top + 94.0f), hex(0xD7982B), 14.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Left);
  renderer_.draw_text(tag_txt, D2D1::RectF(wx + sp_w + 6.0f, top + 68.0f, wx + sp_w + 6.0f + wt_w + 10.0f, top + 94.0f), t.ink, 14.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Left);

  D2D1_RECT_F card{cx - cw * 0.5f, top + 112.0f, cx + cw * 0.5f, top + 444.0f};
  renderer_.draw_panel(card, 26.0f, t);

  float px = card.left + 26.0f, pr = card.right - 26.0f;
  renderer_.draw_text(piik::t("setup.heading"), D2D1::RectF(px, card.top + 22, pr, card.top + 48), t.ink, 18.0f, DWRITE_FONT_WEIGHT_BOLD);
  renderer_.draw_text(piik::t("setup.subtitle"), D2D1::RectF(px, card.top + 48, pr, card.top + 70), t.muted, 12.5f);
  renderer_.draw_text(piik::t("setup.serverUrl"), D2D1::RectF(px, card.top + 88, pr, card.top + 108), t.muted, 12.0f, DWRITE_FONT_WEIGHT_BOLD);
  if (config_.server_locked) {
    server_input_ = config_.server_url;
    D2D1_RECT_F locked_r{px, card.top + 112, pr, card.top + 160};
    renderer_.fill_round(locked_r, 18.0f, t.wall);
    renderer_.stroke_round(locked_r, 18.0f, t.line, 1.5f);
    renderer_.draw_icon(Icon::Lock, locked_r.left + 22.0f, (locked_r.top + locked_r.bottom) * 0.5f, 17.0f, t.muted, 1.8f);
    renderer_.draw_text(server_input_, D2D1::RectF(locked_r.left + 40.0f, locked_r.top, locked_r.right - 14.0f, locked_r.bottom), t.ink, 14.0f);
    renderer_.draw_text(piik::t("setup.lockedNote"), D2D1::RectF(px, card.top + 168, pr, card.top + 190), t.muted, 11.5f);
  } else {
    draw_input("server", D2D1::RectF(px, card.top + 112, pr, card.top + 160), server_input_, "https://piik.example.com", Icon::Link);
    renderer_.draw_text(piik::t("lobby.desktopInviteNote"), D2D1::RectF(px, card.top + 168, pr, card.top + 190), t.muted, 11.5f);
  }

  draw_button(D2D1::RectF(px, card.top + 206, pr, card.top + 254), busy_.load() ? piik::t("setup.connecting") : (config_.server_locked ? piik::t("updater.retryConnect") : piik::t("setup.connect")), Icon::ArrowRight, true, false, false, busy_.load(), [this] {
    connect_server(config_.server_locked ? config_.server_url : server_input_);
  });

  if (!inline_error_.empty()) {
    D2D1_RECT_F er{px, card.top + 264, pr, card.top + 292};
    renderer_.fill_round(er, 10.0f, hex(0xD64541, 0.14f));
    renderer_.draw_text(inline_error_, er, t.danger, 12.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Center);
  }

  renderer_.draw_line(px, card.bottom - 44, pr, card.bottom - 44, t.line, 1.0f);
  renderer_.draw_text(piik::t("setup.serverVersion", {{"version", server_version_.empty() ? "—" : server_version_}}), D2D1::RectF(px, card.bottom - 38, pr - 180, card.bottom - 10), t.muted, 11.0f);
  renderer_.draw_text(piik::t("setup.desktopVersion", {{"version", PIIK_APP_VERSION}}), D2D1::RectF(pr - 180, card.bottom - 38, pr, card.bottom - 10), t.muted, 11.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Right);
}

void AppUI::draw_auth() {
  const Theme& t = theme();
  draw_header();
  float W = renderer_.width(), H = renderer_.height();
  float cw = std::min(480.0f, W - 40.0f);
  float cx = W * 0.5f;
  float top = std::max(60.0f, H * 0.5f - 280.0f);

  renderer_.draw_brand_mark(cx, top + 28, 56, t.ink, brand_anim_sec_, t.dark);
  {
    float title_w = renderer_.measure_text_width("Piik-RTC", 32.0f, DWRITE_FONT_WEIGHT_BOLD);
    float dot_w = renderer_.measure_text_width(".", 32.0f, DWRITE_FONT_WEIGHT_BOLD);
    float tx = cx - (title_w + dot_w) * 0.5f;
    renderer_.draw_text("Piik-RTC", D2D1::RectF(tx, top + 64, tx + title_w + 8.0f, top + 106), t.ink, 32.0f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Left);
    renderer_.draw_text(".", D2D1::RectF(tx + title_w, top + 64, tx + title_w + dot_w + 8.0f, top + 106), t.dot_accent, 32.0f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Left);
  }

  D2D1_RECT_F card{cx - cw * 0.5f, top + 122, cx + cw * 0.5f, top + 528};
  renderer_.draw_panel(card, 26.0f, t);
  float px = card.left + 26.0f, pr = card.right - 26.0f;
  renderer_.draw_text(piik::t("auth.title"), D2D1::RectF(px, card.top + 22, pr, card.top + 48), t.ink, 18.0f, DWRITE_FONT_WEIGHT_BOLD);
  renderer_.draw_text(piik::t("auth.requiresAuth", {{"origin", http_.origin()}}), D2D1::RectF(px, card.top + 48, pr, card.top + 70), t.muted, 12.5f);

  renderer_.draw_text(piik::t("auth.username"), D2D1::RectF(px, card.top + 88, pr, card.top + 108), t.muted, 12.0f, DWRITE_FONT_WEIGHT_BOLD);
  draw_input("auth_user", D2D1::RectF(px, card.top + 112, pr, card.top + 158), auth_user_, piik::t("auth.username"), Icon::User);

  renderer_.draw_text(piik::t("auth.password"), D2D1::RectF(px, card.top + 174, pr, card.top + 194), t.muted, 12.0f, DWRITE_FONT_WEIGHT_BOLD);
  draw_input("auth_pass", D2D1::RectF(px, card.top + 198, pr, card.top + 244), auth_pass_, piik::t("auth.password"), Icon::Lock, true);

  draw_switch(D2D1::RectF(px, card.top + 258, pr, card.top + 288), piik::t("auth.rememberPassword"), Icon::Lock, auth_remember_, [this] {
    auth_remember_ = !auth_remember_;
    mark_dirty();
  });

  float bw = (pr - px - 12.0f) * 0.5f;
  draw_button(D2D1::RectF(px, card.top + 306, px + bw, card.top + 354), piik::t("common.cancel"), Icon::None, false, false, false, busy_.load(), [this] {
    view_ = View::Setup;
    focused_input_ = "server";
    inline_error_.clear();
    mark_dirty();
  });
  draw_button(D2D1::RectF(px + bw + 12.0f, card.top + 306, pr, card.top + 354), busy_.load() ? piik::t("auth.signingIn") : piik::t("auth.signIn"), Icon::ArrowRight, true, false, false, busy_.load(), [this] {
    submit_auth();
  });

  if (!inline_error_.empty()) {
    D2D1_RECT_F er{px, card.top + 366, pr, card.top + 394};
    renderer_.fill_round(er, 10.0f, hex(0xD64541, 0.14f));
    renderer_.draw_text(inline_error_, er, t.danger, 12.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Center);
  }
}

void AppUI::draw_welcome() {
  const Theme& t = theme();
  draw_header();
  float W = renderer_.width(), H = renderer_.height();
  float cx = W * 0.5f;
  bool has_err = !inline_error_.empty();
  float top = std::max(76.0f, H * 0.5f - 200.0f);

  // Exact .lr-client-launch-brand inline horizontal lockup (src/app.tsx)
  std::string sub_txt = piik::t("room.screenShareTitle");
  std::string tag_txt = piik::t("welcome.tagline");
  float title_w = renderer_.measure_text_width("Piik-RTC", 36.0f, DWRITE_FONT_WEIGHT_BOLD);
  float dot_w = renderer_.measure_text_width(".", 36.0f, DWRITE_FONT_WEIGHT_BOLD);
  float sub_w = renderer_.measure_text_width(sub_txt, 15.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
  float brand_sz = 64.0f;
  float lockup_w = brand_sz + 14.0f + title_w + dot_w + 6.0f + sub_w;
  float bx = cx - lockup_w * 0.5f;
  renderer_.draw_brand_mark(bx + brand_sz * 0.5f, top + 28.0f, brand_sz, t.ink, brand_anim_sec_, t.dark);
  float tx = bx + brand_sz + 14.0f;
  renderer_.draw_text("Piik-RTC", D2D1::RectF(tx, top + 4.0f, tx + title_w + 8.0f, top + 52.0f), t.ink, 36.0f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Left);
  renderer_.draw_text(".", D2D1::RectF(tx + title_w, top + 4.0f, tx + title_w + dot_w + 8.0f, top + 52.0f), t.dot_accent, 36.0f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Left);
  renderer_.draw_text(sub_txt, D2D1::RectF(tx + title_w + dot_w + 6.0f, top + 19.0f, bx + lockup_w + 14.0f, top + 52.0f), t.muted, 15.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Left);

  float sp_w = renderer_.measure_text_width("✦", 14.0f);
  float wt_w = renderer_.measure_text_width(tag_txt, 14.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
  float wx = cx - (sp_w + 6.0f + wt_w) * 0.5f;
  renderer_.draw_text("✦", D2D1::RectF(wx, top + 68.0f, wx + sp_w + 6.0f, top + 94.0f), hex(0xD7982B), 14.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Left);
  renderer_.draw_text(tag_txt, D2D1::RectF(wx + sp_w + 6.0f, top + 68.0f, wx + sp_w + 6.0f + wt_w + 10.0f, top + 94.0f), t.ink, 14.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Left);

  float err_extra = has_err ? 22.0f : 0.0f;
  D2D1_RECT_F card{cx - 230.0f, top + 112.0f, cx + 230.0f, top + 362.0f + err_extra};
  renderer_.draw_panel(card, 24.0f, t);
  renderer_.draw_icon(Icon::Couch, cx, card.top + 42.0f, 30.0f, t.ink);
  renderer_.draw_text(piik::t("welcome.subtitle"), D2D1::RectF(card.left + 20.0f, card.top + 66.0f, card.right - 20.0f, card.top + 96.0f), t.ink, 20.0f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Center);
  draw_input("username", D2D1::RectF(card.left + 28.0f, card.top + 112.0f, card.right - 28.0f, card.top + 160.0f), name_input_, piik::t("welcome.heading"), Icon::Users, false, false, 24);
  if (has_err) {
    renderer_.draw_text(inline_error_, D2D1::RectF(card.left + 28.0f, card.top + 165.0f, card.right - 28.0f, card.top + 185.0f), t.danger, 12.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Center);
  }
  bool submit_disabled = busy_.load() || util::trim(name_input_).empty();
  draw_button(D2D1::RectF(card.left + 28.0f, card.top + 178.0f + err_extra, card.right - 28.0f, card.top + 224.0f + err_extra), piik::t("welcome.enterLobby"), Icon::ArrowRight, true, false, false, submit_disabled, [this] {
    confirm_name();
  });
  renderer_.draw_text(piik::t("welcome.footer"), D2D1::RectF(cx - 320.0f, card.bottom + 20.0f, cx + 320.0f, card.bottom + 44.0f), t.muted, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Center);
}

void AppUI::draw_lobby() {
  const Theme& t = theme();
  draw_header();
  float W = renderer_.width(), H = renderer_.height();
  float cw = std::min(1040.0f, W - 48.0f);
  float left = (W - cw) * 0.5f;
  float right = left + cw;
  float y = 84.0f;

  renderer_.draw_text(piik::t("lobby.heading"), D2D1::RectF(left, y, right - 180, y + 38), t.ink, 30.0f, DWRITE_FONT_WEIGHT_BOLD);
  renderer_.draw_text(piik::t("lobby.subtitle"), D2D1::RectF(left, y + 40, right - 180, y + 62), t.muted, 13.0f);
  draw_button(D2D1::RectF(right - 146, y + 10, right, y + 54), piik::t("lobby.createRoom"), Icon::Plus, true, false, false, !any_provider_configured_, [this] {
    edit_name_.clear();
    edit_desc_.clear();
    edit_provider_ = "volc";
    for (int i = 0; i < 4; ++i) {
      if (providers_configured_[i] && !status_.providers[i].is_low_balance()) { edit_provider_ = kProviderOrder[i]; break; }
    }
    refresh_service_status();
    modal_ = Modal::CreateRoom;
    focused_input_ = "room_name";
    mark_dirty();
  });
  y += 88.0f;
  if (!any_provider_configured_) {
    D2D1_RECT_F cfg_b{left, y, right, y + 36.0f};
    renderer_.fill_round(cfg_b, 18.0f, mix(t.paper, t.danger, 0.90f));
    renderer_.stroke_round(cfg_b, 18.0f, t.danger, 1.5f);
    renderer_.draw_icon(Icon::Alert, cfg_b.left + 20.0f, (cfg_b.top + cfg_b.bottom) * 0.5f, 16.0f, t.danger);
    renderer_.draw_text(piik::t("provider.noneConfiguredSetup"), D2D1::RectF(cfg_b.left + 36.0f, cfg_b.top, cfg_b.right - 16.0f, cfg_b.bottom), t.ink, 12.5f, DWRITE_FONT_WEIGHT_MEDIUM);
    y += 46.0f;
  }

  D2D1_RECT_F row_panel{left, y, right, y + 76.0f};
  renderer_.fill_round(row_panel, 24.0f, t.paper);
  renderer_.stroke_round(row_panel, 24.0f, t.control_edge, 1.0f);
  draw_input("search", D2D1::RectF(left + 18, y + 14, left + 338, y + 62), search_query_, piik::t("lobby.searchPlaceholder"), Icon::Eye);
  std::string cnt_str = rooms_.size() == 1 ? piik::t("lobby.openCountOne") : piik::t("lobby.openCountMany", {{"count", std::to_string(rooms_.size())}});
  renderer_.draw_text(cnt_str, D2D1::RectF(left + 354, y, left + 500, y + 76), t.muted, 12.5f);
  draw_button(D2D1::RectF(right - 294, y + 16, right - 196, y + 60), piik::t("common.refresh"), Icon::Refresh, false, false, false, false, [this] { refresh_rooms(); }, true);
  draw_button(D2D1::RectF(right - 184, y + 16, right - 18, y + 60), piik::t("lobby.joinByLink"), Icon::Link, false, false, false, false, [this] {
    invite_input_.clear();
    modal_ = Modal::JoinInvite;
    focused_input_ = "invite";
    mark_dirty();
  }, true);
  y += 96.0f;

  std::string q = util::to_lower(search_query_);
  std::vector<const Room*> filtered;
  for (const auto& rm : rooms_) {
    std::string hay = util::to_lower(rm.name + " " + rm.description);
    if (q.empty() || hay.find(q) != std::string::npos) filtered.push_back(&rm);
  }

  float row_h = 98.0f;
  float max_list_h = std::max(180.0f, H - y - 56.0f);
  float natural_h = filtered.empty() ? 240.0f : (static_cast<float>(filtered.size()) * row_h + 12.0f);
  float list_h = std::min(max_list_h, natural_h);
  max_lobby_scroll_ = filtered.empty() ? 0.0f : std::max(0.0f, natural_h - list_h);
  lobby_scroll_ = std::clamp(lobby_scroll_, 0.0f, max_lobby_scroll_);
  D2D1_RECT_F list_rect{left, y, right, y + list_h};
  renderer_.fill_round(list_rect, 24.0f, t.paper);
  renderer_.set_clip(D2D1::RectF(list_rect.left + 2, list_rect.top + 2, list_rect.right - 2, list_rect.bottom - 2));

  if (filtered.empty()) {
    float cy = (list_rect.top + list_rect.bottom) * 0.5f;
    renderer_.draw_brand_mark(W * 0.5f, cy - 34, 58, t.muted);
    renderer_.draw_text(q.empty() ? piik::t("lobby.emptyTitle") : piik::t("lobby.noMatchTitle"), D2D1::RectF(left, cy + 14, right, cy + 42), t.ink, 19.0f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Center);
    renderer_.draw_text(q.empty() ? piik::t("lobby.emptyDesc") : piik::t("lobby.noMatchDesc"), D2D1::RectF(left, cy + 46, right, cy + 70), t.muted, 13.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Center);
  } else {
    float ry = list_rect.top + 6.0f - lobby_scroll_;
    for (size_t i = 0; i < filtered.size(); ++i) {
      const Room& rm = *filtered[i];
      D2D1_RECT_F row{left + 6, ry, right - 6, ry + row_h};
      if (row.bottom >= list_rect.top && row.top <= list_rect.bottom) {
        if (i > 0) renderer_.draw_line(left + 16, row.top, right - 16, row.top, t.wall2, 1.5f);
        D2D1_RECT_F hit_row{row.left, std::max(row.top, list_rect.top + 2.0f), row.right - (max_lobby_scroll_ > 0.5f ? 12.0f : 0.0f), std::min(row.bottom, list_rect.bottom - 2.0f)};
        bool hover = modal_ == Modal::None && pt_in_rect(mouse_x_, mouse_y_, hit_row);
        float rh = tween(anim_key("rmh", static_cast<int64_t>(i), 0, rm.id), hover ? 1.0f : 0.0f, 18.0f);
        if (rh > 0.01f) {
          renderer_.fill_round(D2D1::RectF(row.left + 4, row.top + 4, row.right - (max_lobby_scroll_ > 0.5f ? 14.0f : 4.0f), row.bottom - 4), 16.0f, D2D1::ColorF(t.control_hover.r, t.control_hover.g, t.control_hover.b, rh));
        }
        renderer_.fill_round(D2D1::RectF(row.left + 16, row.top + 22, row.left + 70, row.top + 76), 16.0f, t.wall2);
        renderer_.draw_icon(Icon::RoomTv, row.left + 43, row.top + 49, 28, t.ink);
        renderer_.draw_text(rm.name, D2D1::RectF(row.left + 88, row.top + 24, row.right - 220, row.top + 52), t.ink, 16.0f, DWRITE_FONT_WEIGHT_BOLD);
        std::string desc = provider_label(rm.provider) + " · " + (rm.description.empty() ? piik::t("lobby.demoRoomDescWelcome") : rm.description);
        renderer_.draw_text(desc, D2D1::RectF(row.left + 88, row.top + 50, row.right - 220, row.top + 74), t.muted, 12.0f);
        long long mins = std::max(1LL, (rm.closes_at - util::now_ms() + 59999) / 60000);
        std::string presence = !rm.joinable ? piik::t("lobby.requiresVersion", {{"version", rm.min_version}})
                               : rm.online_count > 0 ? piik::t("lobby.onlineCount", {{"count", std::to_string(rm.online_count)}})
                                                     : piik::t("lobby.emptyClosesIn", {{"minutes", std::to_string(mins)}});
        renderer_.draw_text(presence, D2D1::RectF(row.right - 220, row.top, row.right - 76, row.bottom), t.muted, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Right);
        renderer_.draw_icon(Icon::ArrowRight, row.right - 56, row.top + 49, 17, t.ink);
        if (hit_row.bottom > hit_row.top) {
          if (rm.is_owner) {
            D2D1_RECT_F del_r{row.right - 38, std::max(row.top + 33, list_rect.top + 2.0f), row.right - 10, std::min(row.top + 65, list_rect.bottom - 2.0f)};
            if (del_r.bottom > del_r.top + 10.0f) {
              draw_icon_btn(del_r, Icon::Close, false, false, [this, rm] { removing_room_ = rm; modal_ = Modal::RemoveRoom; mark_dirty(); });
              add_tooltip(del_r, piik::t("lobby.closeRoomTooltip", {{"name", rm.name}}));
            }
            add_hit(D2D1::RectF(hit_row.left, hit_row.top, del_r.left - 4, hit_row.bottom), [this, rm] { join_room(rm); });
          } else {
            add_hit(hit_row, [this, rm] { join_room(rm); });
          }
          if (!rm.joinable && !rm.min_version.empty()) {
            add_tooltip(hit_row, piik::t("lobby.createdVersionRequire", {{"version", rm.min_version}}));
          }
        }
      }
      ry += row_h;
    }
    if (max_lobby_scroll_ > 0.5f) {
      float track_top = list_rect.top + 18.0f;
      float track_bot = list_rect.bottom - 18.0f;
      float track_h = std::max(24.0f, track_bot - track_top);
      float thumb_h = std::max(28.0f, track_h * (list_h / natural_h));
      float thumb_y = track_top + (track_h - thumb_h) * (lobby_scroll_ / max_lobby_scroll_);
      renderer_.fill_round(D2D1::RectF(list_rect.right - 9.0f, thumb_y, list_rect.right - 5.0f, thumb_y + thumb_h), 2.0f, D2D1::ColorF(t.muted.r, t.muted.g, t.muted.b, 0.45f));
    }
  }
  renderer_.pop_clip();
  renderer_.stroke_round(list_rect, 24.0f, t.ink, 2.3f);

  float foot_cy = std::min(H - 22.0f, list_rect.bottom + 28.0f);
  float foot_cx = (left + right) * 0.5f;
  std::string foot_txt = piik::t("lobby.footer");
  float ftw = renderer_.measure_text_width(foot_txt, 11.5f);
  renderer_.draw_icon(Icon::Clock, foot_cx - ftw * 0.5f - 10.0f, foot_cy, 13.0f, t.muted, 1.6f);
  renderer_.draw_text(foot_txt, D2D1::RectF(foot_cx - ftw * 0.5f + 2.0f, foot_cy - 12.0f, foot_cx + ftw * 0.5f + 20.0f, foot_cy + 12.0f), t.muted, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Left);
}

void AppUI::draw_status_page() {
  const Theme& t = theme();
  draw_header();
  float W = renderer_.width(), H = renderer_.height();
  float cw = std::min(1040.0f, W - 48.0f);
  float left = (W - cw) * 0.5f;
  float right = left + cw;
  float y = 84.0f;

  renderer_.draw_text(piik::t("header.serviceStatus"), D2D1::RectF(left, y, right - 260, y + 38), t.ink, 30.0f, DWRITE_FONT_WEIGHT_BOLD);
  renderer_.draw_text(piik::t("status.subtitle"), D2D1::RectF(left, y + 40, right - 260, y + 62), t.muted, 13.0f);
  std::string ref_lbl = piik::t("common.refresh");
  float ref_w = std::max(98.0f, 44.0f + renderer_.measure_text_width(ref_lbl, 12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD) + 14.0f);
  std::string back_lbl = (status_return_view_ == View::Room) ? piik::t("status.backToRoom") : piik::t("status.backToLobby");
  float back_w = std::max(110.0f, 44.0f + renderer_.measure_text_width(back_lbl, 12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD) + 14.0f);
  draw_button(D2D1::RectF(right - ref_w - 12.0f - back_w, y + 6, right - ref_w - 12.0f, y + 52), back_lbl, Icon::ChevronLeft, false, false, false, false, [this] { view_ = status_return_view_; mark_dirty(); }, true);
  draw_button(D2D1::RectF(right - ref_w, y + 6, right, y + 52), ref_lbl, Icon::Refresh, false, false, false, false, [this] { refresh_service_status(); }, true);
  y += 74.0f;

  std::vector<int> cfg_idx;
  for (int i = 0; i < 4; ++i) {
    if (providers_configured_[i]) cfg_idx.push_back(i);
  }
  if (!any_provider_configured_ && cfg_idx.empty()) {
    max_status_scroll_ = 0.0f;
    status_scroll_ = 0.0f;
    renderer_.draw_text(piik::t("provider.noneConfigured"), D2D1::RectF(left, y + 20.0f, right, y + 50.0f), t.muted, 13.5f);
    return;
  }
  if (!status_.loaded) {
    max_status_scroll_ = 0.0f;
    status_scroll_ = 0.0f;
    renderer_.draw_text(status_.error ? piik::t("status.loadFailed") : piik::t("common.loading"),
                        D2D1::RectF(left, y + 20.0f, right, y + 50.0f), status_.error ? t.danger : t.muted, 13.5f);
    return;
  }

  D2D1_RECT_F view_r{left - 4.0f, y, right + 10.0f, H - 8.0f};
  float gap = 12.0f;
  float card_w = (cw - gap) * 0.5f;
  float card_h = 286.0f;
  int rows_cnt = std::max(1, static_cast<int>((cfg_idx.size() + 1) / 2));
  float total_h = static_cast<float>(rows_cnt) * card_h + static_cast<float>(rows_cnt - 1) * gap + 48.0f;
  float avail_h = std::max(160.0f, view_r.bottom - view_r.top);
  max_status_scroll_ = std::max(0.0f, total_h - avail_h);
  status_scroll_ = std::clamp(status_scroll_, 0.0f, max_status_scroll_);

  renderer_.set_clip(view_r);
  float sy0 = y - status_scroll_;
  for (size_t pos = 0; pos < cfg_idx.size(); ++pos) {
    int i = cfg_idx[pos];
    float cx = left + (pos % 2) * (card_w + gap);
    float cy = sy0 + (pos / 2) * (card_h + gap);
    D2D1_RECT_F card{cx, cy, cx + card_w, cy + card_h};
    if (card.bottom < view_r.top || card.top > view_r.bottom) continue;

    renderer_.fill_round(card, 16.0f, t.wall);
    renderer_.stroke_round(card, 16.0f, t.line, 1.0f);
    const auto& u = status_.providers[i];
    std::string unit_lbl = (u.unit == "分钟" && is_english()) ? "min" : u.unit;
    float px = card.left + 16.0f, pr = card.right - 16.0f;
    float iy = card.top + 10.0f;

    std::string pname = provider_label(kProviderOrder[i]);
    renderer_.draw_text(pname, D2D1::RectF(px, iy, pr - 80, iy + 22), t.ink, 14.0f, DWRITE_FONT_WEIGHT_BOLD);
    if (provider_recommended(kProviderOrder[i])) {
      std::string rec_lbl = piik::t("common.recommended");
      float nw = renderer_.measure_text_width(pname, 14.0f, DWRITE_FONT_WEIGHT_BOLD);
      float bw_rec = std::max(38.0f, renderer_.measure_text_width(rec_lbl, 10.5f, DWRITE_FONT_WEIGHT_BOLD) + 14.0f);
      D2D1_RECT_F badge{px + nw + 8.0f, iy + 2.0f, px + nw + 8.0f + bw_rec, iy + 20.0f};
      renderer_.fill_round(badge, 9.0f, D2D1::ColorF(t.live.r, t.live.g, t.live.b, 0.16f));
      renderer_.draw_text(rec_lbl, badge, t.live, 10.5f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Center);
    }
    iy += 26.0f;

    auto kv = [&](float row_y, const std::string& k, const std::string& v, bool danger_v = false) {
      renderer_.draw_text(k, D2D1::RectF(px, row_y, px + 180, row_y + 17), t.muted, 11.8f);
      renderer_.draw_text(v, D2D1::RectF(px + 130, row_y, pr, row_y + 17), danger_v ? t.danger : t.ink, 11.8f, DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Right, true, true, true);
    };

    bool usage_est = (u.supplier_kind == "usage_estimate");
    bool console_q = (u.supplier_kind == "console_quota");
    std::string s_title = usage_est ? piik::t("status.providerUsageSummary") : (console_q ? piik::t("status.consoleFreeQuota") : piik::t("status.providerQuota"));
    renderer_.draw_text(s_title, D2D1::RectF(px, iy, pr, iy + 17), t.muted, 11.8f, DWRITE_FONT_WEIGHT_BOLD);
    iy += 18.0f;
    bool s_avail = u.has_supplier && (u.supplier_status == "ok" || (usage_est && u.supplier_status == "partial")) && u.supplier_has_remaining && u.supplier_has_total && u.supplier_total > 0.0;
    draw_progress_raw(D2D1::RectF(px, iy, pr, iy + 8), s_avail, u.supplier_remaining, u.supplier_total, u.supplier_remaining <= 500.0);
    iy += 12.0f;
    if (u.has_supplier && (u.supplier_status == "ok" || (usage_est && u.supplier_status == "partial"))) {
      if (u.supplier_has_remaining) {
        kv(iy, usage_est ? piik::t("common.estRemainingLabel") : piik::t("common.remaining"), util::format_amount(u.supplier_remaining, true) + " " + unit_lbl);
        iy += 17.0f;
        kv(iy, (usage_est || console_q) ? piik::t("common.estMonthlyQuota") : piik::t("common.totalQuota"), util::format_amount(u.supplier_total, u.supplier_has_total) + " " + unit_lbl);
        iy += 17.0f;
      }
      if (u.supplier_has_used) {
        kv(iy, usage_est ? piik::t("common.reportedUsed") : (console_q ? piik::t("common.estUsed") : piik::t("common.used")), util::format_amount(u.supplier_used, true) + " " + unit_lbl);
        iy += 17.0f;
      }
    } else {
      UsageInfo su;
      su.status = u.has_supplier ? u.supplier_status : "unavailable";
      renderer_.draw_text(usage_message(su), D2D1::RectF(px, iy, pr, iy + 20), t.muted, 11.8f);
      iy += 22.0f;
    }

    iy = card.top + 124.0f;
    renderer_.draw_line(px, iy, pr, iy, t.line, 1.0f);
    iy += 8.0f;

    renderer_.draw_text(piik::t("status.localEstimateGuardrail"), D2D1::RectF(px, iy, pr, iy + 17), t.muted, 11.8f, DWRITE_FONT_WEIGHT_BOLD);
    iy += 18.0f;
    draw_progress(D2D1::RectF(px, iy, pr, iy + 8), u);
    iy += 12.0f;
    kv(iy, piik::t("common.estAvailable"), u.has_remaining ? (util::format_amount(u.remaining, true) + " " + unit_lbl) : "—", u.is_low_balance());
    iy += 17.0f;
    kv(iy, piik::t("common.localUsedMonth"), util::format_amount(u.local_used, true) + " " + unit_lbl);
    iy += 18.0f;
    renderer_.draw_text(u.basis.empty() ? piik::t("common.waitingData") : u.basis, D2D1::RectF(px, iy, pr, iy + 17), t.muted, 11.2f);
    iy += 16.0f;
    if (u.is_low_balance()) {
      renderer_.draw_text(piik::t("status.lowBalanceLimitShort"), D2D1::RectF(px, iy, pr, iy + 17), t.danger, 11.2f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    }

    renderer_.draw_line(px, card.bottom - 44.0f, pr, card.bottom - 44.0f, t.line, 1.0f);
    std::string note;
    if (usage_est) {
      note = piik::t("status.supplierUsage");
      if (!u.from.empty() && !u.to.empty()) note += piik::t("status.supplierRange", {{"from", u.from}, {"to", u.to}});
      if (u.delay_hours >= 0) note += piik::t("status.supplierDelay", {{"hours", std::to_string(u.delay_hours)}});
      note += piik::t("status.estimateMonthShort");
    } else if (console_q) {
      note = piik::t("status.zegoConsoleNoteShort");
    } else {
      note = piik::t("status.supplierUnavailable");
    }
    renderer_.draw_text(note, D2D1::RectF(px, card.bottom - 41.0f, pr, card.bottom - 6.0f), t.muted, 10.6f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Left, false);
  }

  float note_y = sy0 + static_cast<float>(rows_cnt) * card_h + static_cast<float>(rows_cnt - 1) * gap + 4.0f;
  std::string foot_note = piik::t("status.footerExplainerShort");
  if (status_.cache_seconds > 0) foot_note += piik::t("status.cacheSeconds", {{"seconds", std::to_string(status_.cache_seconds)}});
  renderer_.draw_text(foot_note,
                      D2D1::RectF(left + 12.0f, note_y, right - 12.0f, note_y + 38.0f), t.muted, 11.2f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Center, false);

  if (max_status_scroll_ > 0.5f) {
    float track_h = view_r.bottom - view_r.top - 16.0f;
    float thumb_h = std::max(28.0f, track_h * (avail_h / total_h));
    float thumb_y = view_r.top + 8.0f + (track_h - thumb_h) * (status_scroll_ / max_status_scroll_);
    renderer_.fill_round(D2D1::RectF(view_r.right - 6.0f, thumb_y, view_r.right - 2.0f, thumb_y + thumb_h), 2.0f, D2D1::ColorF(t.muted.r, t.muted.g, t.muted.b, 0.45f));
  }
  renderer_.pop_clip();
}

void AppUI::draw_room() {
  const Theme& t = theme();
  float W = renderer_.width(), H = renderer_.height();

  // Fullscreen mode: exact match to Web .lr-tv-screen:fullscreen — 100% viewport canvas, no bezel/header/dock
  if (fullscreen_) {
    D2D1_RECT_F screen{0.0f, 0.0f, W, H};
    renderer_.fill_rect(screen, t.stage);
    if (renderer_.has_video()) {
      renderer_.draw_video(screen, config_.prefs.fit, 0.0f);
    } else {
      float sx = W * 0.5f, sy = H * 0.5f;
      bool loading_stream = rtc_connecting_ || !subscribed_video_stream_.empty();
      renderer_.draw_icon(loading_stream ? Icon::Loader : Icon::Tv, sx, sy - 16, 48, hex(0x91A6C4), 2.0f, anim_time_ * 4.0f);
      std::string target_name;
      for (const auto& p : participants_) if (p.uid == selected_uid_) { target_name = p.name; break; }
      std::string msg = loading_stream ? piik::t("room.connectingMedia")
                                       : (!target_name.empty() ? piik::t("room.memberNotSharing", {{"name", target_name}}) : piik::t("room.waitingAnyone"));
      renderer_.draw_text(msg, D2D1::RectF(20, sy + 20, W - 20, sy + 48), hex(0xC7D4E6), 15.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Center);
    }
    D2D1_RECT_F pb{0.0f, H - 56.0f, W, H};
    renderer_.fill_vertical_gradient(pb, hex(0x101722, 0.0f), hex(0x101722, 0.78f), 0.0f);
    std::string watch_lbl = piik::t("room.pickMemberToSwitch");
    if (renderer_.has_video()) {
      std::string target_name = piik::t("room.sharedScreen");
      for (const auto& p : participants_) if (p.uid == selected_uid_) { target_name = p.name; break; }
      watch_lbl = piik::t("room.watchingBar", {{"state", paused_ ? piik::t("room.paused") : piik::t("room.watching")}, {"name", target_name}, {"you", selected_uid_ == my_uid_ ? piik::t("common.youSuffix") : ""}});
    }
    renderer_.draw_text(watch_lbl, D2D1::RectF(18, pb.top + 10, pb.right - 435, pb.bottom), hex(0xFFFFFF, 0.92f), 12.0f);
    float bx = pb.right - 14.0f;
    float pby = pb.bottom - 42.0f;
    auto pbtn = [&](Icon icon, bool active, bool disabled, std::function<void()> fn) {
      D2D1_RECT_F br{bx - 32, pby, bx, pby + 32};
      draw_icon_btn(br, icon, active, disabled, std::move(fn), true);
      bx -= 36.0f;
    };
    pbtn(Icon::Contract, true, false, [this] { on_fullscreen_toggle(); });
    D2D1_RECT_F fit_group{bx - 102, pby, bx + 2, pby + 32};
    renderer_.fill_round(fit_group, 10.0f, hex(0xFFFFFF, 0.10f));
    draw_icon_btn(D2D1::RectF(bx - 30, pby + 2, bx, pby + 30), Icon::FitFill, config_.prefs.fit == "fill", false, [this] { config_.prefs.fit = "fill"; config_.save(); mark_dirty(); }, true);
    draw_icon_btn(D2D1::RectF(bx - 64, pby + 2, bx - 34, pby + 30), Icon::FitCover, config_.prefs.fit == "cover", false, [this] { config_.prefs.fit = "cover"; config_.save(); mark_dirty(); }, true);
    draw_icon_btn(D2D1::RectF(bx - 98, pby + 2, bx - 68, pby + 30), Icon::FitContain, config_.prefs.fit == "contain", false, [this] { config_.prefs.fit = "contain"; config_.save(); mark_dirty(); }, true);
    bx -= 110.0f;
    pbtn(Icon::Pip, false, true, [] {});
    pbtn(Icon::Sliders, false, false, [this] { draft_prefs_ = config_.prefs; modal_ = Modal::Settings; mark_dirty(); });
    pbtn(Icon::SwitchSource, false, false, [this] { modal_ = Modal::Members; mark_dirty(); });
    renderer_.draw_line(bx + 2, pby + 7, bx + 2, pby + 25, hex(0xFFFFFF, 0.24f), 1.0f);
    bx -= 8.0f;
    draw_slider(D2D1::RectF(bx - 68, pby + 6, bx, pby + 26), config_.prefs.volume, 0, 100, [this](int v) {
      config_.prefs.volume = v;
      if (auto* rtc = active_rtc()) rtc->set_playback_volume((subscribed_audio_stream_.empty() || paused_.load(std::memory_order_acquire) || config_.prefs.muted) ? 0 : v);
      config_.save();
      mark_dirty();
    }, true);
    bx -= 76.0f;
    pbtn(config_.prefs.muted ? Icon::SpeakerOff : Icon::Speaker, config_.prefs.muted, false, [this] {
      config_.prefs.muted = !config_.prefs.muted;
      sync_remote_subscription();
      config_.save();
      mark_dirty();
    });
    pbtn(paused_.load(std::memory_order_acquire) ? Icon::Play : Icon::Pause, paused_.load(std::memory_order_acquire), !renderer_.has_video(), [this] {
      bool next = !paused_.load(std::memory_order_acquire);
      paused_.store(next, std::memory_order_release);
      sync_remote_subscription();
      if (!next && !subscribed_video_stream_.empty()) {
        if (auto* rtc = active_rtc()) rtc->request_key_frame(subscribed_video_stream_);
      }
      mark_dirty();
    });
    return;
  }

  draw_header();

  // Compute BOTH Normal and Wide target rectangles so switching animates smoothly over 240ms
  // and BOTH modes strictly adapt to any window size without clipping the bottom dock or couch!
  bool compact_h = (H < 700.0f);
  bool tiny_h = (H < 640.0f);
  float couch_h = tiny_h ? 80.0f : (compact_h ? 86.0f : 96.0f);
  float deck_h = tiny_h ? 46.0f : 50.0f;
  float dock_h = tiny_h ? 48.0f : 52.0f;

  // Normal mode target geometry
  float norm_max_w = std::min(960.0f, W - 40.0f);
  float norm_heading_top = tiny_h ? 54.0f : 60.0f;
  float norm_tv_top = tiny_h ? 96.0f : 104.0f;
  // Exact vertical budget below tv_h: 36(bezel) + gap + dock_h + gap + caption + gap + couch_h + gap + footer + gap + deck_h + margin
  float norm_below = 36.0f + (tiny_h ? 6.0f : 10.0f) + dock_h + 6.0f + 16.0f + 4.0f + couch_h + 6.0f + 24.0f + (tiny_h ? 6.0f : 10.0f) + deck_h + 8.0f;
  float norm_avail_h = std::max(140.0f, H - norm_tv_top - norm_below);
  float norm_tv_w = std::min(norm_max_w - 24.0f, norm_avail_h * 16.0f / 9.0f);
  float norm_tv_h = norm_tv_w * 9.0f / 16.0f;

  // Wide/Theater mode target geometry (TV + full 52px dock ALWAYS fit inside [62, H - 14]!)
  float wide_max_w = std::min(1600.0f, W - 36.0f);
  float wide_area_top = 62.0f;
  float wide_below = 36.0f + 12.0f + dock_h + 14.0f;  // 114px
  float wide_avail_h = std::max(160.0f, H - wide_area_top - wide_below);
  float wide_tv_w = std::min(wide_max_w - 24.0f, wide_avail_h * 16.0f / 9.0f);
  float wide_tv_h = wide_tv_w * 9.0f / 16.0f;
  float wide_group_h = wide_tv_h + 36.0f + 12.0f + dock_h;
  float wide_tv_top = wide_area_top + std::max(0.0f, (H - wide_area_top - 14.0f - wide_group_h) * 0.5f);

  float wt = std::clamp(wide_t_, 0.0f, 1.0f);
  float tv_top = norm_tv_top + (wide_tv_top - norm_tv_top) * wt;
  float tv_w = norm_tv_w + (wide_tv_w - norm_tv_w) * wt;
  float tv_h = norm_tv_h + (wide_tv_h - norm_tv_h) * wt;
  float tv_x = (W - tv_w) * 0.5f;
  D2D1_RECT_F tv_frame{tv_x - 12, tv_top, tv_x + tv_w + 12, tv_top + tv_h + 36};
  D2D1_RECT_F screen{tv_x, tv_top + 12, tv_x + tv_w, tv_top + 12 + tv_h};
  float left = tv_frame.left;
  float right = tv_frame.right;

  // Heading fades cleanly out during Wide transition
  float chrome_a = 1.0f - wt;
  if (chrome_a > 0.02f) {
    D2D1_COLOR_F h_ink{t.ink.r, t.ink.g, t.ink.b, t.ink.a * chrome_a};
    D2D1_COLOR_F h_mut{t.muted.r, t.muted.g, t.muted.b, t.muted.a * chrome_a};
    float hy = norm_heading_top - wt * 10.0f;
    renderer_.draw_text(current_room_.name, D2D1::RectF(left, hy, right - 150, hy + 24), h_ink, 16.0f, DWRITE_FONT_WEIGHT_BOLD);
    renderer_.draw_text(current_room_.description.empty() ? piik::t("room.defaultDescription") : current_room_.description,
                        D2D1::RectF(left, hy + 22, right - 180, hy + 40), h_mut, 11.5f);
    int sharing_count = 0;
    for (const auto& p : participants_) if (p.sharing) sharing_count++;
    std::string room_stat = piik::t("room.statsLine", {{"online", std::to_string(participants_.size())}, {"sharing", std::to_string(sharing_count)}});
    renderer_.draw_text(room_stat,
                        D2D1::RectF(right - 220, hy + 10, right, hy + 34), h_mut, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Right);
  }
  renderer_.draw_tv_bezel(tv_frame, screen, t, rtc_connected_, rtc_connecting_, anim_time_);

  if (renderer_.has_video()) {
    // Exact .lr-tv-screen.is-on CRT unfold animation (0 -> 1 over 360ms)
    D2D1_RECT_F vrect = screen;
    if (crt_anim_t_ < 0.998f) {
      float p = crt_anim_t_;
      float sy = p < 0.55f ? (0.04f + 0.98f * (p / 0.55f)) : (1.02f - 0.02f * ((p - 0.55f) / 0.45f));
      float cy_s = (screen.top + screen.bottom) * 0.5f;
      float hh = (screen.bottom - screen.top) * 0.5f * std::min(1.0f, sy);
      vrect = D2D1::RectF(screen.left, cy_s - hh, screen.right, cy_s + hh);
    }
    renderer_.draw_video(vrect, config_.prefs.fit, 12.0f);
    if (crt_anim_t_ < 0.55f) {
      float flash = (1.0f - crt_anim_t_ / 0.55f) * 0.35f;
      renderer_.fill_round(vrect, 8.0f, hex(0xFFFFFF, flash));
    }
  } else {
    // Exact StageOverlay.tsx has-comic layout: Comic strip + 40px .lr-tv-big circle + bold 14.5px message
    float sx = (screen.left + screen.right) * 0.5f;
    float sy = (screen.top + screen.bottom) * 0.5f - 14.0f;
    float comic_w = std::min(300.0f, tv_w * 0.58f);
    float comic_h = comic_w * 96.0f / 320.0f;
    bool loading_stream = rtc_connecting_ || !subscribed_video_stream_.empty();
    if (tv_h >= 210.0f) {
      renderer_.draw_stage_comic(sx, sy - 22.0f, comic_w, loading_stream, anim_time_);
    } else {
      comic_h = 0.0f;
    }
    std::string target_name;
    for (const auto& p : participants_) if (p.uid == selected_uid_) { target_name = p.name; break; }
    std::string msg = loading_stream ? piik::t("room.connectingMedia")
                                     : (!target_name.empty() ? piik::t("room.memberNotSharing", {{"name", target_name}}) : piik::t("room.waitingAnyone"));
    float mtw = renderer_.measure_text_width(msg, 14.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    float row_y = sy - 22.0f + comic_h * 0.5f + 28.0f;
    if (tv_h < 210.0f) row_y = sy + 6.0f;
    float row_w = 40.0f + 10.0f + mtw;
    float rx0 = sx - row_w * 0.5f;
    renderer_.draw_circle(rx0 + 20.0f, row_y, 20.0f, hex(0xFFFFFF, 0.07f));
    renderer_.stroke_circle(rx0 + 20.0f, row_y, 20.0f, hex(0xDFE8F2), 2.5f);
    renderer_.draw_icon(loading_stream ? Icon::Loader : Icon::Tv, rx0 + 20.0f, row_y, 19.0f, hex(0xFFFFFF), 2.0f, anim_time_ * 4.5f);
    renderer_.draw_text(msg, D2D1::RectF(rx0 + 50.0f, row_y - 14.0f, rx0 + 50.0f + mtw + 8.0f, row_y + 14.0f), hex(0xDFE8F2), 14.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Left);
  }

  // Bottom playback overlay bar clipped inside screen recess
  D2D1_RECT_F pb{screen.left, screen.bottom - 52, screen.right, screen.bottom};
  renderer_.set_clip(D2D1::RectF(screen.left, screen.bottom - 52, screen.right, screen.bottom));
  renderer_.fill_vertical_gradient(D2D1::RectF(pb.left, pb.top - 12, pb.right, pb.bottom), hex(0x101722, 0.0f), hex(0x101722, 0.72f), 8.0f);
  renderer_.pop_clip();
  std::string watch_lbl = piik::t("room.pickMemberToSwitch");
  if (renderer_.has_video()) {
    std::string target_name = piik::t("room.sharedScreen");
    for (const auto& p : participants_) if (p.uid == selected_uid_) { target_name = p.name; break; }
    watch_lbl = piik::t("room.watchingBar", {{"state", paused_ ? piik::t("room.paused") : piik::t("room.watching")}, {"name", target_name}, {"you", selected_uid_ == my_uid_ ? piik::t("common.youSuffix") : ""}});
  }
  if (tv_w >= 580.0f) {
    renderer_.draw_text(watch_lbl, D2D1::RectF(pb.left + 16, pb.top + 8, pb.right - 458, pb.bottom), hex(0xFFFFFF, 0.92f), 11.5f);
  }

  bool tight_pb = (tv_w < 480.0f);
  bool hide_vol_slider = (tv_w < 380.0f);
  float btn_sz = tight_pb ? 26.0f : 32.0f;
  float btn_step = tight_pb ? 29.0f : 36.0f;
  float bx = pb.right - (tight_pb ? 6.0f : 12.0f);
  float pby = pb.bottom - (tight_pb ? 34.0f : 40.0f);
  auto pbtn = [&](Icon icon, bool active, bool disabled, const std::string& tip, std::function<void()> fn) {
    D2D1_RECT_F br{bx - btn_sz, pby, bx, pby + btn_sz};
    draw_icon_btn(br, icon, active, disabled, std::move(fn), true);
    add_tooltip(br, tip);
    bx -= btn_step;
  };
  pbtn(Icon::Expand, false, false, piik::t("room.fullscreen"), [this] { on_fullscreen_toggle(); });
  pbtn(config_.prefs.wide ? Icon::TheaterExit : Icon::Theater, config_.prefs.wide, false, config_.prefs.wide ? piik::t("room.exitWideMode") : piik::t("room.wideMode"), [this] {
    config_.prefs.wide = !config_.prefs.wide;
    config_.save();
    mark_dirty();
  });
  // Grouped fit pill capsule (.sw-fit-group)
  float fit_bw = tight_pb ? 24.0f : 30.0f;
  float fit_step = tight_pb ? 26.0f : 34.0f;
  float fit_w = fit_step * 2.0f + fit_bw + 6.0f;
  D2D1_RECT_F fit_group{bx - fit_w + 4.0f, pby, bx + 2.0f, pby + btn_sz};
  renderer_.fill_round(fit_group, 11.0f, hex(0xFFFFFF, 0.09f));
  D2D1_RECT_F r_fill{bx - fit_bw, pby + 2, bx, pby + btn_sz - 2};
  D2D1_RECT_F r_cov{bx - fit_step - fit_bw, pby + 2, bx - fit_step, pby + btn_sz - 2};
  D2D1_RECT_F r_con{bx - fit_step * 2.0f - fit_bw, pby + 2, bx - fit_step * 2.0f, pby + btn_sz - 2};
  draw_icon_btn(r_fill, Icon::FitFill, config_.prefs.fit == "fill", false, [this] { config_.prefs.fit = "fill"; config_.save(); mark_dirty(); }, true);
  add_tooltip(r_fill, piik::t("settings.fitFill"));
  draw_icon_btn(r_cov, Icon::FitCover, config_.prefs.fit == "cover", false, [this] { config_.prefs.fit = "cover"; config_.save(); mark_dirty(); }, true);
  add_tooltip(r_cov, piik::t("settings.fitCoverDesktop"));
  draw_icon_btn(r_con, Icon::FitContain, config_.prefs.fit == "contain", false, [this] { config_.prefs.fit = "contain"; config_.save(); mark_dirty(); }, true);
  add_tooltip(r_con, piik::t("settings.fitContain"));
  bx -= fit_w + 4.0f;
  if (!hide_vol_slider) {
    pbtn(Icon::Pip, false, true, piik::t("room.pipUnavailableNative"), [] {});
  }
  pbtn(Icon::Sliders, false, false, piik::t("settings.playbackSettings"), [this] { draft_prefs_ = config_.prefs; modal_ = Modal::Settings; mark_dirty(); });
  pbtn(Icon::SwitchSource, false, false, piik::t("room.viewingOptions"), [this] { modal_ = Modal::Members; mark_dirty(); });
  // Separator
  renderer_.draw_line(bx + 2, pby + 6, bx + 2, pby + btn_sz - 6, hex(0xFFFFFF, 0.24f), 1.0f);
  bx -= 8.0f;
  if (!hide_vol_slider) {
    float vol_w = tight_pb ? 40.0f : 68.0f;
    draw_slider(D2D1::RectF(bx - vol_w, pby + 6, bx, pby + btn_sz - 6), config_.prefs.volume, 0, 100, [this](int v) {
      config_.prefs.volume = v;
      if (auto* rtc = active_rtc()) rtc->set_playback_volume((subscribed_audio_stream_.empty() || paused_.load(std::memory_order_acquire) || config_.prefs.muted) ? 0 : v);
      config_.save();
      mark_dirty();
    }, true);
    bx -= vol_w + 8.0f;
  }
  pbtn(config_.prefs.muted ? Icon::SpeakerOff : Icon::Speaker, config_.prefs.muted, false, config_.prefs.muted ? piik::t("room.unmute") : piik::t("room.mute"), [this] {
    config_.prefs.muted = !config_.prefs.muted;
    sync_remote_subscription();
    config_.save();
    mark_dirty();
  });
  pbtn(paused_.load(std::memory_order_acquire) ? Icon::Play : Icon::Pause, paused_.load(std::memory_order_acquire), !renderer_.has_video(), paused_.load(std::memory_order_acquire) ? piik::t("room.play") : piik::t("room.pauseLocal"), [this] {
    bool next = !paused_.load(std::memory_order_acquire);
    paused_.store(next, std::memory_order_release);
    sync_remote_subscription();
    if (!next && !subscribed_video_stream_.empty()) {
      if (auto* rtc = active_rtc()) rtc->request_key_frame(subscribed_video_stream_);
    }
    mark_dirty();
  });

  // Control dock capsule (.lr-host-share-controls) — dynamically sized for zh & EN
  float dy = std::min(tv_frame.bottom + (10.0f + 2.0f * wt), H - dock_h - 14.0f);
  std::string sh_lbl = sharing_ ? piik::t("room.stopShare") : piik::t("room.startShare");
  std::string set_lbl = piik::t("room.sharingSettingsShort");
  std::string inv_lbl = piik::t("room.copyInvite");
  std::string ref_lbl = piik::t("common.refresh");
  std::string mem_lbl = piik::t("room.members");
  std::string lv_lbl = piik::t("room.leave");
  auto meas = [&](const std::string& s, float base) {
    return std::max(base, 40.0f + renderer_.measure_text_width(s, 12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD) + 12.0f);
  };
  float w_sh = std::max(112.0f, 36.0f + renderer_.measure_text_width(sh_lbl, 13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD) + 16.0f);
  float w_set = meas(set_lbl, 98.0f);
  float w_inv = meas(inv_lbl, 118.0f);
  float w_ref = meas(ref_lbl, 74.0f);
  float w_mem = meas(mem_lbl, 74.0f);
  float w_lv = meas(lv_lbl, 94.0f);
  float dock_content = 7.0f + w_sh + 14.0f + w_set + 4.0f + w_inv + 4.0f + w_ref + 4.0f + w_mem + 4.0f + w_lv + 8.0f;
  float dock_w = std::min(W - 40.0f, dock_content);
  D2D1_RECT_F dock{(W - dock_w) * 0.5f, dy, (W + dock_w) * 0.5f, dy + dock_h};
  renderer_.fill_round(D2D1::RectF(dock.left, dock.top + 3, dock.right, dock.bottom + 3), 20.0f, hex(0x29374A, t.dark ? 0.25f : 0.08f));
  renderer_.fill_round(dock, 20.0f, t.paper);
  renderer_.stroke_round(dock, 20.0f, t.control_edge, 1.0f);

  float dx = dock.left + 7.0f;
  D2D1_RECT_F share_btn{dx, dock.top + 6, dx + w_sh, dock.bottom - 6};
  {
    bool sh_hover = !rtc_connecting_ && pt_in_rect(mouse_x_, mouse_y_, share_btn);
    bool sh_press = sh_hover && mouse_down_;
    float sht = spring(anim_key("shbh", 0, 0), sh_hover ? 1.0f : 0.0f, 340.0f, 22.0f);
    float spt = tween(anim_key("shbp", 0, 0), sh_press ? 1.0f : 0.0f, 32.0f);
    D2D1_RECT_F sdr{share_btn.left, share_btn.top - 1.5f * sht + 3.0f * spt, share_btn.right, share_btn.bottom - 1.5f * sht + 3.0f * spt};
    if (sharing_) {
      D2D1_COLOR_F sbg = D2D1::ColorF(t.danger.r, t.danger.g, t.danger.b, 0.12f * std::clamp(sht, 0.0f, 1.0f));
      if (sbg.a > 0.005f) renderer_.fill_round(sdr, 12.0f, sbg);
      renderer_.draw_icon(Icon::Stop, sdr.left + 20, (sdr.top + sdr.bottom) * 0.5f, 17, t.danger);
      renderer_.draw_text(sh_lbl, D2D1::RectF(sdr.left + 32, sdr.top, sdr.right - 8, sdr.bottom), t.danger, 13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Center);
    } else {
      D2D1_COLOR_F sbg = mix(mix(t.primary, hex(0x000000), 0.88f), t.primary, std::clamp(sht, 0.0f, 1.0f));
      renderer_.fill_round(sdr, 12.0f, sbg);
      renderer_.draw_icon(Icon::Share, sdr.left + 20, (sdr.top + sdr.bottom) * 0.5f, 17, t.primary_ink);
      renderer_.draw_text(sh_lbl, D2D1::RectF(sdr.left + 32, sdr.top, sdr.right - 8, sdr.bottom), t.primary_ink, 13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Center);
    }
    if (!rtc_connecting_) add_hit(share_btn, [this] { if (sharing_) stop_share(); else open_capture_picker(); });
    add_tooltip(share_btn, sharing_ ? piik::t("room.stopShareTitle") : piik::t("capture.subtitleDesktop"));
  }
  dx += w_sh + 7.0f;
  renderer_.draw_line(dx, dock.top + 10.0f, dx, dock.bottom - 10.0f, t.control_edge, 1.0f);
  dx += 7.0f;

  draw_button(D2D1::RectF(dx, dock.top + 6, dx + w_set, dock.bottom - 6), set_lbl, Icon::Sliders, false, false, true, false, [this] { draft_prefs_ = config_.prefs; modal_ = Modal::Settings; mark_dirty(); }, true, true); dx += w_set + 4.0f;
  draw_button(D2D1::RectF(dx, dock.top + 6, dx + w_inv, dock.bottom - 6), inv_lbl, Icon::Link, false, false, true, false, [this] { copy_invite(); }, true, true); dx += w_inv + 4.0f;
  draw_button(D2D1::RectF(dx, dock.top + 6, dx + w_ref, dock.bottom - 6), ref_lbl, Icon::Refresh, false, false, true, false, [this] { send_presence(); mark_dirty(); }, true, true); dx += w_ref + 4.0f;
  draw_button(D2D1::RectF(dx, dock.top + 6, dx + w_mem, dock.bottom - 6), mem_lbl, Icon::Users, false, false, true, false, [this] { modal_ = Modal::Members; mark_dirty(); }, true, true); dx += w_mem + 4.0f;
  draw_button(D2D1::RectF(dx, dock.top + 6, dock.right - 8, dock.bottom - 6), lv_lbl, Icon::ArrowLeft, false, false, true, false, [this] { leave_room(); }, true, true);

  if (wt > 0.72f) return;

  float ry = dock.bottom + 6.0f + wt * 22.0f;
  renderer_.draw_text(piik::t("room.pickMemberHint"), D2D1::RectF(left, ry, right, ry + 18), D2D1::ColorF(t.muted.r, t.muted.g, t.muted.b, chrome_a), 11.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Center);
  ry += 20.0f;
  int count = std::max(1, static_cast<int>(participants_.size()));
  int shown = std::min(count, 8);
  float couch_w = std::min(norm_max_w - 40.0f, std::max(280.0f, shown * 76.0f + 68.0f));
  float couch_x = (W - couch_w) * 0.5f;
  renderer_.draw_couch_bench(couch_x, ry + 2.0f, couch_w, couch_h, config_.dark_theme);

  float slot_w = (couch_w - 68.0f) / std::max(1, shown);
  float pawn_cy = ry + couch_h * 0.43f;
  for (int i = 0; i < static_cast<int>(participants_.size()) && i < shown; ++i) {
    const auto& p = participants_[i];
    float px = couch_x + 34.0f + (i + 0.5f) * slot_w;
    bool sel = (p.uid == selected_uid_);
    D2D1_RECT_F phit{px - 36.0f, ry + 4.0f, px + 36.0f, ry + couch_h};
    bool phov = modal_ == Modal::None && pt_in_rect(mouse_x_, mouse_y_, phit);
    float target_lift = sel ? -5.0f : (phov ? -3.0f : 0.0f);
    float lift = spring(anim_key("pwnl", static_cast<int64_t>(p.uid), 0), target_lift, 320.0f, 20.0f);
    float sel_a = tween(anim_key("pwns", static_cast<int64_t>(p.uid), 0), sel ? 1.0f : 0.0f, 20.0f);
    D2D1_COLOR_F pcolor = participant_color(std::to_string(p.uid));

    // .lr-pawn-name pill (7px radius, paper fill, ink bold text)
    float nw = std::min(70.0f, renderer_.measure_text_width(p.name, 11.0f, p.is_owner ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_SEMI_BOLD) + 14.0f);
    D2D1_RECT_F np{px - nw * 0.5f, pawn_cy + 21.0f + lift, px + nw * 0.5f, pawn_cy + 40.0f + lift};

    if (sel_a > 0.02f) {
      D2D1_RECT_F sel_box{std::min(px - 26.0f, np.left - 5.0f), pawn_cy - 28.0f + lift, std::max(px + 26.0f, np.right + 5.0f), np.bottom + 4.0f};
      renderer_.stroke_round(sel_box, 13.0f, D2D1::ColorF(t.ink.r, t.ink.g, t.ink.b, sel_a * chrome_a), 2.3f);
    }

    renderer_.draw_pawn(px, pawn_cy, pcolor, p.is_owner, p.uid == my_uid_, lift, p.uid, anim_time_);

    renderer_.fill_round(D2D1::RectF(np.left, np.top + 1.0f, np.right, np.bottom + 1.0f), 7.0f, hex(0x000000, 0.14f));
    renderer_.fill_round(np, 7.0f, t.paper);
    renderer_.draw_text(p.name, np, t.ink, 11.0f, p.is_owner ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Center);
    if (!p.is_owner) {
      renderer_.draw_circle(px + 16.0f, pawn_cy - 17.0f + lift, 4.5f, p.sharing ? t.live : t.idle);
      renderer_.stroke_circle(px + 16.0f, pawn_cy - 17.0f + lift, 4.5f, t.wall, 1.8f);
    }

    if (wt < 0.2f) {
      add_hit(phit, [this, uid = p.uid] { select_participant(uid); });
      std::string ptip = p.name + (p.uid == my_uid_ ? piik::t("common.youSuffix") : "") + (p.is_owner ? piik::t("room.memberStatusHost") : "") + (p.sharing ? piik::t("room.memberStatusSharing") : piik::t("room.memberStatusInRoom"));
      add_tooltip(phit, ptip);
    }
  }

  // Couch footer (.lr-couch-footer): pill count + 房间成员 button
  float fy = ry + couch_h + 6.0f;
  D2D1_RECT_F cnt_pill{W * 0.5f - 66.0f, fy, W * 0.5f - 18.0f, fy + 24.0f};
  renderer_.fill_round(cnt_pill, 12.0f, t.paper);
  renderer_.stroke_round(cnt_pill, 12.0f, t.wall2, 1.0f);
  renderer_.draw_icon(Icon::Users, cnt_pill.left + 13.0f, fy + 12.0f, 13.0f, t.muted);
  renderer_.draw_text(std::to_string(participants_.size()), D2D1::RectF(cnt_pill.left + 22.0f, fy, cnt_pill.right - 6.0f, fy + 24.0f), t.ink, 11.5f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Center, true, true, true);
  draw_button(D2D1::RectF(W * 0.5f - 10.0f, fy, W * 0.5f + 86.0f, fy + 24.0f), piik::t("room.membersTitle"), Icon::Users, false, false, true, false, [this] { modal_ = Modal::Members; mark_dirty(); }, true);

  // Bottom Deck pill bar (.lr-deck > .lr-row) aligned to norm_max_w
  float deck_left = (W - norm_max_w) * 0.5f;
  float deck_top = H - deck_h - 10.0f + wt * 28.0f;
  D2D1_RECT_F deck{deck_left, deck_top, deck_left + norm_max_w, deck_top + deck_h};
  renderer_.fill_round(deck, 24.0f, t.paper);
  renderer_.stroke_round(deck, 24.0f, t.control_edge, 1.0f);
  renderer_.draw_icon(Icon::Tv, deck.left + 28, (deck.top + deck.bottom) * 0.5f, 16, t.muted);
  renderer_.draw_text(util::to_upper(current_room_.id), D2D1::RectF(deck.left + 46, deck.top, deck.left + 162, deck.bottom), t.muted, 12.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Left, true, true, true);
  float nw = 0;
  draw_name_tag(deck.left + 158, deck.top + 5, config_.username, std::to_string(my_uid_), nw);
  char mb_buf[24], cpu_buf[24];
  std::snprintf(mb_buf, sizeof(mb_buf), "%.0f", mem_mb_);
  std::snprintf(cpu_buf, sizeof(cpu_buf), "%.1f", cpu_pct_);
  renderer_.draw_text(piik::t("conn.deckMetrics", {{"ram", mb_buf}, {"cpu", cpu_buf}}), D2D1::RectF(deck.left + 172 + nw, deck.top, deck.right - 350, deck.bottom), t.muted, 11.5f);
  float drx = deck.right - 14.0f;
  std::string inv_det_lbl = piik::t("room.inviteShortLabel");
  float inv_det_w = std::max(94.0f, renderer_.measure_text_width(inv_det_lbl, 12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD) + 32.0f);
  D2D1_RECT_F inv_btn{drx - inv_det_w, deck.top + 5, drx, deck.bottom - 5};
  bool inv_hov = modal_ == Modal::None && pt_in_rect(mouse_x_, mouse_y_, inv_btn);
  if (inv_hov || invite_popover_open_) {
    renderer_.fill_round(inv_btn, 12.0f, t.control_hover);
  }
  renderer_.draw_text((invite_popover_open_ ? "▾ " : "▸ ") + inv_det_lbl, inv_btn, t.ink, 12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Center);
  add_hit(inv_btn, [this] { invite_popover_open_ = !invite_popover_open_; mark_dirty(); });
  drx -= inv_det_w + 10.0f;
  if (current_room_.is_owner) {
    std::string ed_lbl = piik::t("room.editRoomLower");
    float ed_w = std::max(100.0f, 38.0f + renderer_.measure_text_width(ed_lbl, 12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD) + 12.0f);
    draw_button(D2D1::RectF(drx - ed_w, deck.top + 6, drx, deck.bottom - 6), ed_lbl, Icon::Pencil, false, false, false, false, [this] {
      edit_name_ = current_room_.name;
      edit_desc_ = current_room_.description;
      modal_ = Modal::EditRoom;
      focused_input_ = "room_name";
      mark_dirty();
    }, true);
    drx -= ed_w + 10.0f;
  }
  std::string conn_lbl = piik::t("room.connection");
  float conn_w = std::max(106.0f, 38.0f + renderer_.measure_text_width(conn_lbl, 12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD) + 12.0f);
  draw_button(D2D1::RectF(drx - conn_w, deck.top + 6, drx, deck.bottom - 6), conn_lbl, Icon::Gauge, false, false, false, false, [this] { modal_ = Modal::Connection; mark_dirty(); }, true);

  if (invite_popover_open_ && modal_ == Modal::None) {
    std::string url = config_.server_url + "/#room=" + current_room_.id;
    D2D1_RECT_F pop{inv_btn.right - 344.0f, inv_btn.top - 56.0f, inv_btn.right, inv_btn.top - 6.0f};
    renderer_.draw_shadow_round(pop, 14.0f, t.dark ? 0.36f : 0.14f);
    renderer_.fill_round(pop, 14.0f, t.paper);
    renderer_.stroke_round(pop, 14.0f, t.control_edge, 1.0f);
    D2D1_RECT_F url_box{pop.left + 8.0f, pop.top + 8.0f, pop.right - 8.0f, pop.bottom - 8.0f};
    renderer_.fill_round(url_box, 8.0f, t.wall2);
    renderer_.stroke_dashed_round(url_box, 8.0f, t.control_edge, 1.3f);
    renderer_.draw_text(url, D2D1::RectF(url_box.left + 10.0f, url_box.top, url_box.right - 10.0f, url_box.bottom), t.ink, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Left, true, true, true);
    add_hit(pop, [this] { copy_invite(); invite_popover_open_ = false; mark_dirty(); });
    add_tooltip(pop, piik::t("room.clickCopyInvite"));
  }
}

void AppUI::draw_notice() {
  if (notice_msg_.empty() || notice_anim_t_ <= 0.01f) return;
  const Theme& t = theme();
  float W = renderer_.width(), H = renderer_.height();
  float slide = (1.0f - notice_anim_t_) * 16.0f;
  float alpha = std::clamp(notice_anim_t_, 0.0f, 1.0f);
  float tw = std::min(W - 80.0f, renderer_.measure_text_width(notice_msg_, 13.0f, DWRITE_FONT_WEIGHT_MEDIUM) + 76.0f);
  D2D1_RECT_F r{(W - tw) * 0.5f, H - 62.0f + slide, (W + tw) * 0.5f, H - 18.0f + slide};
  D2D1_COLOR_F tone = notice_error_ ? t.danger : t.live;
  D2D1_COLOR_F bg = mix(t.paper, tone, 0.94f);
  bg.a *= alpha;
  D2D1_COLOR_F border = D2D1::ColorF(tone.r, tone.g, tone.b, alpha);
  D2D1_COLOR_F ink_a = D2D1::ColorF(t.ink.r, t.ink.g, t.ink.b, alpha);
  renderer_.draw_shadow_round(r, 22.0f, 0.28f * alpha);
  renderer_.fill_round(r, 22.0f, bg);
  renderer_.stroke_round(r, 22.0f, border, 2.0f);
  renderer_.draw_icon(notice_error_ ? Icon::Alert : Icon::Check, r.left + 22, (r.top + r.bottom) * 0.5f, 16, border);
  renderer_.draw_text(notice_msg_, D2D1::RectF(r.left + 38, r.top, r.right - 36, r.bottom), ink_a, 12.5f, DWRITE_FONT_WEIGHT_MEDIUM);
  draw_icon_btn(D2D1::RectF(r.right - 32, r.top + 8, r.right - 6, r.bottom - 8), Icon::Close, false, false, [this] { notice_msg_.clear(); notice_anim_t_ = 0.0f; mark_dirty(); });
}

void AppUI::draw_modal_backdrop(const D2D1_RECT_F& card) {
  const Theme& t = theme();
  float W = renderer_.width(), H = renderer_.height();
  // Capture background click to dismiss
  hits_.clear();
  sliders_.clear();
  tooltips_.clear();
  native_pending_valid_ = false;
  float a = std::clamp(modal_anim_t_, 0.0f, 1.0f);
  renderer_.fill_rect(D2D1::RectF(0, 0, W, H), D2D1::ColorF(t.backdrop.r, t.backdrop.g, t.backdrop.b, t.backdrop.a * a));
  add_hit(D2D1::RectF(0, 0, W, H), [this] { modal_ = Modal::None; focused_input_.clear(); mark_dirty(); });
  if (a < 0.998f) {
    float cx = (card.left + card.right) * 0.5f;
    float cy = (card.top + card.bottom) * 0.5f;
    float sc = 0.965f + 0.035f * a;
    float ty = (1.0f - a) * 10.0f;
    modal_transform_ = D2D1::Matrix3x2F::Scale(sc, sc, D2D1::Point2F(cx, cy)) * D2D1::Matrix3x2F::Translation(0.0f, ty);
    renderer_.push_transform(modal_transform_);
  } else {
    modal_transform_ = D2D1::Matrix3x2F::Identity();
  }
  renderer_.draw_panel(card, 24.0f, t, true);
  // Absorb clicks inside the dialog card
  add_hit(card, [] {});
}

void AppUI::draw_modal_create_edit() {
  const Theme& t = theme();
  bool editing = (modal_ == Modal::EditRoom);
  float W = renderer_.width(), H = renderer_.height();
  int cfg_count = 0;
  for (int i = 0; i < 4; ++i) if (providers_configured_[i]) ++cfg_count;
  float cw = std::min(540.0f, W - 40.0f);
  float ch = editing ? 414.0f : std::min(H - 28.0f, 496.0f + static_cast<float>(cfg_count) * 62.0f);
  D2D1_RECT_F card{(W - cw) * 0.5f, (H - ch) * 0.5f, (W + cw) * 0.5f, (H + ch) * 0.5f};
  draw_modal_backdrop(card);

  float px = card.left + 26, pr = card.right - 26, y = card.top + 22;
  renderer_.draw_text(editing ? piik::t("room.editRoom") : piik::t("room.createRoomModalTitle"), D2D1::RectF(px, y, pr - 40, y + 32), t.ink, 20.0f, DWRITE_FONT_WEIGHT_BOLD);
  draw_icon_btn(D2D1::RectF(pr - 34, y, pr, y + 34), Icon::Close, false, false, [this] { modal_ = Modal::None; focused_input_.clear(); mark_dirty(); });
  y += 46;

  renderer_.draw_text(piik::t("room.roomName"), D2D1::RectF(px, y, pr, y + 18), t.ink, 13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
  y += 18.0f;
  if (!editing) {
    renderer_.draw_text(piik::t("common.optional"), D2D1::RectF(px, y, pr, y + 16), t.muted, 11.5f);
    y += 18.0f;
  }
  draw_input("room_name", D2D1::RectF(px, y, pr, y + 48), edit_name_, editing ? piik::t("room.enterRoomName") : piik::t("room.leaveBlankForName", {{"name", config_.username}}), Icon::Tv, false, false, 40);
  y += 60.0f;

  renderer_.draw_text(piik::t("room.roomDesc"), D2D1::RectF(px, y, pr, y + 18), t.ink, 13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
  y += 18.0f;
  renderer_.draw_text(piik::t("common.optional"), D2D1::RectF(px, y, pr, y + 16), t.muted, 11.5f);
  y += 18.0f;
  draw_input("room_desc", D2D1::RectF(px, y, pr, y + 86), edit_desc_, piik::t("room.roomDescPlaceholder"), Icon::None, false, true, 160);
  y += 100.0f;

  if (!editing) {
    renderer_.draw_text(piik::t("room.rtcProvider"), D2D1::RectF(px, y, pr, y + 20), t.ink, 13.0f, DWRITE_FONT_WEIGHT_BOLD);
    y += 26.0f;
    for (int i = 0; i < 4; ++i) {
      if (!providers_configured_[i]) continue;
      std::string key = kProviderOrder[i];
      const auto& u = status_.providers[i];
      bool low = u.is_low_balance();
      bool sel = (edit_provider_ == key);
      D2D1_RECT_F row{px, y, pr, y + 54};
      float row_a = low ? 0.55f : 1.0f;
      D2D1_COLOR_F edge_c{t.line.r, t.line.g, t.line.b, t.line.a * row_a};
      renderer_.fill_round(row, 10.0f, D2D1::ColorF(t.paper.r, t.paper.g, t.paper.b, t.paper.a * row_a));
      renderer_.stroke_round(row, 10.0f, edge_c, 1.0f);
      D2D1_COLOR_F radio_ring = sel ? (t.dark ? hex(0x82B1FF, row_a) : D2D1::ColorF(t.primary.r, t.primary.g, t.primary.b, row_a))
                                    : D2D1::ColorF(t.muted.r, t.muted.g, t.muted.b, t.muted.a * row_a);
      if (sel) {
        renderer_.draw_circle(row.left + 19, row.top + 27, 7.2f, radio_ring);
        renderer_.draw_circle(row.left + 19, row.top + 27, 5.2f, t.paper);
        renderer_.draw_circle(row.left + 19, row.top + 27, 3.6f, radio_ring);
      } else {
        renderer_.stroke_circle(row.left + 19, row.top + 27, 6.6f, radio_ring, 1.5f);
      }
      std::string name = provider_label(key);
      float nw = renderer_.measure_text_width(name, 13.0f, DWRITE_FONT_WEIGHT_BOLD);
      renderer_.draw_text(name, D2D1::RectF(row.left + 36, row.top + 7, row.left + 46 + nw, row.top + 28), D2D1::ColorF(t.ink.r, t.ink.g, t.ink.b, t.ink.a * row_a), 13.0f, DWRITE_FONT_WEIGHT_BOLD);
      if (provider_recommended(key)) {
        std::string rec_lbl = piik::t("common.recommended");
        float bw_rec = std::max(38.0f, renderer_.measure_text_width(rec_lbl, 10.5f, DWRITE_FONT_WEIGHT_BOLD) + 12.0f);
        D2D1_RECT_F badge{row.left + 42 + nw, row.top + 10, row.left + 42 + nw + bw_rec, row.top + 26};
        renderer_.fill_round(badge, 8.0f, D2D1::ColorF(t.live.r, t.live.g, t.live.b, 0.15f * row_a));
        renderer_.draw_text(rec_lbl, badge, D2D1::ColorF(t.live.r, t.live.g, t.live.b, t.live.a * row_a), 10.5f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Center);
      }
      std::string unit_lbl = (u.unit == "分钟" && is_english()) ? "min" : u.unit;
      std::string bal = u.status == "ok"
                            ? piik::t("room.providerBalance", {
                                  {"remaining", util::format_amount(u.remaining, u.has_remaining)},
                                  {"total", util::format_amount(u.total, u.has_total)},
                                  {"unit", unit_lbl},
                                  {"limitNote", low ? piik::t("room.limitReachedSuffixShort") : ""},
                              })
                            : usage_message(u);
      D2D1_COLOR_F bal_col = low ? t.danger : t.muted;
      bal_col.a *= row_a;
      renderer_.draw_text(bal, D2D1::RectF(row.left + 170, row.top + 7, row.right - 12, row.top + 28), bal_col, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Right);
      draw_progress(D2D1::RectF(row.left + 36, row.top + 36, row.right - 12, row.top + 43), u);
      if (!low) add_hit(row, [this, key] { edit_provider_ = key; mark_dirty(); });
      y += 62.0f;
    }
    renderer_.draw_text(piik::t("room.providerRuleNoteShort"),
                        D2D1::RectF(px, y + 2, pr, y + 36), t.muted, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Left, false);
    y += 40.0f;
  }
  renderer_.draw_text(piik::t("room.appearInLobbyNoteShort"), D2D1::RectF(px, y, pr, y + 18), t.muted, 11.5f);

  bool block_submit = busy_.load() || (!editing && (!any_provider_configured_ || status_.find(edit_provider_).is_low_balance()));
  draw_button(D2D1::RectF(pr - 156, card.bottom - 62, pr, card.bottom - 20), editing ? piik::t("common.saveChanges") : piik::t("room.createAndEnter"), Icon::ArrowRight, true, false, false, block_submit, [this] { save_room(); });
}

void AppUI::draw_modal_join_invite() {
  const Theme& t = theme();
  float W = renderer_.width(), H = renderer_.height();
  D2D1_RECT_F card{(W - 480) * 0.5f, (H - 240) * 0.5f, (W + 480) * 0.5f, (H + 240) * 0.5f};
  draw_modal_backdrop(card);
  float px = card.left + 26, pr = card.right - 26;
  renderer_.draw_text(piik::t("lobby.inviteModalTitle"), D2D1::RectF(px, card.top + 22, pr - 40, card.top + 54), t.ink, 20.0f, DWRITE_FONT_WEIGHT_BOLD);
  draw_icon_btn(D2D1::RectF(pr - 34, card.top + 22, pr, card.top + 56), Icon::Close, false, false, [this] { modal_ = Modal::None; focused_input_.clear(); mark_dirty(); });
  renderer_.draw_text(piik::t("room.inviteUrlLabel"), D2D1::RectF(px, card.top + 74, pr, card.top + 96), t.ink, 13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
  draw_input("invite", D2D1::RectF(px, card.top + 100, pr, card.top + 148), invite_input_, piik::t("lobby.inviteUrlOrId"), Icon::Link);
  draw_button(D2D1::RectF(pr - 140, card.bottom - 64, pr, card.bottom - 22), piik::t("lobby.joinRoomBtn"), Icon::ArrowRight, true, false, false, busy_.load(), [this] { join_invite(invite_input_); });
}

void AppUI::draw_modal_settings() {
  const Theme& t = theme();
  bool is_zego = (current_room_.provider == "zego");
  float W = renderer_.width(), H = renderer_.height();
  float cw = std::min(820.0f, W - 28.0f);
  float natural_ch = (settings_tab_ == 1) ? 524.0f : (settings_details_open_ ? (is_zego ? 700.0f : 676.0f) : 386.0f);
  float ch = std::min(H - 28.0f, natural_ch);
  D2D1_RECT_F card{(W - cw) * 0.5f, (H - ch) * 0.5f, (W + cw) * 0.5f, (H + ch) * 0.5f};
  draw_modal_backdrop(card);

  float px = card.left + 26, pr = card.right - 26;
  renderer_.draw_text(piik::t("room.sharingSettings"), D2D1::RectF(px, card.top + 22, pr - 44, card.top + 54), t.ink, 20.0f, DWRITE_FONT_WEIGHT_BOLD);
  draw_icon_btn(D2D1::RectF(pr - 36, card.top + 22, pr, card.top + 58), Icon::Close, false, false, [this] { modal_ = Modal::None; mark_dirty(); });

  D2D1_RECT_F body_r{card.left + 4.0f, card.top + 64.0f, card.right - 4.0f, card.bottom - 74.0f};
  float body_h = std::max(80.0f, body_r.bottom - body_r.top);

  float content_h = 0.0f;
  if (settings_tab_ == 0) {
    content_h = settings_details_open_ ? (is_zego ? 556.0f : 532.0f) : 242.0f;
  } else {
    content_h = 376.0f;
  }
  max_modal_scroll_ = std::max(0.0f, content_h - body_h);
  modal_scroll_ = std::clamp(modal_scroll_, 0.0f, max_modal_scroll_);

  renderer_.set_clip(body_r);
  float y = body_r.top + 4.0f - modal_scroll_;

  float tabs_w = 248.0f;
  D2D1_RECT_F tabs_r{(card.left + card.right - tabs_w) * 0.5f, y, (card.left + card.right + tabs_w) * 0.5f, y + 48.0f};
  draw_segmented_tabs(tabs_r, piik::t("settings.picture"), Icon::Tv, piik::t("settings.audio"), Icon::Speaker, settings_tab_, [this](int idx) {
    settings_tab_ = idx;
    modal_scroll_ = 0.0f;
    target_modal_scroll_ = 0.0f;
    mark_dirty();
  });
  y += 68.0f;

  auto hit_ok = [&](const D2D1_RECT_F& r) {
    return r.bottom > body_r.top && r.top < body_r.bottom;
  };
  auto clip_hit = [&](const D2D1_RECT_F& r) {
    return D2D1::RectF(r.left, std::max(r.top, body_r.top), r.right, std::min(r.bottom, body_r.bottom));
  };

  if (settings_tab_ == 0) {
    struct Preset { std::string name; const char* res; int fps; int br; std::string desc; int lines; bool hi; };
    Preset presets[] = {
        {piik::t("settings.presetLight"), "720", 30, 3000, piik::t("settings.preset720p30"), 2, false},
        {piik::t("settings.presetHd"), "1080", 30, 5000, piik::t("settings.preset1080p30"), 3, false},
        {piik::t("settings.presetHighFps"), "1080", 60, 16000, piik::t("settings.preset1080p60"), 3, true},
    };
    float tw = (pr - px - 24) / 3.0f;
    for (int i = 0; i < 3; ++i) {
      D2D1_RECT_F tr_rect{px + i * (tw + 12), y, px + i * (tw + 12) + tw, y + 100};
      bool sel = draft_prefs_.bitrate_mode == "auto" && draft_prefs_.resolution == presets[i].res && draft_prefs_.fps == presets[i].fps;
      bool thov = hit_ok(tr_rect) && pt_in_rect(mouse_x_, mouse_y_, tr_rect);
      bool tprs = thov && mouse_down_;
      float ht = spring(anim_key("tilh", static_cast<int64_t>(i), 0, presets[i].res), thov ? 1.0f : 0.0f, 340.0f, 22.0f);
      float pt_v = tween(anim_key("tilp", static_cast<int64_t>(i), 0, presets[i].res), tprs ? 1.0f : 0.0f, 32.0f);
      float st = tween(anim_key("tils", static_cast<int64_t>(i), 0, presets[i].res), sel ? 1.0f : 0.0f, 22.0f);
      float dy_off = -2.0f * ht + 4.0f * pt_v;
      D2D1_RECT_F dtr{tr_rect.left, tr_rect.top + dy_off, tr_rect.right, tr_rect.bottom + dy_off};
      float sy = 3.0f * (1.0f - pt_v);
      if (sy > 0.2f) renderer_.fill_round(D2D1::RectF(dtr.left, dtr.top + sy, dtr.right, dtr.bottom + sy), 16.0f, t.surface_shade);
      D2D1_COLOR_F bg = mix(t.control_selected, mix(t.control_hover, t.paper, std::clamp(ht, 0.0f, 1.0f)), st);
      D2D1_COLOR_F edge = mix(t.action, t.control_edge, st);
      D2D1_COLOR_F fg = mix(t.control_selected_ink, t.ink, st);
      renderer_.fill_round(dtr, 16.0f, bg);
      renderer_.stroke_round(dtr, 16.0f, edge, 2.0f);
      renderer_.draw_quality_tile_glyph((dtr.left + dtr.right) * 0.5f, dtr.top + 28, presets[i].lines, presets[i].hi, fg);
      renderer_.draw_text(presets[i].name, D2D1::RectF(dtr.left, dtr.top + 52, dtr.right, dtr.top + 73), fg, 14.0f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Center);
      renderer_.draw_text(presets[i].desc, D2D1::RectF(dtr.left, dtr.top + 73, dtr.right, dtr.top + 93), mix(fg, t.muted, st), 11.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Center, true, true, true);
      if (hit_ok(tr_rect)) add_hit(clip_hit(tr_rect), [this, p = presets[i]] { draft_prefs_.resolution = p.res; draft_prefs_.fps = p.fps; draft_prefs_.bitrate = p.br; draft_prefs_.bitrate_mode = "auto"; mark_dirty(); });
    }
    y += 116.0f;

    int auto_br = std::min(draft_prefs_.auto_bitrate(), is_zego ? kZegoMaxBitrate : 16000);
    int max_mbps = is_zego ? (kZegoMaxBitrate / 1000) : 16;
    int shown_br = std::min(draft_prefs_.bitrate, max_mbps * 1000);
    std::string res_lbl = draft_prefs_.resolution == "native" ? piik::t("settings.nativeResolution") : (draft_prefs_.resolution + "p");
    std::string br_lbl = draft_prefs_.bitrate_mode == "auto"
                             ? piik::t("common.autoRate", {{"rate", std::to_string(auto_br / 1000)}})
                             : (std::to_string(std::max(1, (shown_br + 500) / 1000)) + " Mbps");
    std::string sum_str = res_lbl + "   " + std::to_string(draft_prefs_.fps) + " fps   " + br_lbl;

    D2D1_RECT_F det_row{px, y, pr, y + 40.0f};
    bool det_hov = hit_ok(det_row) && pt_in_rect(mouse_x_, mouse_y_, det_row);
    float dh = tween(anim_key("deth", 0, 0), det_hov ? 1.0f : 0.0f, 18.0f);
    if (dh > 0.01f) renderer_.fill_round(det_row, 12.0f, D2D1::ColorF(t.control_hover.r, t.control_hover.g, t.control_hover.b, dh));
    D2D1_COLOR_F dfg = mix(t.ink, t.muted, dh);
    renderer_.draw_icon(Icon::Sliders, det_row.left + 16.0f, (det_row.top + det_row.bottom) * 0.5f, 16.0f, dfg, 1.8f);
    renderer_.draw_text(piik::t("settings.pictureDetails"), D2D1::RectF(det_row.left + 30.0f, det_row.top, det_row.left + 160.0f, det_row.bottom), dfg, 12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    renderer_.draw_text(sum_str, D2D1::RectF(det_row.left + 160.0f, det_row.top, det_row.right - 34.0f, det_row.bottom), dfg, 11.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Right, true, true, true);
    float chev_rad = tween(anim_key("chevr", 0, 0), settings_details_open_ ? 3.14159265f : 0.0f, 18.0f);
    renderer_.draw_icon(Icon::ChevronDown, det_row.right - 16.0f, (det_row.top + det_row.bottom) * 0.5f, 16.0f, dfg, 1.8f, chev_rad);
    if (hit_ok(det_row)) add_hit(clip_hit(det_row), [this] { settings_details_open_ = !settings_details_open_; mark_dirty(); });
    y += 50.0f;

    if (settings_details_open_) {
      renderer_.draw_text(piik::t("settings.targetResolution"), D2D1::RectF(px, y, pr, y + 18), t.muted, 12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
      y += 24.0f;
      std::vector<std::pair<std::string, std::string>> res_opts = {{"480", "480p"}, {"720", "720p"}, {"1080", "1080p"}};
      if (!is_zego) { res_opts.push_back({"1440", "1440p"}); res_opts.push_back({"native", piik::t("settings.nativeResolution")}); }
      float x = px;
      for (const auto& [val, lbl] : res_opts) {
        D2D1_RECT_F cr{x, y, x + 84, y + 38};
        draw_chip(cr, lbl, draft_prefs_.resolution == val, !hit_ok(cr), [this, val] { draft_prefs_.resolution = val; mark_dirty(); });
        x += 92.0f;
      }
      y += 46.0f;
      if (is_zego) {
        renderer_.draw_text(piik::t("settings.zegoLimitNote"), D2D1::RectF(px, y, pr, y + 18), t.muted, 11.5f);
        y += 24.0f;
      }

      float col_gap = 24.0f;
      float col_w = (pr - px - col_gap) * 0.5f;
      float rcol_x = px + col_w + col_gap;
      renderer_.draw_text(piik::t("settings.targetFps"), D2D1::RectF(px, y, px + col_w, y + 18), t.muted, 12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
      renderer_.draw_text(piik::t("settings.maxBitrate"), D2D1::RectF(rcol_x, y, pr, y + 18), t.muted, 12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
      y += 24.0f;

      float lx = px;
      for (int fv : {15, 24, 30, 60}) {
        D2D1_RECT_F cr{lx, y, lx + 74, y + 38};
        draw_chip(cr, std::to_string(fv) + " fps", draft_prefs_.fps == fv, !hit_ok(cr), [this, fv] { draft_prefs_.fps = fv; mark_dirty(); });
        lx += 82.0f;
      }

      int cur_mbps = (draft_prefs_.bitrate_mode == "auto")
                         ? 0
                         : std::clamp((draft_prefs_.bitrate + 500) / 1000, 1, max_mbps);
      D2D1_RECT_F sl_r{rcol_x, y + 3.0f, pr - 102.0f, y + 35.0f};
      draw_slider(sl_r, cur_mbps, 0, max_mbps, [this, auto_br, max_mbps](int v) {
        if (v <= 0) {
          draft_prefs_.bitrate_mode = "auto";
          draft_prefs_.bitrate = auto_br;
        } else {
          draft_prefs_.bitrate_mode = "manual";
          draft_prefs_.bitrate = std::clamp(v, 1, max_mbps) * 1000;
        }
        mark_dirty();
      }, false);
      std::string br_val = (cur_mbps == 0)
                               ? piik::t("common.autoRate", {{"rate", std::to_string(auto_br / 1000)}})
                               : (std::to_string(cur_mbps) + " Mbps");
      renderer_.draw_text(br_val, D2D1::RectF(pr - 94.0f, y, pr, y + 38.0f), t.ink, 12.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Right, true, true, true);
      y += 48.0f;

      renderer_.draw_text(piik::t("settings.networkPref"), D2D1::RectF(px, y, pr, y + 18), t.muted, 12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
      y += 24.0f;
      x = px;
      for (const auto& [ov, ol] : std::vector<std::pair<std::string, std::string>>{{"detail", piik::t("settings.optDetail")}, {"balanced", piik::t("settings.optBalanced")}, {"motion", piik::t("settings.optMotion")}}) {
        float cw_chip = std::max(98.0f, renderer_.measure_text_width(ol, 12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD) + 32.0f);
        D2D1_RECT_F cr{x, y, x + cw_chip, y + 38};
        draw_chip(cr, ol, draft_prefs_.optimization == ov, !hit_ok(cr), [this, ov] { draft_prefs_.optimization = ov; mark_dirty(); });
        x += cw_chip + 8.0f;
      }
      y += 50.0f;

      renderer_.draw_text(piik::t("settings.videoFit"), D2D1::RectF(px, y, pr, y + 18), t.muted, 12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
      y += 24.0f;
      x = px;
      for (const auto& [fv, fl] : std::vector<std::pair<std::string, std::string>>{{"contain", piik::t("settings.fitContain")}, {"cover", piik::t("settings.fitCover")}, {"fill", piik::t("settings.fitFill")}}) {
        float cw_chip = std::max(98.0f, renderer_.measure_text_width(fl, 12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD) + 32.0f);
        D2D1_RECT_F cr{x, y, x + cw_chip, y + 38};
        draw_chip(cr, fl, draft_prefs_.fit == fv, !hit_ok(cr), [this, fv] { draft_prefs_.fit = fv; config_.prefs.fit = fv; config_.save(); mark_dirty(); });
        x += cw_chip + 8.0f;
      }
      y += 50.0f;
    }
  } else {
    draw_switch_item(D2D1::RectF(px, y, pr, y + 36), piik::t("settings.shareSourceAudio"), draft_prefs_.audio, [this] { draft_prefs_.audio = !draft_prefs_.audio; mark_dirty(); });
    y += 42.0f;
    renderer_.draw_text(piik::t("settings.desktopAudioNote"),
                        D2D1::RectF(px, y, pr, y + 40), t.muted, 12.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Left, false);
    y += 52.0f;

    draw_switch_item(D2D1::RectF(px, y, pr, y + 36), piik::t("settings.filterVoiceDefault"), draft_prefs_.filter_voice, [this] { draft_prefs_.filter_voice = !draft_prefs_.filter_voice; mark_dirty(); });
    y += 50.0f;

    draw_switch_item(D2D1::RectF(px, y, pr, y + 36), piik::t("settings.allowCurrentTab"), draft_prefs_.include_self, [this] { draft_prefs_.include_self = !draft_prefs_.include_self; mark_dirty(); });
    y += 52.0f;

    renderer_.draw_text(piik::t("settings.playbackVolume"), D2D1::RectF(px, y, pr, y + 18), t.muted, 12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    y += 24.0f;
    renderer_.draw_icon(Icon::Speaker, px + 10.0f, y + 16.0f, 18.0f, t.ink);
    draw_slider(D2D1::RectF(px + 30.0f, y + 2.0f, pr - 76.0f, y + 30.0f), draft_prefs_.volume, 0, 100, [this](int v) {
      draft_prefs_.volume = v;
      config_.prefs.volume = v;
      if (auto* rtc = active_rtc()) rtc->set_playback_volume((subscribed_audio_stream_.empty() || paused_.load(std::memory_order_acquire) || draft_prefs_.muted) ? 0 : v);
      mark_dirty();
    }, false);
    renderer_.draw_text(std::to_string(draft_prefs_.volume) + "%", D2D1::RectF(pr - 66.0f, y, pr, y + 32.0f), t.ink, 12.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Right, true, true, true);
    y += 48.0f;

    draw_switch_item(D2D1::RectF(px, y, pr, y + 36), piik::t("settings.mutePlayback"), draft_prefs_.muted, [this] {
      draft_prefs_.muted = !draft_prefs_.muted;
      config_.prefs.muted = draft_prefs_.muted;
      sync_remote_subscription();
      mark_dirty();
    });
  }

  if (max_modal_scroll_ > 0.5f) {
    float track_h = body_h - 16.0f;
    float thumb_h = std::max(28.0f, track_h * (body_h / content_h));
    float thumb_y = body_r.top + 8.0f + (track_h - thumb_h) * (modal_scroll_ / max_modal_scroll_);
    renderer_.fill_round(D2D1::RectF(body_r.right - 6.0f, thumb_y, body_r.right - 2.0f, thumb_y + thumb_h), 2.0f, D2D1::ColorF(t.muted.r, t.muted.g, t.muted.b, 0.45f));
  }
  renderer_.pop_clip();

  renderer_.draw_line(px, card.bottom - 72, pr, card.bottom - 72, t.line, 1.0f);
  draw_button(D2D1::RectF(px, card.bottom - 58, px + 114, card.bottom - 14), piik::t("settings.reset"), Icon::Refresh, false, false, false, false, [this] {
    draft_prefs_ = Preferences{};
    config_.prefs.volume = draft_prefs_.volume;
    config_.prefs.muted = draft_prefs_.muted;
    config_.prefs.fit = draft_prefs_.fit;
    sync_remote_subscription();
    config_.save();
    mark_dirty();
  }, true);
  renderer_.draw_text(piik::t("settings.footerNote"), D2D1::RectF(px + 120, card.bottom - 58, pr - 124, card.bottom - 14), t.muted, 11.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Center);
  draw_button(D2D1::RectF(pr - 118, card.bottom - 58, pr, card.bottom - 14), piik::t("common.saveSettings"), Icon::Check, true, false, false, false, [this] {
    config_.prefs = draft_prefs_;
    config_.save();
    sync_remote_subscription();
    modal_ = Modal::None;
    mark_dirty();
  }, true);
}

void AppUI::draw_modal_native_components() {
  const Theme& t = theme();
  float W = renderer_.width(), H = renderer_.height();
  float cw = std::min(760.0f, W - 28.0f), ch = 260.0f;
  D2D1_RECT_F card{(W - cw) * 0.5f, (H - ch) * 0.5f, (W + cw) * 0.5f, (H + ch) * 0.5f};
  draw_modal_backdrop(card);
  float px = card.left + 26, pr = card.right - 26;
  renderer_.draw_text(piik::t("header.addOnsManageTitle"), D2D1::RectF(px, card.top + 22, pr - 44, card.top + 54), t.ink, 20.0f, DWRITE_FONT_WEIGHT_BOLD);
  draw_icon_btn(D2D1::RectF(pr - 36, card.top + 22, pr, card.top + 58), Icon::Close, false, false, [this] { modal_ = Modal::None; mark_dirty(); });
  bool in_room = (view_ == View::Room);
  renderer_.draw_text(piik::t(in_room ? "header.addOnsSubInRoom" : "header.addOnsSub"), D2D1::RectF(px, card.top + 70, pr, card.top + 92), in_room ? t.muted : t.muted, 12.0f);
  const char* keys[3] = {"volc", "agora", "zego"};
  float gap = 12.0f, nw = (pr - px - gap * 2) / 3.0f;
  for (int i = 0; i < 3; ++i) {
    auto st = rtc::NativeRuntime::status(keys[i]);
    D2D1_RECT_F cr{px + i * (nw + gap), card.top + 108, px + i * (nw + gap) + nw, card.top + 206};
    renderer_.fill_round(cr, 14.0f, t.wall);
    renderer_.stroke_round(cr, 14.0f, st.available ? mix(t.live, t.line, 0.5f) : t.line, 1.0f);
    renderer_.draw_text(st.title, D2D1::RectF(cr.left + 12, cr.top + 10, cr.right - 12, cr.top + 30), t.ink, 13.0f, DWRITE_FONT_WEIGHT_BOLD);
    renderer_.draw_text("v" + (st.installed_version.empty() ? st.version : st.installed_version) + " · " + st.size_hint, D2D1::RectF(cr.left + 12, cr.top + 34, cr.right - 12, cr.top + 52), t.muted, 11.0f);
    draw_button(D2D1::RectF(cr.left + 12, cr.top + 64, st.available && !st.bundled ? cr.left + 112 : cr.right - 12, cr.top + 90), st.available ? piik::t("common.reinstall") : piik::t("common.install"), st.available ? Icon::Refresh : Icon::Download, !st.available, false, false, false, [this, key = std::string(keys[i])] { open_native_install(key, false, false, true); }, true, true);
    if (st.available && !st.bundled) {
      D2D1_RECT_F uninst_r{cr.right - 112, cr.top + 64, cr.right - 12, cr.top + 90};
      draw_button(uninst_r, piik::t("common.uninstall"), Icon::Close, false, true, false, in_room, [this, key = std::string(keys[i])] {
        std::string error;
        if (rtc::NativeRuntime::uninstall(key, error)) show_notice(piik::t("native.uninstalledNamed", {{"title", rtc::NativeRuntime::status(key).title}}));
        else show_notice(error.empty() ? piik::t("native.uninstallFailed") : error, true);
        mark_dirty();
      }, true, true);
      if (in_room) add_tooltip(uninst_r, piik::t("header.addOnsInRoomTip"));
    }
  }
  draw_button(D2D1::RectF(pr - 104, card.bottom - 46, pr, card.bottom - 14), piik::t("common.close"), Icon::Close, false, false, false, false, [this] { modal_ = Modal::None; mark_dirty(); }, true);
}

void AppUI::draw_modal_capture() {
  const Theme& t = theme();
  bool is_zego = (current_room_.provider == "zego");
  float W = renderer_.width(), H = renderer_.height();
  float cw = std::min(1040.0f, W - 28.0f), ch = std::min(680.0f, H - 28.0f);
  D2D1_RECT_F card{(W - cw) * 0.5f, (H - ch) * 0.5f, (W + cw) * 0.5f, (H + ch) * 0.5f};
  draw_modal_backdrop(card);

  std::string cap_title = piik::t("capture.title");
  float cap_tw = renderer_.measure_text_width(cap_title, 19.0f, DWRITE_FONT_WEIGHT_BOLD);
  renderer_.draw_text(cap_title, D2D1::RectF(card.left + 22, card.top + 16, card.left + 22 + cap_tw + 12, card.top + 46), t.ink, 19.0f, DWRITE_FONT_WEIGHT_BOLD);
  renderer_.draw_text(piik::t("capture.subtitle"), D2D1::RectF(card.left + 22 + cap_tw + 14, card.top + 19, card.right - 70, card.top + 45), t.muted, 11.5f);
  draw_icon_btn(D2D1::RectF(card.right - 48, card.top + 14, card.right - 14, card.top + 48), Icon::Close, false, false, [this] { modal_ = Modal::None; mark_dirty(); });

  float body_top = card.top + 58.0f;
  renderer_.draw_line(card.left, body_top, card.right, body_top, t.line, 1.0f);
  float side_w = 304.0f;
  D2D1_RECT_F main_r{card.left, body_top, card.right - side_w, card.bottom};
  D2D1_RECT_F side_r{card.right - side_w, body_top, card.right, card.bottom};
  renderer_.set_clip(D2D1::RectF(side_r.left, side_r.top, side_r.right - 1, side_r.bottom - 1));
  renderer_.fill_round(D2D1::RectF(side_r.left - 24.0f, side_r.top - 24.0f, side_r.right, side_r.bottom), 24.0f, t.wall);
  renderer_.fill_rect(D2D1::RectF(side_r.left, side_r.top, side_r.right, side_r.top + 24.0f), t.wall);
  renderer_.pop_clip();
  renderer_.draw_line(side_r.left, side_r.top, side_r.left, side_r.bottom, t.line, 1.0f);

  int win_cnt = 0, scr_cnt = 0;
  for (const auto& s : sources_.sources) { if (s.kind == "window") win_cnt++; else scr_cnt++; }
  auto draw_tab = [&](float x, const std::string& id, const std::string& label, int cnt) {
    bool act = (picker_tab_ == id);
    float lw = renderer_.measure_text_width(label, 13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    std::string cnt_s = std::to_string(cnt);
    float cw_t = renderer_.measure_text_width(cnt_s, 11.0f);
    float tw = lw + 6.0f + cw_t + 6.0f;
    D2D1_RECT_F tr_tab{x, body_top + 10, x + tw, body_top + 44};
    renderer_.draw_text(label, D2D1::RectF(tr_tab.left, tr_tab.top, tr_tab.left + lw + 4, tr_tab.bottom), act ? t.ink : t.muted, 13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    renderer_.draw_text(cnt_s, D2D1::RectF(tr_tab.left + lw + 6, tr_tab.top + 1, tr_tab.right, tr_tab.bottom), t.muted, 11.0f);
    if (act) renderer_.fill_round(D2D1::RectF(tr_tab.left, tr_tab.bottom - 2, tr_tab.right - 2, tr_tab.bottom), 1.0f, t.action);
    add_hit(tr_tab, [this, id] { picker_tab_ = id; picker_scroll_ = 0.0f; target_picker_scroll_ = 0.0f; picker_filter_dropdown_open_ = false; mark_dirty(); });
    return tr_tab.right + 18.0f;
  };
  float next_tx = draw_tab(main_r.left + 22, "window", piik::t("capture.tabApps"), win_cnt);
  draw_tab(next_tx, "screen", piik::t("capture.tabDisplays"), scr_cnt);
  draw_button(D2D1::RectF(main_r.right - 98, body_top + 10, main_r.right - 18, body_top + 42), piik::t("common.refresh"), Icon::Refresh, false, false, true, sources_loading_, [this] { refresh_sources(); }, true);

  D2D1_RECT_F grid_r{main_r.left + 18, body_top + 52, main_r.right - 14, main_r.bottom - 14};
  renderer_.set_clip(grid_r);
  std::vector<const DesktopSource*> items;
  for (const auto& s : sources_.sources) if (s.kind == picker_tab_) items.push_back(&s);
  const DesktopSource* selected_src = nullptr;
  for (const auto* s : items) if (s->id == picker_selected_id_) selected_src = s;

  if (items.empty()) {
    max_picker_scroll_ = 0.0f;
    picker_scroll_ = 0.0f;
    renderer_.draw_text(sources_loading_ ? piik::t("capture.loading") : (picker_tab_ == "window" ? piik::t("capture.noApps") : piik::t("capture.noDisplays")), grid_r, t.muted, 13.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Center);
  } else {
    float gap = 16.0f;
    int cols = std::max(2, static_cast<int>((grid_r.right - grid_r.left + gap) / 206.0f));
    float cell_w = (grid_r.right - grid_r.left - gap * (cols - 1) - 8.0f) / cols;
    float thumb_h = cell_w * 9.0f / 16.0f;
    float row_step = thumb_h + 44.0f;
    int rows_cnt = static_cast<int>((items.size() + cols - 1) / cols);
    float total_h = rows_cnt * row_step;
    float grid_h = grid_r.bottom - grid_r.top;
    max_picker_scroll_ = std::max(0.0f, total_h - grid_h);
    picker_scroll_ = std::clamp(picker_scroll_, 0.0f, max_picker_scroll_);

    for (size_t i = 0; i < items.size(); ++i) {
      int r = static_cast<int>(i) / cols;
      int c = static_cast<int>(i) % cols;
      float x = grid_r.left + c * (cell_w + gap);
      float y = grid_r.top + r * row_step - picker_scroll_;
      D2D1_RECT_F hit_card{x, y, x + cell_w, y + thumb_h + 28};
      if (hit_card.bottom < grid_r.top || hit_card.top > grid_r.bottom) continue;

      const DesktopSource& s = *items[i];
      bool sel = (s.id == picker_selected_id_);
      bool hov = hit_card.bottom > grid_r.top && hit_card.top < grid_r.bottom && pt_in_rect(mouse_x_, mouse_y_, hit_card);
      float ht = tween(anim_key("dsch", static_cast<int64_t>(i), 0, s.id), hov ? 1.0f : 0.0f, 18.0f);
      float ty_off = -1.5f * ht;
      D2D1_RECT_F thumb{x, y + ty_off, x + cell_w, y + thumb_h + ty_off};

      if (!s.thumb_bgra.empty()) {
        renderer_.fill_round(thumb, 13.0f, hex(0x0C1320));
        if (auto* bmp = renderer_.get_bitmap("th:" + s.id, s.thumb_bgra.data(), s.thumb_w, s.thumb_h)) {
          renderer_.d2d()->DrawBitmap(bmp, thumb, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }
      } else {
        renderer_.fill_diagonal_gradient(thumb, hex(0x131C2C), hex(0x0B111B), 13.0f);
        renderer_.draw_icon(s.kind == "screen" ? Icon::Display : Icon::Window, (thumb.left + thumb.right) * 0.5f, (thumb.top + thumb.bottom) * 0.5f, 28, hex(0x91A6C4));
      }
      D2D1_COLOR_F edge = sel ? t.action : mix(t.action, t.line, ht);
      renderer_.stroke_round(thumb, 13.0f, edge, sel ? 2.5f : 1.0f);

      std::string display_title = (s.kind == "screen") ? piik::t("capture.displayN", {{"index", std::to_string(s.screen_index >= 0 ? s.screen_index + 1 : 1)}}) : s.name;
      float icon_w = s.icon_bgra.empty() ? 0.0f : 22.0f;
      std::string min_lbl = piik::t("capture.minimizedBadge");
      float min_badge_w = is_english() ? 60.0f : 48.0f;
      float min_w = s.minimized ? (min_badge_w + 6.0f) : 0.0f;
      float max_tw = std::max(40.0f, cell_w - 8.0f - icon_w - min_w);
      float tw = std::min(max_tw, renderer_.measure_text_width(display_title, 12.0f));
      float row_w = icon_w + tw + min_w;
      float nx = x + (cell_w - row_w) * 0.5f;
      float ny = thumb.bottom + 4.0f;
      if (!s.icon_bgra.empty()) {
        if (auto* ib = renderer_.get_bitmap("ic:" + s.id, s.icon_bgra.data(), s.icon_w, s.icon_h)) {
          renderer_.d2d()->DrawBitmap(ib, D2D1::RectF(nx, ny + 3, nx + 16, ny + 19));
          nx += 22.0f;
        }
      }
      renderer_.draw_text(display_title, D2D1::RectF(nx, ny, nx + tw + 2.0f, ny + 22), t.ink, 12.0f);
      if (s.minimized) {
        D2D1_RECT_F badge{nx + tw + 5.0f, ny + 3, nx + tw + 5.0f + min_badge_w, ny + 19};
        renderer_.fill_round(badge, 8.0f, hex(0x2FA66A, 0.14f));
        renderer_.draw_text(min_lbl, badge, t.live, 9.5f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Center);
      }
      D2D1_RECT_F clamped_hit{hit_card.left, std::max(hit_card.top, grid_r.top), hit_card.right, std::min(hit_card.bottom, grid_r.bottom)};
      if (clamped_hit.bottom > clamped_hit.top) {
        add_hit(clamped_hit, [this, id = s.id] { picker_selected_id_ = id; mark_dirty(); });
      }
    }
    if (max_picker_scroll_ > 0.5f) {
      float thumb_h_bar = std::max(28.0f, grid_h * (grid_h / total_h));
      float thumb_y = grid_r.top + (grid_h - thumb_h_bar) * (picker_scroll_ / max_picker_scroll_);
      renderer_.fill_round(D2D1::RectF(grid_r.right - 4.0f, thumb_y, grid_r.right, thumb_y + thumb_h_bar), 2.0f, D2D1::ColorF(t.muted.r, t.muted.g, t.muted.b, 0.45f));
    }
  }
  renderer_.pop_clip();

  float sx = side_r.left + 20, sr = side_r.right - 20, sy = side_r.top + 18;
  renderer_.draw_text(piik::t("conn.resolution"), D2D1::RectF(sx, sy, sr, sy + 18), t.ink, 12.0f, DWRITE_FONT_WEIGHT_BOLD);
  sy += 24;
  std::vector<std::pair<std::string, std::string>> res_opts = {{"720", "720p"}, {"1080", "1080p"}};
  if (!is_zego) { res_opts.push_back({"1440", "1440p"}); res_opts.push_back({"native", piik::t("settings.nativeResolution")}); }
  float cx = sx;
  for (const auto& [val, lbl] : res_opts) {
    draw_dsc_chip(D2D1::RectF(cx, sy, cx + 60, sy + 36), lbl, picker_res_ == val, false, [this, val] { picker_res_ = val; mark_dirty(); });
    cx += 67;
  }
  sy += 44;
  if (is_zego) {
    D2D1_RECT_F zn{sx, sy, sr, sy + 34};
    renderer_.fill_round(zn, 10.0f, t.wall2);
    renderer_.draw_text(piik::t("capture.zego1080Limit"), D2D1::RectF(zn.left + 10, zn.top + 6, zn.right - 10, zn.bottom - 6), t.muted, 11.0f);
    sy += 42;
  } else {
    sy += 8;
  }

  renderer_.draw_text(piik::t("capture.fpsLabel"), D2D1::RectF(sx, sy, sr, sy + 18), t.ink, 12.0f, DWRITE_FONT_WEIGHT_BOLD);
  sy += 24;
  cx = sx;
  for (int fv : {15, 24, 30, 60}) {
    draw_dsc_chip(D2D1::RectF(cx, sy, cx + 61, sy + 36), std::to_string(fv) + " fps", picker_fps_ == fv, false, [this, fv] { picker_fps_ = fv; mark_dirty(); });
    cx += 67;
  }
  sy += 50;

  float filter_dropdown_y = 0.0f;
  renderer_.draw_text(piik::t("capture.audioSection"), D2D1::RectF(sx, sy, sr, sy + 18), t.ink, 12.0f, DWRITE_FONT_WEIGHT_BOLD);
  sy += 24;
  if (picker_tab_ == "window") {
    bool app_ok = sources_.process_loopback_supported && (selected_src == nullptr || selected_src->pid > 0);
    draw_checkbox(D2D1::RectF(sx, sy, sr, sy + 24), piik::t("capture.shareAppAudio"), picker_audio_ && app_ok, !app_ok, [this] { picker_audio_ = !picker_audio_; mark_dirty(); });
    sy += 30;
    D2D1_RECT_F an{sx, sy, sr, sy + 56};
    renderer_.fill_round(an, 10.0f, t.wall2);
    renderer_.draw_text(!sources_.process_loopback_supported
                            ? piik::t("capture.appAudioUseDisplays")
                            : piik::t("capture.appAudioTipShort"),
                        D2D1::RectF(an.left + 11, an.top + 8, an.right - 11, an.bottom - 8), t.muted, 11.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Left, false);
  } else {
    draw_checkbox(D2D1::RectF(sx, sy, sr, sy + 24), piik::t("capture.shareSystemAudio"), picker_audio_, false, [this] { picker_audio_ = !picker_audio_; mark_dirty(); });
    sy += 30;
    if (picker_audio_) {
      bool filt_ready = sources_.process_loopback_supported && !sources_.apps.empty();
      draw_checkbox(D2D1::RectF(sx, sy, sr, sy + 24), piik::t("capture.filterVoice"), picker_filter_voice_ && filt_ready, !filt_ready, [this] { picker_filter_voice_ = !picker_filter_voice_; mark_dirty(); });
      sy += 30;
      if (picker_filter_voice_ && filt_ready) {
        std::string cur_app = piik::t("capture.selectAppToExclude");
        for (const auto& a : sources_.apps) if (a.pid == picker_filter_pid_) { cur_app = a.title.empty() ? a.name : a.title; break; }
        D2D1_RECT_F sel_box{sx, sy, sr, sy + 38};
        renderer_.fill_round(sel_box, 10.0f, t.paper);
        renderer_.stroke_round(sel_box, 10.0f, picker_filter_dropdown_open_ ? t.action : t.control_edge, 1.0f);
        renderer_.draw_text(cur_app, D2D1::RectF(sel_box.left + 10, sel_box.top, sel_box.right - 28, sel_box.bottom), t.ink, 12.0f);
        renderer_.draw_icon(Icon::ChevronDown, sel_box.right - 14, (sel_box.top + sel_box.bottom) * 0.5f, 14.0f, t.muted, 1.6f, picker_filter_dropdown_open_ ? 3.14159265f : 0.0f);
        filter_dropdown_y = sel_box.bottom + 4.0f;
        add_hit(sel_box, [this] { picker_filter_dropdown_open_ = !picker_filter_dropdown_open_; mark_dirty(); });
        sy += 46;
      }
    }
    D2D1_RECT_F sn{sx, sy, sr, sy + 58};
    renderer_.fill_round(sn, 10.0f, t.wall2);
    renderer_.draw_text(picker_audio_ && picker_filter_voice_
                            ? piik::t("capture.filterVoiceTipShort")
                            : piik::t("capture.systemAudioTipShort"),
                        D2D1::RectF(sn.left + 11, sn.top + 8, sn.right - 11, sn.bottom - 8), t.muted, 11.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Left, false);
  }

  if (selected_src) {
    std::string sel_title = (selected_src->kind == "screen")
                                ? piik::t("capture.displayN", {{"index", std::to_string(selected_src->screen_index >= 0 ? selected_src->screen_index + 1 : 1)}})
                                : (selected_src->name + (selected_src->pid > 0 ? " · PID " + std::to_string(selected_src->pid) : ""));
    D2D1_RECT_F sb{sx, side_r.bottom - 108, sr, side_r.bottom - 72};
    renderer_.fill_round(sb, 10.0f, t.wall2);
    renderer_.draw_text(piik::t("capture.selectedPrefix", {{"title", sel_title}}), D2D1::RectF(sb.left + 11, sb.top, sb.right - 11, sb.bottom), t.muted, 11.0f);
  }
  std::string selected_id = selected_src ? selected_src->id : "";
  draw_button(D2D1::RectF(sx, side_r.bottom - 62, sr, side_r.bottom - 18), piik::t("room.startShare"), Icon::Share, true, false, false, selected_id.empty(), [this, selected_id] {
    if (selected_id.empty()) return;
    const DesktopSource* src = nullptr;
    for (const auto& s : sources_.sources) {
      if (s.id == selected_id) { src = &s; break; }
    }
    if (!src) { show_notice(piik::t("capture.sourceInvalid"), true); return; }
    CaptureSelection sel;
    sel.source_id = src->id;
    sel.kind = src->kind;
    sel.name = src->name;
    sel.hwnd = src->hwnd;
    sel.screen_index = src->screen_index;
    sel.pid = src->pid;
    if (picker_audio_) {
      if (sel.kind == "screen") {
        sel.audio_mode = "system";
        if (picker_filter_voice_) sel.filter_pid = picker_filter_pid_;
      } else if (sel.pid > 0) {
        sel.audio_mode = "app";
      }
    }
    start_share(sel);
  }, true);

  if (picker_tab_ == "screen" && picker_audio_ && picker_filter_voice_ && picker_filter_dropdown_open_ && filter_dropdown_y > 0.0f && !sources_.apps.empty()) {
    std::vector<const DesktopAppInfo*> v_apps, o_apps;
    for (const auto& a : sources_.apps) {
      if (a.voice) v_apps.push_back(&a);
      else o_apps.push_back(&a);
    }
    int rows = (v_apps.empty() ? 0 : 1 + static_cast<int>(v_apps.size())) + (o_apps.empty() ? 0 : 1 + static_cast<int>(o_apps.size()));
    int shown_rows = std::min(8, rows);
    float menu_h = shown_rows * 30.0f + 8.0f;
    D2D1_RECT_F menu{sx, filter_dropdown_y, sr, filter_dropdown_y + menu_h};
    renderer_.draw_shadow_round(menu, 10.0f, 0.22f);
    renderer_.fill_round(menu, 10.0f, t.paper);
    renderer_.stroke_round(menu, 10.0f, t.control_edge, 1.5f);
    float iy = menu.top + 4.0f;
    auto emit_group = [&](const std::string& gname, const std::vector<const DesktopAppInfo*>& list) {
      if (list.empty() || iy + 28.0f > menu.bottom) return;
      renderer_.draw_text(gname, D2D1::RectF(menu.left + 12, iy, menu.right - 8, iy + 24), t.muted, 10.5f, DWRITE_FONT_WEIGHT_BOLD);
      iy += 24.0f;
      for (const auto* a : list) {
        if (iy + 28.0f > menu.bottom) break;
        D2D1_RECT_F opt{menu.left + 4, iy, menu.right - 4, iy + 28};
        bool sel_a = (a->pid == picker_filter_pid_);
        if (sel_a) renderer_.fill_round(opt, 7.0f, t.dark ? mix(t.paper, hex(0x82B1FF), 0.80f) : t.control_selected);
        std::string albl = (a->title.empty() ? a->name : a->title) + (sel_a ? "" : " · " + std::to_string(a->pid));
        renderer_.draw_text(albl, D2D1::RectF(opt.left + 12, opt.top, opt.right - 8, opt.bottom), sel_a ? t.control_selected_ink : t.ink, 11.5f);
        add_hit(opt, [this, pid = a->pid] { picker_filter_pid_ = pid; picker_filter_dropdown_open_ = false; mark_dirty(); });
        iy += 30.0f;
      }
    };
    emit_group(piik::t("capture.voiceApps"), v_apps);
    emit_group(piik::t("capture.otherApps"), o_apps);
  }
}

void AppUI::draw_modal_connection() {
  const Theme& t = theme();
  float W = renderer_.width(), H = renderer_.height();
  float cw = std::min(820.0f, W - 40.0f), ch = 460.0f;
  D2D1_RECT_F card{(W - cw) * 0.5f, (H - ch) * 0.5f, (W + cw) * 0.5f, (H + ch) * 0.5f};
  draw_modal_backdrop(card);

  float px = card.left + 26, pr = card.right - 26;
  renderer_.draw_text(piik::t("conn.detailsSubDesktop"), D2D1::RectF(px, card.top + 20, pr - 40, card.top + 52), t.ink, 20.0f, DWRITE_FONT_WEIGHT_BOLD);
  draw_icon_btn(D2D1::RectF(pr - 34, card.top + 20, pr, card.top + 54), Icon::Close, false, false, [this] { modal_ = Modal::None; mark_dirty(); });

  renderer_.draw_icon(Icon::Tv, px + 8, card.top + 68, 15, t.muted);
  renderer_.draw_text(util::to_upper(current_room_.id), D2D1::RectF(px + 24, card.top + 56, px + 200, card.top + 80), t.muted, 12.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Left, true, true, true);
  std::string state_lbl = rtc_connected_ ? piik::t("conn.mediaConnected") : rtc_connecting_ ? piik::t("setup.connecting") : piik::t("conn.mediaDisconnected");
  float sw = renderer_.measure_text_width(state_lbl, 12.0f);
  renderer_.draw_circle(pr - sw - 12, card.top + 68, 3.8f, rtc_connected_ ? t.live : rtc_connecting_ ? t.busy : t.idle);
  renderer_.draw_text(state_lbl, D2D1::RectF(pr - sw - 4, card.top + 56, pr, card.top + 80), t.muted, 12.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Right);

  LocalVideoStats ls;
  RemoteVideoStats rs;
  {
    std::lock_guard<std::mutex> lock(stats_gate_);
    ls = local_stats_;
    rs = remote_stats_;
  }

  float gap = 14.0f, col_w = (pr - px - gap * 2) / 3.0f;
  float cy = card.top + 92, ch_card = 278.0f;
  auto kv = [&](float x, float w, float y, const std::string& k, const std::string& v) {
    renderer_.draw_text(k, D2D1::RectF(x + 14, y, x + w * 0.50f, y + 24), t.muted, 12.0f);
    renderer_.draw_text(v, D2D1::RectF(x + w * 0.42f, y, x + w - 14, y + 24), t.ink, 12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Right);
  };

  D2D1_RECT_F c1{px, cy, px + col_w, cy + ch_card};
  renderer_.fill_round(c1, 16.0f, t.wall); renderer_.stroke_round(c1, 16.0f, t.line, 1.0f);
  renderer_.draw_icon(Icon::Display, c1.left + 22, c1.top + 26, 15, t.muted);
  renderer_.draw_text(piik::t("conn.localCaptureEncode"), D2D1::RectF(c1.left + 36, c1.top + 14, c1.right - 14, c1.top + 38), t.ink, 13.5f, DWRITE_FONT_WEIGHT_BOLD);
  kv(c1.left, col_w, c1.top + 50, piik::t("conn.resolution"), ls.width > 0 ? std::to_string(ls.width) + "×" + std::to_string(ls.height) : "—");
  kv(c1.left, col_w, c1.top + 78, piik::t("conn.captureSendFps"), util::format_fps(ls.capture_fps) + " / " + util::format_fps(ls.send_fps));
  kv(c1.left, col_w, c1.top + 106, piik::t("conn.encoderFps"), util::format_fps(ls.encoder_fps));
  kv(c1.left, col_w, c1.top + 134, piik::t("conn.codecShort"), codec_label(ls.codec_type));
  kv(c1.left, col_w, c1.top + 162, piik::t("conn.encodeTime"), ls.encode_time_ms > 0 ? std::to_string(ls.encode_time_ms) + " ms" : "—");
  kv(c1.left, col_w, c1.top + 190, piik::t("conn.sendBitrate"), util::format_bitrate(ls.send_bitrate));
  auto* rtc = active_rtc();
  std::string path_lbl = !sharing_ && ls.width == 0 ? piik::t("conn.notSharing") : (ls.d3d11_zero_copy ? piik::t("conn.d3dZeroCopy") : (rtc ? rtc->encoder_path() : "—"));
  renderer_.draw_text(path_lbl, D2D1::RectF(c1.left + 14, c1.top + 228, c1.right - 14, c1.top + 264), ls.d3d11_zero_copy ? t.live : t.muted, 11.5f, DWRITE_FONT_WEIGHT_MEDIUM, TextAlign::Left, false);

  D2D1_RECT_F c2{c1.right + gap, cy, c1.right + gap + col_w, cy + ch_card};
  renderer_.fill_round(c2, 16.0f, t.wall); renderer_.stroke_round(c2, 16.0f, t.line, 1.0f);
  renderer_.draw_icon(Icon::Eye, c2.left + 22, c2.top + 26, 15, t.muted);
  renderer_.draw_text(piik::t("conn.remoteStream"), D2D1::RectF(c2.left + 36, c2.top + 14, c2.right - 14, c2.top + 38), t.ink, 13.5f, DWRITE_FONT_WEIGHT_BOLD);
  kv(c2.left, col_w, c2.top + 50, piik::t("conn.resolution"), rs.width > 0 ? std::to_string(rs.width) + "×" + std::to_string(rs.height) : "—");
  kv(c2.left, col_w, c2.top + 78, piik::t("conn.decodeFps"), util::format_fps(rs.decode_fps));
  kv(c2.left, col_w, c2.top + 106, piik::t("conn.renderFpsShort"), util::format_fps(rs.render_fps));
  kv(c2.left, col_w, c2.top + 134, piik::t("conn.recvBitrate"), util::format_bitrate(rs.receive_bitrate));
  kv(c2.left, col_w, c2.top + 162, piik::t("conn.e2eLatency"), rs.e2e_delay_ms > 0 ? std::to_string(rs.e2e_delay_ms) + " ms" : "—");
  renderer_.draw_text(rs.width > 0 ? piik::t("conn.remoteActive") : piik::t("conn.notWatchingDesktop"), D2D1::RectF(c2.left + 14, c2.top + 228, c2.right - 14, c2.top + 264), t.muted, 11.5f);

  D2D1_RECT_F c3{c2.right + gap, cy, pr, cy + ch_card};
  renderer_.fill_round(c3, 16.0f, t.wall); renderer_.stroke_round(c3, 16.0f, t.line, 1.0f);
  renderer_.draw_icon(Icon::Network, c3.left + 22, c3.top + 26, 15, t.muted);
  renderer_.draw_text(piik::t("conn.resourcesNetwork"), D2D1::RectF(c3.left + 36, c3.top + 14, c3.right - 14, c3.top + 38), t.ink, 13.5f, DWRITE_FONT_WEIGHT_BOLD);
  char mb[32], cp[32];
  std::snprintf(mb, sizeof(mb), "%.1f MB", mem_mb_);
  std::snprintf(cp, sizeof(cp), "%.1f%%", cpu_pct_);
  kv(c3.left, col_w, c3.top + 50, piik::t("conn.workingSet"), mb);
  kv(c3.left, col_w, c3.top + 78, piik::t("conn.processCpu"), cp);
  kv(c3.left, col_w, c3.top + 106, piik::t("conn.rtt"), ls.rtt_ms > 0 ? std::to_string(ls.rtt_ms) + " ms" : "—");
  kv(c3.left, col_w, c3.top + 134, piik::t("common.provider"), provider_label(current_room_.provider));

  renderer_.draw_text(piik::t("conn.statsRefreshNote"), D2D1::RectF(px, card.bottom - 58, pr - 170, card.bottom - 20), t.muted, 11.5f);
  draw_button(D2D1::RectF(pr - 154, card.bottom - 60, pr, card.bottom - 20), piik::t("help.exportDiagJson"), Icon::Download, true, false, false, false, [this] { export_diagnostics(); }, true);
}

void AppUI::draw_modal_members() {
  const Theme& t = theme();
  float W = renderer_.width(), H = renderer_.height();
  float ch = std::min(480.0f, 114.0f + std::max(1.0f, static_cast<float>(participants_.size())) * 58.0f);
  D2D1_RECT_F card{(W - 460) * 0.5f, (H - ch) * 0.5f, (W + 460) * 0.5f, (H + ch) * 0.5f};
  draw_modal_backdrop(card);
  float px = card.left + 26, pr = card.right - 26, y = card.top + 22;
  renderer_.draw_text(piik::t("room.membersCountBullet", {{"count", std::to_string(participants_.size())}}), D2D1::RectF(px, y, pr - 44, y + 32), t.ink, 20.0f, DWRITE_FONT_WEIGHT_BOLD);
  draw_icon_btn(D2D1::RectF(pr - 36, y, pr, y + 36), Icon::Close, false, false, [this] { modal_ = Modal::None; mark_dirty(); });
  y += 50;
  for (const auto& p : participants_) {
    D2D1_RECT_F row{px, y, pr, y + 54};
    bool sel = (p.uid == selected_uid_);
    bool hov = pt_in_rect(mouse_x_, mouse_y_, row);
    if (sel) {
      renderer_.fill_round(row, 12.0f, D2D1::ColorF(t.ink.r, t.ink.g, t.ink.b, 0.14f));
    } else if (hov) {
      renderer_.fill_round(row, 12.0f, D2D1::ColorF(t.ink.r, t.ink.g, t.ink.b, 0.07f));
    }
    float nw = 0;
    draw_name_tag(row.left + 12, row.top + 7, p.name + (p.uid == my_uid_ ? piik::t("common.youSuffix") : ""), std::to_string(p.uid), nw);
    renderer_.draw_text(std::string(p.sharing ? piik::t("common.sharing") : piik::t("common.online")) + (p.is_owner ? piik::t("room.memberStatusHost") : ""), D2D1::RectF(row.left + nw + 18, row.top, row.right - 12, row.bottom), t.ink, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Right);
    add_hit(row, [this, uid = p.uid] { select_participant(uid); modal_ = Modal::None; mark_dirty(); });
    y += 58;
  }
}

void AppUI::draw_modal_help() {
  const Theme& t = theme();
  float W = renderer_.width(), H = renderer_.height();
  float cw = std::min(520.0f, W - 28.0f);
  float natural_ch = show_troubleshoot_ ? 718.0f : 532.0f;
  float ch = std::min(H - 28.0f, natural_ch);
  D2D1_RECT_F card{(W - cw) * 0.5f, (H - ch) * 0.5f, (W + cw) * 0.5f, (H + ch) * 0.5f};
  draw_modal_backdrop(card);

  float px = card.left + 26, pr = card.right - 26, cx = (px + pr) * 0.5f;
  renderer_.draw_text(piik::t("help.title"), D2D1::RectF(px, card.top + 22, pr - 44, card.top + 54), t.ink, 20.0f, DWRITE_FONT_WEIGHT_BOLD);
  draw_icon_btn(D2D1::RectF(pr - 36, card.top + 22, pr, card.top + 58), Icon::Close, false, false, [this] { modal_ = Modal::None; mark_dirty(); });

  D2D1_RECT_F body_r{card.left + 4.0f, card.top + 64.0f, card.right - 4.0f, card.bottom - 12.0f};
  float body_h = body_r.bottom - body_r.top;
  max_modal_scroll_ = std::max(0.0f, (natural_ch - 76.0f) - body_h);
  modal_scroll_ = std::clamp(modal_scroll_, 0.0f, max_modal_scroll_);
  renderer_.set_clip(body_r);

  float y = body_r.top + 8.0f - modal_scroll_;
  renderer_.draw_brand_mark(cx, y + 30.0f, 60.0f, t.ink, brand_anim_sec_, t.dark);
  y += 70.0f;

  float bw = renderer_.measure_text_width("Piik-RTC", 15.0f, DWRITE_FONT_WEIGHT_BOLD);
  float line_w = bw + 8.0f + 28.0f;
  float lx = cx - line_w * 0.5f;
  renderer_.draw_text("Piik-RTC", D2D1::RectF(lx, y, lx + bw + 4.0f, y + 28.0f), t.ink, 15.0f, DWRITE_FONT_WEIGHT_BOLD);
  D2D1_RECT_F gh_btn{lx + bw + 8.0f, y, lx + bw + 36.0f, y + 28.0f};
  bool gh_hov = pt_in_rect(mouse_x_, mouse_y_, gh_btn);
  if (gh_hov) renderer_.fill_round(gh_btn, 14.0f, t.wall);
  renderer_.stroke_round(gh_btn, 14.0f, gh_hov ? t.control_edge : t.line, 1.0f);
  renderer_.draw_icon(Icon::GitHub, (gh_btn.left + gh_btn.right) * 0.5f, (gh_btn.top + gh_btn.bottom) * 0.5f, 16.0f, gh_hov ? t.ink : t.muted);
  if (gh_btn.bottom > body_r.top && gh_btn.top < body_r.bottom) {
    add_hit(gh_btn, [] { open_url("https://github.com/Nth2Miss/Piik-RTC"); });
    add_tooltip(gh_btn, piik::t("help.viewSourceAria"));
  }
  y += 42.0f;

  auto para = [&](const std::string& text, float h) {
    renderer_.draw_text(text, D2D1::RectF(px, y, pr, y + h), t.ink, 12.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Left, false);
    y += h + 10.0f;
  };
  para(piik::t("help.intro1"), 38.0f);
  para(piik::t("help.intro2"), 38.0f);
  para(piik::t("help.desktopSharingFull"), 58.0f);
  para(piik::t("help.emptyRoomAutoClose"), 24.0f);
  y += 4.0f;

  float tools_gap = 8.0f;
  float avail_tools = pr - px - tools_gap * 3.0f;
  float w1 = avail_tools * 0.22f, w2 = avail_tools * 0.24f, w3 = avail_tools * 0.29f, w4 = avail_tools * 0.25f;
  float tx0 = px;
  draw_button(D2D1::RectF(tx0, y, tx0 + w1, y + 48), piik::t("header.statusShort"), Icon::Gauge, false, false, false, false, [this] {
    modal_ = Modal::None;
    status_return_view_ = view_;
    status_scroll_ = 0.0f;
    target_status_scroll_ = 0.0f;
    view_ = View::Status;
    refresh_service_status();
    mark_dirty();
  }, true);
  tx0 += w1 + tools_gap;
  draw_button(D2D1::RectF(tx0, y, tx0 + w2, y + 48), piik::t("header.addOns"), Icon::Download, false, false, false, false, [this] { modal_ = Modal::NativeComponents; show_troubleshoot_ = false; mark_dirty(); }, true);
  tx0 += w2 + tools_gap;
  draw_button(D2D1::RectF(tx0, y, tx0 + w3, y + 48), piik::t("help.troubleshoot"), Icon::Help, false, false, false, false, [this] { show_troubleshoot_ = !show_troubleshoot_; mark_dirty(); }, true);
  tx0 += w3 + tools_gap;
  draw_button(D2D1::RectF(tx0, y, pr, y + 48), piik::t("help.diagnostics"), Icon::Network, false, false, false, false, [this] { export_diagnostics(); }, true);
  y += 62.0f;

  if (show_troubleshoot_) {
    D2D1_RECT_F tb{px, y, pr, y + 158.0f};
    renderer_.fill_round(tb, 14.0f, t.wall);
    renderer_.stroke_round(tb, 14.0f, t.line, 1.0f);
    renderer_.draw_text(
        piik::t("help.desktopTroubleshootAll"),
        D2D1::RectF(tb.left + 14, tb.top + 10, tb.right - 14, tb.bottom - 10), t.muted, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Left, false);
    y += 170.0f;
  }

  renderer_.draw_text(piik::t("setup.versionLine", {{"server", server_version_.empty() ? "—" : server_version_}, {"desktop", PIIK_APP_VERSION}}), D2D1::RectF(px, y, pr, y + 20), t.muted, 11.0f);
  y += 24.0f;
  D2D1_RECT_F mit_r{px, y, px + 260, y + 24};
  renderer_.draw_text(piik::t("help.footerCredit"), mit_r, t.action_text, 12.5f);
  if (mit_r.bottom > body_r.top && mit_r.top < body_r.bottom) {
    add_hit(mit_r, [] { open_url("https://github.com/TNTcraftHIM/Piik"); });
  }
  renderer_.pop_clip();
}

void AppUI::draw_modal_remove() {
  const Theme& t = theme();
  float W = renderer_.width(), H = renderer_.height();
  D2D1_RECT_F card{(W - 460) * 0.5f, (H - 224) * 0.5f, (W + 460) * 0.5f, (H + 224) * 0.5f};
  draw_modal_backdrop(card);
  float px = card.left + 26, pr = card.right - 26;
  renderer_.draw_text(piik::t("room.closeConfirmTitle"), D2D1::RectF(px, card.top + 22, pr - 44, card.top + 54), t.ink, 20.0f, DWRITE_FONT_WEIGHT_BOLD);
  draw_icon_btn(D2D1::RectF(pr - 36, card.top + 22, pr, card.top + 58), Icon::Close, false, false, [this] { modal_ = Modal::None; mark_dirty(); });
  renderer_.draw_text(piik::t("room.closeConfirmBody", {{"name", removing_room_.name}}), D2D1::RectF(px, card.top + 68, pr, card.top + 124), t.muted, 13.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Left, false);
  renderer_.draw_line(px, card.bottom - 74, pr, card.bottom - 74, t.line, 1.0f);
  draw_button(D2D1::RectF(px, card.bottom - 60, px + 104, card.bottom - 18), piik::t("common.cancel"), Icon::Close, false, false, false, false, [this] { modal_ = Modal::None; mark_dirty(); }, true);
  draw_button(D2D1::RectF(pr - 124, card.bottom - 60, pr, card.bottom - 18), piik::t("room.closeConfirmBtn"), Icon::Stop, false, true, false, busy_.load(), [this] { remove_room(removing_room_); }, true);
}

void AppUI::draw_progress_bar(const D2D1_RECT_F& r, float progress) {
  const Theme& t = theme();
  renderer_.fill_round(r, (r.bottom - r.top) * 0.5f, t.wall);
  renderer_.stroke_round(r, (r.bottom - r.top) * 0.5f, t.line, 1.0f);
  float w = r.right - r.left;
  float h = r.bottom - r.top;
  if (progress >= 0.0f) {
    float p = std::clamp(progress, 0.0f, 1.0f);
    if (p > 0.005f) {
      D2D1_RECT_F fill{r.left, r.top, r.left + std::max(h, w * p), r.bottom};
      renderer_.fill_round(fill, h * 0.5f, t.live);
    }
  } else {
    float t_phase = std::fmod(static_cast<float>(util::now_ms() % 1400) / 1400.0f, 1.0f);
    float seg_w = w * 0.28f;
    float x0 = r.left + (w + seg_w) * t_phase - seg_w;
    D2D1_RECT_F fill{std::max(r.left, x0), r.top, std::min(r.right, x0 + seg_w), r.bottom};
    if (fill.right > fill.left + 2.0f) renderer_.fill_round(fill, h * 0.5f, t.action);
    mark_dirty();
  }
}

void AppUI::draw_modal_update() {
  const Theme& t = theme();
  float W = renderer_.width(), H = renderer_.height();
  float cw = std::min(480.0f, W - 28.0f);
  float ch = update_kind_ == UpdateDialogKind::Checking ? 168.0f : (update_kind_ == UpdateDialogKind::Installing ? 268.0f : 254.0f);
  D2D1_RECT_F card{(W - cw) * 0.5f, (H - ch) * 0.5f, (W + cw) * 0.5f, (H + ch) * 0.5f};
  draw_modal_backdrop(card);

  float px = card.left + 26, pr = card.right - 26;
  std::string title = update_kind_ == UpdateDialogKind::Available
                          ? piik::t("updater.newVersionTitle", {{"version", update_latest_version_}})
                          : (update_kind_ == UpdateDialogKind::BlockedVersion
                                 ? piik::t("updater.versionReqTitleShort")
                                 : (update_kind_ == UpdateDialogKind::Installing ? piik::t("updater.updatingToTitle", {{"version", update_latest_version_}}) : piik::t("updater.checkUpdates")));
  renderer_.draw_text(title, D2D1::RectF(px, card.top + 22, pr - 44, card.top + 54), t.ink, 20.0f, DWRITE_FONT_WEIGHT_BOLD);
  draw_icon_btn(D2D1::RectF(pr - 36, card.top + 22, pr, card.top + 58), Icon::Close, false, false, [this] {
    if (update_kind_ == UpdateDialogKind::Installing) {
      update_cancel_.store(true);
      update_busy_ = false;
    }
    modal_ = Modal::None;
    mark_dirty();
  });

  if (update_kind_ == UpdateDialogKind::Checking) {
    renderer_.draw_text(piik::t("updater.checkingUpdates"), D2D1::RectF(px, card.top + 78, pr, card.top + 114), t.muted, 13.5f);
    return;
  }

  bool is_err = (update_kind_ == UpdateDialogKind::Error || update_kind_ == UpdateDialogKind::BlockedVersion);
  D2D1_COLOR_F tone = is_err ? (update_kind_ == UpdateDialogKind::BlockedVersion ? t.action : t.danger) : t.live;
  D2D1_RECT_F icon_r{px, card.top + 68, px + 48, card.top + 116};
  renderer_.fill_round(icon_r, 14.0f, mix(tone, t.wall2, 0.14f));
  renderer_.draw_icon(update_kind_ == UpdateDialogKind::Error ? Icon::Alert : Icon::Download, icon_r.left + 24, icon_r.top + 24, 22.0f, tone, 2.0f);

  std::string upd_badge = piik::t("updater.badge");
  float uw_b = std::max(64.0f, renderer_.measure_text_width(upd_badge, 10.5f, DWRITE_FONT_WEIGHT_BOLD) + 14.0f);
  D2D1_RECT_F badge{icon_r.right + 14, card.top + 68, icon_r.right + 14 + uw_b, card.top + 86};
  renderer_.fill_round(badge, 9.0f, D2D1::ColorF(tone.r, tone.g, tone.b, 0.16f));
  renderer_.draw_text(upd_badge, badge, tone, 10.5f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Center);

  std::string heading = update_kind_ == UpdateDialogKind::Error
                            ? piik::t("updater.updateFailedHeading")
                            : (update_kind_ == UpdateDialogKind::BlockedVersion
                                   ? piik::t("room.roomRequiredHint", {{"version", update_blocked_min_}})
                                   : (update_kind_ == UpdateDialogKind::Installing
                                          ? (update_progress_stage_.empty() ? piik::t("updater.downloadingUpdate") : update_progress_stage_)
                                          : (update_kind_ == UpdateDialogKind::Available ? piik::t("updater.availableHeadingLower") : piik::t("updater.latestHeadingShort"))));
  renderer_.draw_text(heading, D2D1::RectF(icon_r.right + 14, card.top + 90, pr, card.top + 118), t.ink, 16.0f, DWRITE_FONT_WEIGHT_BOLD);

  if (update_kind_ == UpdateDialogKind::Installing) {
    draw_progress_bar(D2D1::RectF(px, card.top + 136, pr, card.top + 146), update_progress_);
    std::string stat = update_progress_ >= 0.0f ? (std::to_string(static_cast<int>(std::round(update_progress_ * 100.0f))) + "%") : piik::t("common.probing");
    if (update_speed_bps_ > 1024.0) {
      char buf[64];
      std::snprintf(buf, sizeof(buf), " · %.1f MB/s", update_speed_bps_ / (1024.0 * 1024.0));
      stat += buf;
    }
    renderer_.draw_text(stat, D2D1::RectF(px, card.top + 154, pr, card.top + 178), t.muted, 12.0f);
    draw_button(D2D1::RectF(pr - 110, card.bottom - 60, pr, card.bottom - 18), piik::t("common.cancelUpdate"), Icon::Close, false, false, false, false, [this] {
      update_cancel_.store(true);
      update_busy_ = false;
      modal_ = Modal::None;
      mark_dirty();
    }, true);
    return;
  }

  std::string body;
  if (update_kind_ == UpdateDialogKind::Error) {
    body = update_error_.empty() ? piik::t("updater.fetchOrVerifyFailed") : update_error_;
  } else if (update_kind_ == UpdateDialogKind::BlockedVersion) {
    body = piik::t("updater.blockedBodyDesktop", {{"room", update_blocked_room_}, {"min", update_blocked_min_}, {"current", PIIK_APP_VERSION}});
  } else if (update_kind_ == UpdateDialogKind::Available) {
    body = piik::t("updater.availableBodyDesktop", {{"current", PIIK_APP_VERSION}, {"latest", update_latest_version_}});
  } else {
    body = piik::t("updater.alreadyLatest", {{"current", PIIK_APP_VERSION}});
  }
  renderer_.draw_text(body, D2D1::RectF(px, card.top + 130, pr, card.bottom - 72), t.muted, 12.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Left, false);

  if (update_kind_ == UpdateDialogKind::Latest) {
    draw_button(D2D1::RectF(pr - 102, card.bottom - 60, pr, card.bottom - 18), piik::t("common.close"), Icon::Close, false, false, false, false, [this] { modal_ = Modal::None; mark_dirty(); }, true);
  } else if (update_kind_ == UpdateDialogKind::Error) {
    draw_button(D2D1::RectF(pr - 234, card.bottom - 60, pr - 134, card.bottom - 18), piik::t("common.close"), Icon::Close, false, false, false, false, [this] { modal_ = Modal::None; mark_dirty(); }, true);
    if (!update_info_.release.asset_urls.empty()) {
      draw_button(D2D1::RectF(pr - 124, card.bottom - 60, pr, card.bottom - 18), piik::t("updater.retryDownloadShort"), Icon::Refresh, true, false, false, false, [this] { start_update_install(); }, true);
    } else {
      draw_button(D2D1::RectF(pr - 124, card.bottom - 60, pr, card.bottom - 18), piik::t("updater.retryCheckShort"), Icon::Refresh, true, false, false, false, [this] { check_update(true); }, true);
    }
  } else if (update_kind_ == UpdateDialogKind::BlockedVersion) {
    draw_button(D2D1::RectF(pr - 244, card.bottom - 60, pr - 134, card.bottom - 18), piik::t("common.laterAlt"), Icon::Close, false, false, false, false, [this] { modal_ = Modal::None; mark_dirty(); }, true);
    if (update_info_.state == "available" && !update_info_.release.asset_urls.empty()) {
      draw_button(D2D1::RectF(pr - 124, card.bottom - 60, pr, card.bottom - 18), piik::t("updater.updateNow"), Icon::Download, true, false, false, false, [this] { start_update_install(); }, true);
    } else {
      draw_button(D2D1::RectF(pr - 124, card.bottom - 60, pr, card.bottom - 18), piik::t("common.download"), Icon::Download, true, false, false, false, [this] {
        open_url(update_download_url_.empty() ? "https://github.com/Nth2Miss/Piik-RTC/releases/latest" : update_download_url_);
        modal_ = Modal::None;
        mark_dirty();
      }, true);
    }
  } else if (update_kind_ == UpdateDialogKind::Available) {
    draw_button(D2D1::RectF(pr - 244, card.bottom - 60, pr - 134, card.bottom - 18), piik::t("common.later"), Icon::Close, false, false, false, false, [this] { modal_ = Modal::None; mark_dirty(); }, true);
    draw_button(D2D1::RectF(pr - 124, card.bottom - 60, pr, card.bottom - 18), piik::t("updater.updateNow"), Icon::Download, true, false, false, false, [this] { start_update_install(); }, true);
  }
}

void AppUI::draw_modal_native_install() {
  const Theme& t = theme();
  const rtc::RuntimeSpec* spec = rtc::NativeRuntime::spec_for(native_provider_);
  std::string title_lbl = spec ? rtc::NativeRuntime::status(native_provider_).title : piik::t("native.addonGeneric");
  std::string size_lbl = spec ? rtc::NativeRuntime::status(native_provider_).size_hint : "";

  float W = renderer_.width(), H = renderer_.height();
  float cw = std::min(480.0f, W - 28.0f);
  float ch = 264.0f;
  D2D1_RECT_F card{(W - cw) * 0.5f, (H - ch) * 0.5f, (W + cw) * 0.5f, (H + ch) * 0.5f};
  draw_modal_backdrop(card);

  float px = card.left + 26, pr = card.right - 26;
  renderer_.draw_text(piik::t("native.runtimeInstallTitle"), D2D1::RectF(px, card.top + 22, pr - 44, card.top + 54), t.ink, 20.0f, DWRITE_FONT_WEIGHT_BOLD);
  draw_icon_btn(D2D1::RectF(pr - 36, card.top + 22, pr, card.top + 58), Icon::Close, false, false, [this] {
    if (native_stage_ == NativeInstallStage::Downloading) native_cancel_.store(true);
    bool had_pending_room = native_has_pending_room_;
    native_has_pending_room_ = false;
    modal_ = Modal::None;
    if (had_pending_room) refresh_rooms();
    mark_dirty();
  });

  bool is_err = (native_stage_ == NativeInstallStage::Error);
  D2D1_COLOR_F tone = is_err ? t.danger : t.action;
  D2D1_RECT_F icon_r{px, card.top + 68, px + 48, card.top + 116};
  renderer_.fill_round(icon_r, 14.0f, mix(tone, t.wall2, 0.14f));
  renderer_.draw_icon(is_err ? Icon::Alert : Icon::Download, icon_r.left + 24, icon_r.top + 24, 22.0f, tone, 2.0f);

  std::string nbadge_lbl = piik::t("native.onDemandBadge");
  float nbw = std::max(66.0f, renderer_.measure_text_width(nbadge_lbl, 10.5f, DWRITE_FONT_WEIGHT_BOLD) + 14.0f);
  D2D1_RECT_F badge{icon_r.right + 14, card.top + 68, icon_r.right + 14 + nbw, card.top + 86};
  renderer_.fill_round(badge, 9.0f, D2D1::ColorF(tone.r, tone.g, tone.b, 0.16f));
  renderer_.draw_text(nbadge_lbl, badge, tone, 10.5f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Center);

  std::string heading = is_err ? piik::t("native.installFailedHeading", {{"title", title_lbl}})
                               : (native_stage_ == NativeInstallStage::Downloading
                                      ? (native_progress_stage_.empty() ? piik::t("native.installingNamed", {{"title", title_lbl}}) : native_progress_stage_)
                                      : piik::t("native.downloadNamed", {{"title", title_lbl}}));
  renderer_.draw_text(heading, D2D1::RectF(icon_r.right + 14, card.top + 90, pr, card.top + 118), t.ink, 16.0f, DWRITE_FONT_WEIGHT_BOLD);

  if (native_stage_ == NativeInstallStage::Downloading) {
    draw_progress_bar(D2D1::RectF(px, card.top + 136, pr, card.top + 146), native_progress_);
    std::string stat = native_progress_ >= 0.0f ? (std::to_string(static_cast<int>(std::round(native_progress_ * 100.0f))) + "%") : piik::t("common.preparing");
    if (native_total_bytes_ > 0) {
      char buf[96];
      std::snprintf(buf, sizeof(buf), " · %.1f / %.1f MB",
                    static_cast<double>(native_downloaded_bytes_) / (1024.0 * 1024.0),
                    static_cast<double>(native_total_bytes_) / (1024.0 * 1024.0));
      stat += buf;
    }
    if (native_speed_bps_ > 1024.0) {
      char sbuf[48];
      std::snprintf(sbuf, sizeof(sbuf), " · %.1f MB/s", native_speed_bps_ / (1024.0 * 1024.0));
      stat += sbuf;
    }
    renderer_.draw_text(stat, D2D1::RectF(px, card.top + 154, pr, card.top + 178), t.muted, 12.0f);
    draw_button(D2D1::RectF(pr - 102, card.bottom - 60, pr, card.bottom - 18), piik::t("common.cancel"), Icon::Close, false, false, false, false, [this] {
      native_cancel_.store(true);
      modal_ = Modal::None;
      mark_dirty();
    }, true);
    return;
  }

  std::string body = is_err
                         ? (native_error_.empty() ? piik::t("native.downloadOrVerifyFailed") : native_error_)
                         : piik::t("native.installPromptBody", {{"provider", provider_label(native_provider_)}, {"size", size_lbl}});
  renderer_.draw_text(body, D2D1::RectF(px, card.top + 130, pr, card.bottom - 72), t.muted, 12.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Left, false);

  if (is_err) {
    draw_button(D2D1::RectF(pr - 224, card.bottom - 60, pr - 124, card.bottom - 18), piik::t("common.cancel"), Icon::Close, false, false, false, false, [this] {
      native_has_pending_room_ = false;
      modal_ = Modal::None;
      mark_dirty();
    }, true);
    draw_button(D2D1::RectF(pr - 114, card.bottom - 60, pr, card.bottom - 18), piik::t("native.retryInstall"), Icon::Refresh, true, false, false, false, [this] {
      start_native_install();
    }, true);
  } else {
    draw_button(D2D1::RectF(pr - 246, card.bottom - 60, pr - 144, card.bottom - 18), piik::t("native.skipInstall"), Icon::Close, false, false, false, false, [this] {
      bool had_pending_room = native_has_pending_room_;
      native_has_pending_room_ = false;
      modal_ = Modal::None;
      if (had_pending_room) refresh_rooms();
      mark_dirty();
    }, true);
    draw_button(D2D1::RectF(pr - 134, card.bottom - 60, pr, card.bottom - 18), piik::t("native.installNowAlt"), Icon::Download, true, false, false, false, [this] {
      start_native_install();
    }, true);
  }
}

void AppUI::render() {
  dirty_.store(false);
  any_anim_active_ = false;
  hits_.clear();
  sliders_.clear();
  tooltips_.clear();

  bool glow = (view_ == View::Setup || view_ == View::Auth || view_ == View::Welcome);
  renderer_.begin_frame(theme(), glow);

  switch (view_) {
    case View::Setup: draw_setup(); break;
    case View::Auth: draw_auth(); break;
    case View::Welcome: draw_welcome(); break;
    case View::Lobby: draw_lobby(); break;
    case View::Status: draw_status_page(); break;
    case View::Room: draw_room(); break;
  }

  switch (modal_) {
    case Modal::CreateRoom:
    case Modal::EditRoom: draw_modal_create_edit(); break;
    case Modal::JoinInvite: draw_modal_join_invite(); break;
    case Modal::Settings: draw_modal_settings(); break;
    case Modal::NativeComponents: draw_modal_native_components(); break;
    case Modal::CapturePicker: draw_modal_capture(); break;
    case Modal::Connection: draw_modal_connection(); break;
    case Modal::Members: draw_modal_members(); break;
    case Modal::Help: draw_modal_help(); break;
    case Modal::RemoveRoom: draw_modal_remove(); break;
    case Modal::Update: draw_modal_update(); break;
    case Modal::NativeInstall: draw_modal_native_install(); break;
    default: break;
  }
  renderer_.pop_transform();

  draw_notice();
  draw_active_tooltip();
  renderer_.end_frame();
  sync_native_input();
}

std::string* AppUI::focused_value() {
  if (focused_input_ == "server") return config_.server_locked ? nullptr : &server_input_;
  if (focused_input_ == "auth_user") return &auth_user_;
  if (focused_input_ == "auth_pass") return &auth_pass_;
  if (focused_input_ == "username") return &name_input_;
  if (focused_input_ == "search") return &search_query_;
  if (focused_input_ == "room_name") return &edit_name_;
  if (focused_input_ == "room_desc") return &edit_desc_;
  if (focused_input_ == "invite") return &invite_input_;
  return nullptr;
}

void AppUI::on_mouse_move(float x, float y) {
  mouse_x_ = x;
  mouse_y_ = y;
  bool over_btn = false;
  bool over_inp = false;
  for (auto it = hits_.rbegin(); it != hits_.rend(); ++it) {
    if (pt_in_rect(x, y, it->rect)) {
      if (it->is_input) { over_inp = true; break; }
      if (it->hand_cursor) { over_btn = true; break; }
    }
  }
  over_interactive_ = over_btn;
  over_input_ = over_inp;
  if (dragging_slider_active_) {
    float frac = std::clamp((x - dragging_slider_.rect.left) / std::max(1.0f, dragging_slider_.rect.right - dragging_slider_.rect.left), 0.0f, 1.0f);
    int v = dragging_slider_.min_val + static_cast<int>(std::lround(frac * (dragging_slider_.max_val - dragging_slider_.min_val)));
    if (dragging_slider_.on_change) dragging_slider_.on_change(v);
    mark_dirty();
    return;
  }
  mark_dirty();
}

void AppUI::on_mouse_down(float x, float y) {
  mouse_x_ = x;
  mouse_y_ = y;
  mouse_down_ = true;
  for (auto it = sliders_.rbegin(); it != sliders_.rend(); ++it) {
    if (pt_in_rect(x, y, it->rect)) {
      dragging_slider_ = *it;
      dragging_slider_active_ = true;
      float frac = std::clamp((x - dragging_slider_.rect.left) / std::max(1.0f, dragging_slider_.rect.right - dragging_slider_.rect.left), 0.0f, 1.0f);
      int v = dragging_slider_.min_val + static_cast<int>(std::lround(frac * (dragging_slider_.max_val - dragging_slider_.min_val)));
      if (dragging_slider_.on_change) dragging_slider_.on_change(v);
      mark_dirty();
      return;
    }
  }
  for (auto it = hits_.rbegin(); it != hits_.rend(); ++it) {
    if (pt_in_rect(x, y, it->rect)) {
      if (it->is_input) {
        focused_input_ = it->input_id;
        native_click_pending_ = true;
        native_click_x_ = x;
        native_click_y_ = y;
      }
      if (!it->is_input) focused_input_.clear();
      auto fn = it->on_click;
      if (fn) fn();
      mark_dirty();
      return;
    }
  }
  focused_input_.clear();
  invite_popover_open_ = false;
  picker_filter_dropdown_open_ = false;
  mark_dirty();
}

void AppUI::on_mouse_up(float, float) {
  mouse_down_ = false;
  dragging_slider_active_ = false;
  mark_dirty();
}

void AppUI::on_mouse_wheel(float delta) {
  if (modal_ == Modal::CapturePicker) {
    if (max_picker_scroll_ <= 0.5f) { picker_scroll_ = 0.0f; target_picker_scroll_ = 0.0f; return; }
    float next = std::clamp(target_picker_scroll_ - delta * 64.0f, 0.0f, max_picker_scroll_);
    if (next != target_picker_scroll_) { target_picker_scroll_ = next; mark_dirty(); }
  } else if (modal_ == Modal::Settings || modal_ == Modal::Help) {
    if (max_modal_scroll_ <= 0.5f) { modal_scroll_ = 0.0f; target_modal_scroll_ = 0.0f; return; }
    float next = std::clamp(target_modal_scroll_ - delta * 64.0f, 0.0f, max_modal_scroll_);
    if (next != target_modal_scroll_) { target_modal_scroll_ = next; mark_dirty(); }
  } else if (modal_ == Modal::None && view_ == View::Lobby) {
    if (max_lobby_scroll_ <= 0.5f) { lobby_scroll_ = 0.0f; target_lobby_scroll_ = 0.0f; return; }
    float next = std::clamp(target_lobby_scroll_ - delta * 64.0f, 0.0f, max_lobby_scroll_);
    if (next != target_lobby_scroll_) { target_lobby_scroll_ = next; mark_dirty(); }
  } else if (modal_ == Modal::None && view_ == View::Status) {
    if (max_status_scroll_ <= 0.5f) { status_scroll_ = 0.0f; target_status_scroll_ = 0.0f; return; }
    float next = std::clamp(target_status_scroll_ - delta * 64.0f, 0.0f, max_status_scroll_);
    if (next != target_status_scroll_) { target_status_scroll_ = next; mark_dirty(); }
  }
}

void AppUI::on_char(wchar_t ch) {
  // All text editing (including IME, selection, undo and clipboard) is handled
  // by the focused native EDIT window.
  (void)ch;
}

void AppUI::on_key_down(WPARAM key) {
  if (key == VK_ESCAPE) {
    handle_escape();
  } else if (key == VK_TAB) {
    cycle_native_input((GetKeyState(VK_SHIFT) & 0x8000) != 0);
  } else if (key == VK_RETURN) {
    submit_native_input();
  }
}

}  // namespace piik::ui
