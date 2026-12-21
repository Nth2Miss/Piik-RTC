#include "app_ui.hpp"
#include <commdlg.h>
#include <dwmapi.h>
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
  if (u.status == "loading") return "正在查询…";
  if (u.status == "unconfigured") return "尚未配置查询凭据";
  if (u.status == "auth_expired") return "控制台登录已失效";
  if (u.status == "forbidden") return "缺少用量查询权限";
  if (u.status == "unavailable") return "余量查询暂未接入";
  return "查询失败或数据无法换算";
}

std::string codec_label(int codec_type) {
  if (codec_type == 1) return "H.264";
  if (codec_type == 2) return "ByteVC1 (H.265)";
  return "—";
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

}  // namespace

AppUI::AppUI(HWND hwnd, AppConfig config) : hwnd_(hwnd), config_(std::move(config)) {
  server_input_ = config_.server_url.empty() ? "http://localhost:3000" : config_.server_url;
  name_input_ = config_.username;
  auth_remember_ = config_.remember_auth;
  draft_prefs_ = config_.prefs;
}

AppUI::~AppUI() {
  shutdown();
}

bool AppUI::init(int width, int height) {
  if (!renderer_.init(hwnd_, width, height)) return false;
  wgc_ = new capture::WgcCapture(renderer_.d3d_device(), renderer_.d3d_context());
  mem_mb_ = util::process_memory_mb();
  cpu_pct_ = util::process_cpu_percent();
  if (!config_.server_url.empty()) {
    connect_server(config_.server_url);
  } else {
    view_ = View::Setup;
    focused_input_ = "server";
  }
  return true;
}

void AppUI::shutdown() {
  if (shutting_down_.exchange(true)) return;
  stop_share();
  ws_.disconnect();
  volc_.leave();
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
  mark_dirty();
}

void AppUI::set_dpi(UINT dpi) {
  renderer_.set_dpi(dpi);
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
  mark_dirty();
}

void AppUI::tick() {
  drain_ui_queue();
  int64_t now = util::now_ms();
  anim_time_ += 0.016f;

  if (!notice_msg_.empty() && now >= notice_until_ms_) {
    notice_msg_.clear();
    mark_dirty();
  }

  // Keep animations alive when connecting / loading
  if (rtc_connecting_ || sources_loading_ || (!active_remote_stream_.empty() && !paused_) || (sharing_ && selected_uid_ == my_uid_ && !paused_)) {
    mark_dirty();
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
    inline_error_ = "请输入有效的 http:// 或 https:// 服务器地址。";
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
    if (shutting_down_.load()) return;
    post_ui([this, origin, cfg] {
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
        inline_error_ = cfg.error.empty() ? "无法连接服务器。" : cfg.error;
        mark_dirty();
        return;
      }
      auto j = cfg.json();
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
    inline_error_ = "请输入密码。";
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
        inline_error_ = "用户名或密码不正确，请重新输入。";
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
      const auto& arr = resp.json()["rooms"].as_array();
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
      mark_dirty();
    });
  }).detach();
}

void AppUI::save_room() {
  bool editing = (modal_ == Modal::EditRoom);
  if (editing && util::trim(edit_name_).empty()) {
    show_notice("请输入房间名称。", true);
    return;
  }
  if (!editing && status_.find(edit_provider_).is_low_balance()) {
    show_notice("所选服务商已达到 500 分钟保护线，请选择其他服务商。", true);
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
        show_notice("房间信息已更新。");
      } else {
        join_room(room);
      }
      mark_dirty();
    });
  }).detach();
}

void AppUI::join_room(const Room& room) {
  if (!room.joinable) {
    show_notice("该房间要求 Piik-RTC v" + room.min_version + " 或更高版本。", true);
    return;
  }
  busy_.store(true);
  rtc_connecting_ = true;
  rtc_state_ = "正在连接…";
  mark_dirty();

  std::thread([this, room] {
    json::Value body = json::Value::object();
    auto resp = http_.post("/api/rooms/" + room.id + "/token", body);
    if (shutting_down_.load()) return;
    post_ui([this, room, resp] {
      busy_.store(false);
      if (!resp.ok()) {
        rtc_connecting_ = false;
        rtc_state_ = "连接失败";
        show_notice(resp.error, true);
        return;
      }
      auto j = resp.json();
      current_room_ = parse_room(j["room"]);
      session_key_ = j["sessionKey"].str();
      my_uid_ = static_cast<uint32_t>(j["uid"].as_int64());
      selected_uid_ = 0;
      participants_.clear();
      participants_.push_back({my_uid_, config_.username, false, current_room_.is_owner, false, ""});
      active_remote_stream_.clear();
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
                              item.stream_id = old.stream_id;
                              break;
                            }
                          }
                          next.push_back(std::move(item));
                        }
                        participants_ = std::move(next);
                        mark_dirty();
                      } else if (type == "closed") {
                        std::string reason = msg["reason"].str("房间已关闭。");
                        leave_room();
                        show_notice(reason, true);
                      } else if (type == "expired") {
                        leave_room();
                        show_notice("会话已失效，请重新进入房间。", true);
                      }
                    });
                  });

      // Initialize RTC engine
      std::string provider = current_room_.provider;
      if (provider == "volc" || provider == "volc2") {
        std::string app_id = j["appId"].str();
        std::string token = j["token"].str();
        rtc::RtcCallbacks cb;
        cb.on_connection = [this](const std::string& st) {
          post_ui([this, st] {
            if (st == "CONNECTED") { rtc_connected_ = true; rtc_connecting_ = false; rtc_state_ = "已连接"; }
            else if (st == "RECONNECTING") { rtc_connected_ = false; rtc_connecting_ = true; rtc_state_ = "正在重连…"; }
            else if (st == "FAILED") { rtc_connected_ = false; rtc_connecting_ = false; rtc_state_ = "连接失败"; }
            else { rtc_connected_ = false; rtc_connecting_ = false; rtc_state_ = "已断开"; }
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
              participants_.push_back({uid, "成员 " + std::to_string(uid), published && is_video, false, published && is_video, stream_id});
              found = &participants_.back();
            }
            if (is_video) {
              found->has_video = published;
              found->sharing = published;
              if (published) found->stream_id = stream_id;
              if (published && selected_uid_ == 0) {
                select_participant(uid);
              } else if (!published && selected_uid_ == uid) {
                active_remote_stream_.clear();
                renderer_.clear_video();
              }
            }
            mark_dirty();
          });
        };
        cb.on_user_left = [this](uint32_t uid) {
          post_ui([this, uid] {
            if (selected_uid_ == uid) {
              selected_uid_ = 0;
              active_remote_stream_.clear();
              renderer_.clear_video();
            }
            participants_.erase(std::remove_if(participants_.begin(), participants_.end(),
                                               [uid](const Participant& p) { return p.uid == uid; }),
                                participants_.end());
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
          if (paused_ || frame.stream_id != active_remote_stream_) return;
          renderer_.upload_remote_i420(frame);
          dirty_.store(true);
        };

        std::string err;
        if (!volc_.join(app_id, current_room_.id, token, my_uid_,
                        renderer_.d3d_device(), renderer_.d3d_context(), cb, err)) {
          rtc_connecting_ = false;
          rtc_state_ = "原生组件不可用";
          show_notice(err, true);
        }
        volc_.set_playback_volume(config_.prefs.muted ? 0 : config_.prefs.volume);
      } else {
        rtc_connecting_ = false;
        rtc_state_ = "需原生插件";
        show_notice("当前 C++ 原生端已内置火山引擎；" + provider_label(provider) + " 原生插件尚未安装，请使用火山房间或网页端。", true);
      }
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
    show_notice("邀请链接格式不正确。", true);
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
      show_notice("房间已关闭。");
      refresh_rooms();
    });
  }).detach();
}

void AppUI::leave_room() {
  stop_share();
  ws_.disconnect();
  volc_.leave();
  std::string room_id = current_room_.id;
  std::string skey = session_key_;
  session_key_.clear();
  active_remote_stream_.clear();
  renderer_.clear_video();
  participants_.clear();
  rtc_connected_ = false;
  rtc_connecting_ = false;
  selected_uid_ = 0;
  view_ = View::Lobby;
  modal_ = Modal::None;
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
  if (!volc_.is_joined()) {
    show_notice("媒体未连接，请先等待连接完成或选择火山引擎房间。", true);
    return;
  }
  picker_res_ = config_.prefs.resolution;
  picker_fps_ = config_.prefs.fps;
  picker_audio_ = config_.prefs.audio;
  picker_filter_voice_ = config_.prefs.filter_voice;
  picker_filter_dropdown_open_ = false;
  picker_scroll_ = 0.0f;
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
  if (!volc_.is_joined() || !wgc_) {
    show_notice("原生采集或媒体引擎未就绪。", true);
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
  if (!volc_.start_video(tw, th, config_.prefs.fps, bitrate, config_.prefs.optimization, err)) {
    show_notice(err, true);
    return;
  }

  bool ok = wgc_->start(
      sel,
      tw, th, config_.prefs.fps,
      /* prefer_nv12 */ true,
      [this](ID3D11Texture2D* tex, int w, int h, int64_t ts_us, bool is_nv12) {
        bool accepted = volc_.push_d3d11_texture(tex, w, h, ts_us, is_nv12);
        if (!accepted && volc_.needs_bgra_fallback() && wgc_) {
          wgc_->set_readback_enabled(true);
        }
        // Only render local preview if window is visible and user is viewing themselves
        if (!paused_ && selected_uid_ == my_uid_ && !IsIconic(hwnd_) && !is_nv12) {
          renderer_.update_local_texture(tex, w, h);
          dirty_.store(true);
        }
      },
      [this](const uint8_t* data, int stride, int w, int h, int64_t ts_us) {
        volc_.push_bgra_frame(data, stride, w, h, ts_us);
        if (!paused_ && selected_uid_ == my_uid_ && !IsIconic(hwnd_)) {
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
    volc_.stop_video();
    show_notice(err, true);
    return;
  }

  if (sel.audio_mode != "none") {
    capture::AudioMode amode = capture::AudioMode::System;
    DWORD pid = 0;
    if (sel.audio_mode == "app") { amode = capture::AudioMode::Include; pid = sel.pid; }
    else if (sel.filter_pid > 0) { amode = capture::AudioMode::Exclude; pid = sel.filter_pid; }
    std::string aerr;
    if (audio_.start(
            amode, pid,
            [this](const int16_t* pcm, size_t frames, int rate, int ch) {
              volc_.push_pcm_audio(pcm, frames, rate, ch);
            },
            [this](const std::string& msg) {
              post_ui([this, msg] { show_notice("音频提示：" + msg, true); });
            },
            aerr)) {
      volc_.start_audio();
    } else {
      share_has_audio_ = false;
      show_notice("音频共享失败，已仅共享画面：" + aerr, true);
    }
  }

  sharing_ = true;
  if (selected_uid_ == 0) selected_uid_ = my_uid_;
  send_presence();
  modal_ = Modal::None;
  show_notice("已开始原生显卡硬编共享（" + sel.name + "）。");
  mark_dirty();
}

void AppUI::stop_share() {
  audio_.stop();
  volc_.stop_audio();
  if (wgc_) wgc_->stop();
  volc_.stop_video();
  if (sharing_) {
    sharing_ = false;
    if (selected_uid_ == my_uid_) {
      selected_uid_ = 0;
      renderer_.clear_video();
    }
    send_presence();
    mark_dirty();
  }
}

void AppUI::select_participant(uint32_t uid) {
  if (selected_uid_ == uid) return;
  if (!active_remote_stream_.empty()) {
    volc_.subscribe_video(active_remote_stream_, false);
    volc_.subscribe_audio(active_remote_stream_, false);
    active_remote_stream_.clear();
  }
  selected_uid_ = uid;
  paused_ = false;
  renderer_.clear_video();
  if (uid != my_uid_) {
    for (const auto& p : participants_) {
      if (p.uid == uid && !p.stream_id.empty()) {
        active_remote_stream_ = p.stream_id;
        volc_.subscribe_video(p.stream_id, true);
        volc_.subscribe_audio(p.stream_id, true);
        volc_.request_key_frame(p.stream_id);
        break;
      }
    }
  }
  mark_dirty();
}

void AppUI::send_presence() {
  if (current_room_.id.empty() || session_key_.empty()) return;
  json::Value body = json::Value::object();
  body["type"] = "presence";
  body["sessionKey"] = session_key_;
  body["sharing"] = sharing_;
  if (!ws_.send_json(body)) {
    std::string rid = current_room_.id;
    std::thread([this, rid, body] {
      http_.post("/api/rooms/" + rid + "/presence", body);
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
      post_ui([this, token] { volc_.renew_token(token); });
    }
  }).detach();
}

void AppUI::copy_invite() {
  if (current_room_.id.empty()) return;
  std::string url = config_.server_url + "/#room=" + current_room_.id;
  util::copy_to_clipboard(hwnd_, url);
  show_notice("邀请链接已复制。");
}

void AppUI::export_diagnostics() {
  LocalVideoStats ls;
  RemoteVideoStats rs;
  {
    std::lock_guard<std::mutex> lock(stats_gate_);
    ls = local_stats_;
    rs = remote_stats_;
  }
  json::Value rep = json::Value::object();
  rep["app"] = "Piik-RTC Native C++";
  rep["version"] = PIIK_APP_VERSION;
  rep["volcSdk"] = volc_.sdk_version();
  rep["memoryWorkingSetMb"] = mem_mb_;
  rep["processCpuPercent"] = cpu_pct_;
  rep["provider"] = current_room_.provider;
  rep["sharing"] = sharing_;
  rep["encoderPath"] = ls.encoder_path.empty() ? volc_.encoder_path() : ls.encoder_path;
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
  show_notice("诊断报告已复制到剪贴板，并保存至 LocalAppData\\PiikRTC。");
}

void AppUI::check_update(bool manual) {
  std::thread([this, manual] {
    auto resp = http_.get_external("https://api.github.com/repos/Nth2Miss/Piik-RTC/releases/latest");
    if (shutting_down_.load()) return;
    post_ui([this, manual, resp] {
      if (!resp.ok()) {
        if (manual) show_notice("检查更新失败：" + resp.error, true);
        return;
      }
      std::string tag = resp.json()["tag_name"].str();
      if (!tag.empty() && tag[0] == 'v') tag = tag.substr(1);
      if (tag.empty() || tag == PIIK_APP_VERSION) {
        if (manual) show_notice("当前已是最新版本 v" PIIK_APP_VERSION "。");
      } else {
        show_notice("发现新版本 v" + tag + "（当前 v" PIIK_APP_VERSION "），可前往 GitHub Releases 下载。");
      }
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
  AppendMenuW(menu, MF_STRING, kCmdServerSetup, L"服务器设置…");
  AppendMenuW(menu, MF_STRING, kCmdForgetAuth, L"清除保存的登录信息…");
  AppendMenuW(menu, MF_STRING, kCmdReload, L"重新加载");
  AppendMenuW(menu, MF_STRING, kCmdCheckUpdate, L"检查更新…");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, kCmdExit, L"退出");
  TrackPopupMenu(menu, TPM_RIGHTBUTTON, screen_x, screen_y, 0, hwnd_, nullptr);
  DestroyMenu(menu);
}

void AppUI::on_command(UINT id) {
  switch (id) {
    case kCmdServerSetup:
      leave_room();
      view_ = View::Setup;
      focused_input_ = "server";
      mark_dirty();
      break;
    case kCmdForgetAuth:
      AppConfig::remove_credential(config_.server_url);
      http_.clear_basic_auth();
      show_notice("已清除本机保存的登录信息。");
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

void AppUI::add_hit(const D2D1_RECT_F& r, std::function<void()> fn) {
  hits_.push_back({r, std::move(fn), false, "", true});
}

void AppUI::draw_button(const D2D1_RECT_F& r, const std::string& label, Icon icon, bool primary, bool danger, bool quiet, bool disabled, std::function<void()> fn, bool compact) {
  const Theme& t = theme();
  bool hover = !disabled && pt_in_rect(mouse_x_, mouse_y_, r);
  float h = r.bottom - r.top;
  float rad = h * 0.5f;
  D2D1_RECT_F dr = r;
  if (hover) { dr.top -= 1.5f; dr.bottom -= 1.5f; }

  D2D1_COLOR_F bg = primary ? t.primary : danger ? t.danger : quiet ? D2D1::ColorF(0, 0, 0, 0) : t.paper;
  D2D1_COLOR_F fg = primary ? t.primary_ink : danger ? hex(0xFFFFFF) : t.ink;
  D2D1_COLOR_F edge = primary ? t.primary : danger ? t.danger : t.control_edge;
  if (hover && !primary && !danger) bg = t.control_hover;
  if (hover && primary) bg = mix(t.primary, hex(0x000000), 0.88f);
  if (disabled) { bg.a *= 0.5f; fg.a *= 0.5f; edge.a *= 0.5f; }

  if (!quiet && !disabled) {
    renderer_.fill_round(D2D1::RectF(dr.left, dr.top + 3.0f, dr.right, dr.bottom + 3.0f), rad, t.surface_shade);
  }
  if (bg.a > 0.01f) renderer_.fill_round(dr, rad, bg);
  if (!quiet) renderer_.stroke_round(dr, rad, edge, primary || danger ? 1.5f : 1.6f);

  float font_sz = compact ? 12.0f : 13.0f;
  float icon_sz = compact ? 15.0f : 16.0f;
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
  float rad = 10.0f;
  D2D1_COLOR_F bg = dark_overlay ? (active ? hex(0xFFFFFF, 0.28f) : hover ? hex(0xFFFFFF, 0.20f) : hex(0xFFFFFF, 0.12f))
                                 : (active ? t.control_selected : hover ? t.control_hover : D2D1::ColorF(0, 0, 0, 0));
  D2D1_COLOR_F fg = dark_overlay ? hex(0xFFFFFF) : (active ? t.control_selected_ink : t.ink);
  if (disabled) fg.a *= 0.4f;
  if (bg.a > 0.01f) renderer_.fill_round(r, rad, bg);
  renderer_.draw_icon(icon, (r.left + r.right) * 0.5f, (r.top + r.bottom) * 0.5f, 16.0f, fg, 1.85f);
  if (!disabled && fn) add_hit(r, std::move(fn));
}

void AppUI::draw_input(const std::string& id, const D2D1_RECT_F& r, std::string& value, const std::string& placeholder, Icon icon, bool password, bool multiline, size_t max_len) {
  const Theme& t = theme();
  bool focused = (focused_input_ == id);
  float rad = multiline ? 14.0f : 18.0f;
  if (focused) {
    renderer_.stroke_round(D2D1::RectF(r.left - 3, r.top - 3, r.right + 3, r.bottom + 3), rad + 3, hex(0x3478E5, 0.35f), 3.0f);
  }
  renderer_.fill_round(r, rad, t.paper);
  renderer_.stroke_round(r, rad, focused ? t.action : t.control_edge, 1.8f);

  float tx = r.left + 14.0f;
  if (icon != Icon::None) {
    renderer_.draw_icon(icon, r.left + 22.0f, (r.top + r.bottom) * 0.5f, 17.0f, t.muted, 1.8f);
    tx = r.left + 40.0f;
  }

  std::string shown = value;
  if (password) {
    shown.assign(utf8_len(value), '*');
  }
  D2D1_RECT_F tr{tx, r.top + (multiline ? 10.0f : 0.0f), r.right - 14.0f, r.bottom - (multiline ? 10.0f : 0.0f)};
  renderer_.set_clip(tr);
  if (shown.empty()) {
    renderer_.draw_text(placeholder, tr, mix(t.muted, t.paper, 0.65f), 14.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Left, !multiline);
  } else {
    renderer_.draw_text(shown, tr, t.ink, 14.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Left, !multiline, false);
  }
  if (focused && (static_cast<int>(anim_time_ * 2.0f) % 2 == 0)) {
    float cw = shown.empty() ? 0.0f : renderer_.measure_text_width(shown, 14.0f);
    float cx = std::min(tr.right - 2.0f, tr.left + cw + 1.0f);
    float cy = multiline ? tr.top + 10.0f : (tr.top + tr.bottom) * 0.5f;
    renderer_.draw_line(cx, cy - 9.0f, cx, cy + 9.0f, t.action, 1.8f);
  }
  renderer_.pop_clip();

  if (focused) focused_rect_ = r;
  inputs_.push_back({id, value, placeholder, password, multiline, max_len, r});
  hits_.push_back({r, [this, id] { focused_input_ = id; mark_dirty(); }, true, id, false});
}

void AppUI::draw_chip(const D2D1_RECT_F& r, const std::string& label, bool selected, bool disabled, std::function<void()> fn) {
  const Theme& t = theme();
  bool hover = !disabled && pt_in_rect(mouse_x_, mouse_y_, r);
  D2D1_COLOR_F bg = selected ? t.control_selected : hover ? t.control_hover : t.paper;
  D2D1_COLOR_F fg = selected ? t.control_selected_ink : t.ink;
  D2D1_COLOR_F edge = selected ? t.action : t.control_edge;
  if (disabled) { bg.a *= 0.45f; fg.a *= 0.45f; edge.a *= 0.45f; }
  renderer_.fill_round(r, 10.0f, bg);
  renderer_.stroke_round(r, 10.0f, edge, selected ? 1.6f : 1.0f);
  renderer_.draw_text(label, r, fg, 12.5f, selected ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Center);
  if (!disabled && fn) add_hit(r, std::move(fn));
}

void AppUI::draw_switch(const D2D1_RECT_F& r, const std::string& label, Icon icon, bool checked, std::function<void()> fn) {
  const Theme& t = theme();
  float cy = (r.top + r.bottom) * 0.5f;
  float x = r.left;
  if (icon != Icon::None) {
    renderer_.draw_icon(icon, x + 9.0f, cy, 16.0f, t.muted);
    x += 26.0f;
  }
  renderer_.draw_text(label, D2D1::RectF(x, r.top, r.right - 52.0f, r.bottom), t.ink, 13.0f, DWRITE_FONT_WEIGHT_MEDIUM, TextAlign::Left);
  D2D1_RECT_F track{r.right - 42.0f, cy - 11.0f, r.right, cy + 11.0f};
  renderer_.fill_round(track, 11.0f, checked ? t.action : t.wall2);
  if (!checked) renderer_.stroke_round(track, 11.0f, t.line, 1.0f);
  float kx = checked ? track.right - 11.0f : track.left + 11.0f;
  renderer_.draw_circle(kx, cy, 8.0f, checked ? t.action_ink : t.paper);
  if (fn) add_hit(r, std::move(fn));
}

void AppUI::draw_slider(const D2D1_RECT_F& r, int value, int min_v, int max_v, std::function<void(int)> on_change, bool light_on_dark) {
  const Theme& t = theme();
  float cy = (r.top + r.bottom) * 0.5f;
  float frac = max_v > min_v ? std::clamp(static_cast<float>(value - min_v) / static_cast<float>(max_v - min_v), 0.0f, 1.0f) : 0.0f;
  D2D1_RECT_F bar{r.left, cy - 2.5f, r.right, cy + 2.5f};
  renderer_.fill_round(bar, 2.5f, light_on_dark ? hex(0xFFFFFF, 0.30f) : t.wall2);
  float kx = bar.left + (bar.right - bar.left) * frac;
  renderer_.fill_round(D2D1::RectF(bar.left, bar.top, kx, bar.bottom), 2.5f, light_on_dark ? hex(0xFFFFFF) : t.action);
  renderer_.draw_circle(kx, cy, 6.5f, light_on_dark ? hex(0xFFFFFF) : t.primary);
  sliders_.push_back({r, min_v, max_v, std::move(on_change)});
}

void AppUI::draw_progress(const D2D1_RECT_F& r, const UsageInfo& u) {
  const Theme& t = theme();
  float h = r.bottom - r.top;
  bool avail = (u.status == "ok" && u.has_remaining && u.has_total && u.total > 0.0);
  renderer_.fill_round(r, h * 0.5f, t.line);
  if (!avail) return;
  float frac = std::clamp(static_cast<float>(u.remaining / u.total), 0.0f, 1.0f);
  D2D1_COLOR_F c = (u.is_low_balance() || frac <= 0.2f) ? t.danger : (frac <= 0.5f ? t.warn : t.live);
  float fw = std::max(h, (r.right - r.left) * frac);
  renderer_.fill_round(D2D1::RectF(r.left, r.top, r.left + fw, r.bottom), h * 0.5f, c);
}

void AppUI::draw_name_tag(float x, float y, const std::string& name, const std::string& identity, float& out_w) {
  const Theme& t = theme();
  float tw = std::min(120.0f, renderer_.measure_text_width(name, 12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD));
  out_w = 34.0f + tw + 12.0f;
  D2D1_RECT_F pill{x, y, x + out_w, y + 34.0f};
  renderer_.fill_round(pill, 17.0f, t.paper);
  renderer_.stroke_round(pill, 17.0f, t.line, 1.0f);
  renderer_.draw_circle(x + 17.0f, y + 17.0f, 11.0f, avatar_color(identity));
  std::string initial = name.empty() ? "?" : name.substr(0, (static_cast<unsigned char>(name[0]) >= 0xE0) ? 3 : (static_cast<unsigned char>(name[0]) >= 0xC0 ? 2 : 1));
  renderer_.draw_text(initial, D2D1::RectF(x + 6, y + 6, x + 28, y + 28), hex(0xFFFFFF), 11.0f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Center);
  renderer_.draw_text(name, D2D1::RectF(x + 33.0f, y, pill.right - 8.0f, pill.bottom), t.ink, 12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Left);
}

void AppUI::draw_header() {
  const Theme& t = theme();
  float W = renderer_.width();
  // Left brand button
  D2D1_RECT_F brand_r{18, 12, view_ == View::Room ? 78.0f : 56.0f, 52};
  if (view_ == View::Room) {
    renderer_.draw_icon(Icon::ChevronLeft, 28, 32, 16, t.muted);
    renderer_.draw_brand_mark(54, 32, 30, t.ink);
    add_hit(brand_r, [this] { leave_room(); });
  } else {
    renderer_.draw_brand_mark(36, 32, 32, t.ink);
  }

  float rx = W - 18.0f;
  // Help button
  D2D1_RECT_F help_r{rx - 36, 14, rx, 50};
  draw_icon_btn(help_r, Icon::Help, modal_ == Modal::Help, false, [this] { modal_ = Modal::Help; show_troubleshoot_ = false; mark_dirty(); });
  rx -= 44.0f;

  // Theme toggle
  D2D1_RECT_F theme_r{rx - 68, 14, rx, 50};
  draw_button(theme_r, config_.dark_theme ? "浅色" : "深色", config_.dark_theme ? Icon::Sun : Icon::Moon, false, false, false, false, [this] {
    config_.dark_theme = !config_.dark_theme;
    config_.theme_overridden = true;
    config_.save();
    set_dwm_dark(hwnd_, config_.dark_theme);
    mark_dirty();
  }, true);
  rx -= 76.0f;

  // Service status button (outside room)
  if (view_ != View::Room && view_ != View::Welcome && view_ != View::Setup && view_ != View::Auth) {
    D2D1_RECT_F st_r{rx - 94, 14, rx, 50};
    draw_button(st_r, "服务状态", Icon::Gauge, false, false, false, false, [this] {
      view_ = (view_ == View::Status) ? View::Lobby : View::Status;
      if (view_ == View::Status) refresh_service_status();
      mark_dirty();
    }, true);
    rx -= 102.0f;
  }

  // Name tag
  if (view_ != View::Welcome && view_ != View::Setup && view_ != View::Auth && !config_.username.empty()) {
    float tw = 0;
    float est = 34.0f + std::min(120.0f, renderer_.measure_text_width(config_.username, 12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD)) + 12.0f;
    draw_name_tag(rx - est, 15, config_.username, std::to_string(my_uid_) + config_.username, tw);
    add_hit(D2D1::RectF(rx - est, 15, rx, 49), [this] {
      if (view_ == View::Room) return;
      name_input_ = config_.username;
      view_ = View::Welcome;
      focused_input_ = "username";
      mark_dirty();
    });
    rx -= est + 10.0f;
  }

  // Provider live LED pill inside Room
  if (view_ == View::Room) {
    std::string label = provider_label(current_room_.provider);
    float pw = 42.0f + renderer_.measure_text_width(label, 12.0f, DWRITE_FONT_WEIGHT_BOLD);
    D2D1_RECT_F pill{rx - pw, 16, rx, 48};
    renderer_.fill_round(pill, 16.0f, t.wall2);
    D2D1_COLOR_F dot = rtc_connected_ ? t.live : rtc_connecting_ ? t.warn : t.warn;
    for (int i = 0; i < 3; ++i) {
      float alpha = (rtc_connecting_ && (static_cast<int>(anim_time_ * 4.0f) % 3 == i)) ? 1.0f : (rtc_connected_ ? 1.0f : 0.45f);
      renderer_.draw_circle(pill.left + 13.0f + i * 7.0f, 32.0f, 2.5f, D2D1::ColorF(dot.r, dot.g, dot.b, alpha));
    }
    renderer_.draw_text(label, D2D1::RectF(pill.left + 34.0f, pill.top, pill.right - 10.0f, pill.bottom), t.muted, 11.5f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Left);
  }
}

void AppUI::draw_setup() {
  const Theme& t = theme();
  float W = renderer_.width(), H = renderer_.height();
  float cw = std::min(500.0f, W - 40.0f);
  float cx = W * 0.5f;
  float top = std::max(36.0f, H * 0.5f - 290.0f);

  renderer_.draw_brand_mark(cx, top + 32, 62, t.ink);
  renderer_.draw_text("Piik-RTC.  屏幕共享", D2D1::RectF(cx - 240, top + 72, cx + 240, top + 118), t.ink, 32.0f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Center);
  renderer_.draw_text("✦  不同的屏幕，同一个小客厅。", D2D1::RectF(cx - 220, top + 120, cx + 220, top + 146), t.ink, 14.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Center);

  D2D1_RECT_F card{cx - cw * 0.5f, top + 166, cx + cw * 0.5f, top + 498};
  renderer_.draw_panel(card, 26.0f, t);

  float px = card.left + 26.0f, pr = card.right - 26.0f;
  renderer_.draw_text("连接你的小客厅", D2D1::RectF(px, card.top + 22, pr, card.top + 48), t.ink, 18.0f, DWRITE_FONT_WEIGHT_BOLD);
  renderer_.draw_text("需要连接一个已部署的 Piik-RTC 服务。", D2D1::RectF(px, card.top + 48, pr, card.top + 70), t.muted, 12.5f);
  renderer_.draw_text("服务器地址", D2D1::RectF(px, card.top + 88, pr, card.top + 108), t.muted, 12.0f, DWRITE_FONT_WEIGHT_BOLD);
  draw_input("server", D2D1::RectF(px, card.top + 112, pr, card.top + 160), server_input_, "https://piik.example.com", Icon::Link);
  renderer_.draw_text("邀请链接和房间数据来自同一台服务器。在窗口内右键打开菜单。", D2D1::RectF(px, card.top + 168, pr, card.top + 190), t.muted, 11.5f);

  draw_button(D2D1::RectF(px, card.top + 206, pr, card.top + 254), busy_.load() ? "正在连接…" : "连接", Icon::ArrowRight, true, false, false, busy_.load(), [this] {
    connect_server(server_input_);
  });

  if (!inline_error_.empty()) {
    D2D1_RECT_F er{px, card.top + 264, pr, card.top + 292};
    renderer_.fill_round(er, 10.0f, hex(0xD64541, 0.14f));
    renderer_.draw_text(inline_error_, er, t.danger, 12.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Center);
  }

  renderer_.draw_line(px, card.bottom - 44, pr, card.bottom - 44, t.line, 1.0f);
  renderer_.draw_text("v" PIIK_APP_VERSION, D2D1::RectF(px, card.bottom - 38, pr, card.bottom - 10), t.muted, 11.0f);
  renderer_.draw_text("Piik-RTC C++ 原生桌面端", D2D1::RectF(px, card.bottom - 38, pr, card.bottom - 10), t.muted, 11.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Right);
  renderer_.draw_text("WGC 显存直通 · 显卡硬件编码（NVENC / AMF / QSV）· 低内存原生客户端", D2D1::RectF(cx - 280, card.bottom + 18, cx + 280, card.bottom + 42), t.muted, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Center);
}

void AppUI::draw_auth() {
  const Theme& t = theme();
  float W = renderer_.width(), H = renderer_.height();
  float cw = std::min(480.0f, W - 40.0f);
  float cx = W * 0.5f;
  float top = std::max(30.0f, H * 0.5f - 290.0f);

  renderer_.draw_brand_mark(cx, top + 28, 56, t.ink);
  renderer_.draw_text("Piik-RTC.", D2D1::RectF(cx - 200, top + 64, cx + 200, top + 106), t.ink, 30.0f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Center);

  D2D1_RECT_F card{cx - cw * 0.5f, top + 122, cx + cw * 0.5f, top + 528};
  renderer_.draw_panel(card, 26.0f, t);
  float px = card.left + 26.0f, pr = card.right - 26.0f;
  renderer_.draw_text("登录服务器", D2D1::RectF(px, card.top + 22, pr, card.top + 48), t.ink, 18.0f, DWRITE_FONT_WEIGHT_BOLD);
  renderer_.draw_text(http_.origin() + " 要求进行身份验证", D2D1::RectF(px, card.top + 48, pr, card.top + 70), t.muted, 12.5f);

  renderer_.draw_text("用户名", D2D1::RectF(px, card.top + 88, pr, card.top + 108), t.muted, 12.0f, DWRITE_FONT_WEIGHT_BOLD);
  draw_input("auth_user", D2D1::RectF(px, card.top + 112, pr, card.top + 158), auth_user_, "用户名", Icon::User);

  renderer_.draw_text("密码", D2D1::RectF(px, card.top + 174, pr, card.top + 194), t.muted, 12.0f, DWRITE_FONT_WEIGHT_BOLD);
  draw_input("auth_pass", D2D1::RectF(px, card.top + 198, pr, card.top + 244), auth_pass_, "密码", Icon::Lock, true);

  draw_switch(D2D1::RectF(px, card.top + 258, pr, card.top + 288), "记住密码（DPAPI 加密保存）", Icon::Lock, auth_remember_, [this] {
    auth_remember_ = !auth_remember_;
    mark_dirty();
  });

  float bw = (pr - px - 12.0f) * 0.5f;
  draw_button(D2D1::RectF(px, card.top + 306, px + bw, card.top + 354), "取消", Icon::None, false, false, false, busy_.load(), [this] {
    view_ = View::Setup;
    focused_input_ = "server";
    inline_error_.clear();
    mark_dirty();
  });
  draw_button(D2D1::RectF(px + bw + 12.0f, card.top + 306, pr, card.top + 354), busy_.load() ? "正在登录…" : "登录", Icon::ArrowRight, true, false, false, busy_.load(), [this] {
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
  float top = std::max(72.0f, H * 0.5f - 230.0f);

  renderer_.draw_brand_mark(cx, top + 30, 62, t.ink);
  renderer_.draw_text("Piik-RTC.  屏幕共享", D2D1::RectF(cx - 240, top + 70, cx + 240, top + 114), t.ink, 32.0f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Center);
  renderer_.draw_text("不同的屏幕，同一个小客厅。", D2D1::RectF(cx - 220, top + 116, cx + 220, top + 142), t.muted, 14.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Center);

  D2D1_RECT_F card{cx - 230, top + 162, cx + 230, top + 404};
  renderer_.draw_panel(card, 24.0f, t);
  renderer_.draw_icon(Icon::Couch, cx, card.top + 42, 30, t.ink);
  renderer_.draw_text("先认识一下，再一起分享。", D2D1::RectF(card.left + 20, card.top + 66, card.right - 20, card.top + 96), t.ink, 20.0f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Center);
  draw_input("username", D2D1::RectF(card.left + 28, card.top + 110, card.right - 28, card.top + 158), name_input_, "大家该怎么称呼你？", Icon::Users, false, false, 24);
  if (!inline_error_.empty()) {
    renderer_.draw_text(inline_error_, D2D1::RectF(card.left + 28, card.top + 162, card.right - 28, card.top + 180), t.danger, 12.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Center);
  }
  draw_button(D2D1::RectF(card.left + 28, card.top + 178, card.right - 28, card.top + 224), "进入房间大厅", Icon::ArrowRight, true, false, false, busy_.load(), [this] {
    confirm_name();
  });
  renderer_.draw_text("无需注册 · 同一房间内用户名不可重复 · 房间连续无人 15 分钟后自动关闭", D2D1::RectF(cx - 300, card.bottom + 18, cx + 300, card.bottom + 42), t.muted, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Center);
}

void AppUI::draw_lobby() {
  const Theme& t = theme();
  draw_header();
  float W = renderer_.width(), H = renderer_.height();
  float cw = std::min(1000.0f, W - 48.0f);
  float left = (W - cw) * 0.5f;
  float right = left + cw;
  float y = 84.0f;

  renderer_.draw_text("来客厅坐坐。", D2D1::RectF(left, y, right - 180, y + 38), t.ink, 30.0f, DWRITE_FONT_WEIGHT_BOLD);
  renderer_.draw_text("挑一个房间，和大家一起看、一起分享。", D2D1::RectF(left, y + 40, right - 180, y + 62), t.muted, 13.0f);
  draw_button(D2D1::RectF(right - 134, y + 10, right, y + 54), "创建房间", Icon::Plus, true, false, false, !any_provider_configured_, [this] {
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

  draw_input("search", D2D1::RectF(left, y, left + 290, y + 42), search_query_, "搜索房间", Icon::Eye);
  renderer_.draw_text(std::to_string(rooms_.size()) + " 个开放房间", D2D1::RectF(left + 306, y, left + 450, y + 42), t.muted, 12.5f);
  draw_button(D2D1::RectF(right - 266, y + 1, right - 170, y + 41), "刷新", Icon::Refresh, false, false, false, false, [this] { refresh_rooms(); }, true);
  draw_button(D2D1::RectF(right - 158, y + 1, right, y + 41), "使用邀请链接", Icon::Link, false, false, false, false, [this] {
    invite_input_.clear();
    modal_ = Modal::JoinInvite;
    focused_input_ = "invite";
    mark_dirty();
  }, true);
  y += 62.0f;

  D2D1_RECT_F list_rect{left, y, right, H - 56.0f};
  renderer_.draw_panel(list_rect, 20.0f, t, false);
  renderer_.set_clip(list_rect);

  std::string q = util::to_lower(search_query_);
  std::vector<const Room*> filtered;
  for (const auto& rm : rooms_) {
    std::string hay = util::to_lower(rm.name + " " + rm.description);
    if (q.empty() || hay.find(q) != std::string::npos) filtered.push_back(&rm);
  }

  if (filtered.empty()) {
    float cy = (list_rect.top + list_rect.bottom) * 0.5f;
    renderer_.draw_brand_mark(W * 0.5f, cy - 34, 58, t.muted);
    renderer_.draw_text(q.empty() ? "客厅准备好了，等你开场。" : "没有找到这个房间。", D2D1::RectF(left, cy + 12, right, cy + 40), t.ink, 18.0f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Center);
    renderer_.draw_text(q.empty() ? "创建一个房间，邀请朋友一起分享。" : "换个关键词试试。", D2D1::RectF(left, cy + 42, right, cy + 66), t.muted, 13.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Center);
  } else {
    float ry = list_rect.top + 8.0f - lobby_scroll_;
    for (size_t i = 0; i < filtered.size(); ++i) {
      const Room& rm = *filtered[i];
      D2D1_RECT_F row{left + 8, ry, right - 8, ry + 84};
      if (row.bottom >= list_rect.top && row.top <= list_rect.bottom) {
        if (i > 0) renderer_.draw_line(left + 20, row.top, right - 20, row.top, t.wall2, 1.0f);
        bool hover = pt_in_rect(mouse_x_, mouse_y_, row);
        if (hover) renderer_.fill_round(row, 14.0f, t.control_hover);
        renderer_.fill_round(D2D1::RectF(row.left + 14, row.top + 15, row.left + 68, row.top + 69), 15.0f, t.wall2);
        renderer_.draw_icon(Icon::Tv, row.left + 41, row.top + 42, 26, t.ink);
        renderer_.draw_text(rm.name, D2D1::RectF(row.left + 84, row.top + 16, row.right - 220, row.top + 44), t.ink, 16.0f, DWRITE_FONT_WEIGHT_BOLD);
        std::string desc = provider_label(rm.provider) + " · " + (rm.description.empty() ? "欢迎加入，一起分享屏幕。" : rm.description);
        renderer_.draw_text(desc, D2D1::RectF(row.left + 84, row.top + 44, row.right - 220, row.top + 68), t.muted, 12.5f);
        std::string presence = !rm.joinable ? "需更新到 v" + rm.min_version
                               : rm.online_count > 0 ? std::to_string(rm.online_count) + " 人在线"
                                                     : "空房间 · " + std::to_string(std::max(1LL, (rm.closes_at - util::now_ms() + 59999) / 60000)) + " 分钟后关闭";
        renderer_.draw_text(presence, D2D1::RectF(row.right - 210, row.top, row.right - 68, row.bottom), t.muted, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Right);
        renderer_.draw_icon(Icon::ArrowRight, row.right - 48, row.top + 42, 16, t.muted);
        if (rm.is_owner) {
          D2D1_RECT_F del_r{row.right - 34, row.top + 26, row.right - 6, row.top + 58};
          draw_icon_btn(del_r, Icon::Close, false, false, [this, rm] { removing_room_ = rm; modal_ = Modal::RemoveRoom; mark_dirty(); });
          add_hit(D2D1::RectF(row.left, row.top, del_r.left - 4, row.bottom), [this, rm] { join_room(rm); });
        } else {
          add_hit(row, [this, rm] { join_room(rm); });
        }
      }
      ry += 86.0f;
    }
  }
  renderer_.pop_clip();

  renderer_.draw_text("房间空置 15 分钟自动关闭 · 每位成员都能同时共享 · 运行时内存 " + std::to_string(static_cast<int>(mem_mb_)) + " MB",
                      D2D1::RectF(left, H - 42, right, H - 14), t.muted, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Center);
}

void AppUI::draw_status_page() {
  const Theme& t = theme();
  draw_header();
  float W = renderer_.width();
  float cw = std::min(1000.0f, W - 48.0f);
  float left = (W - cw) * 0.5f;
  float right = left + cw;
  float y = 84.0f;

  renderer_.draw_text("服务状态", D2D1::RectF(left, y, right - 240, y + 38), t.ink, 30.0f, DWRITE_FONT_WEIGHT_BOLD);
  renderer_.draw_text("查看各 RTC 服务的用量和资源包余量。", D2D1::RectF(left, y + 40, right - 240, y + 62), t.muted, 13.0f);
  draw_button(D2D1::RectF(right - 216, y + 10, right - 110, y + 50), "返回大厅", Icon::ChevronLeft, false, false, false, false, [this] { view_ = View::Lobby; mark_dirty(); }, true);
  draw_button(D2D1::RectF(right - 98, y + 10, right, y + 50), "刷新", Icon::Refresh, false, false, false, false, [this] { refresh_service_status(); }, true);
  y += 88.0f;

  float gap = 16.0f;
  float card_w = (cw - gap) * 0.5f;
  float card_h = 196.0f;
  for (int i = 0; i < 4; ++i) {
    float cx = left + (i % 2) * (card_w + gap);
    float cy = y + (i / 2) * (card_h + gap);
    D2D1_RECT_F card{cx, cy, cx + card_w, cy + card_h};
    renderer_.draw_panel(card, 18.0f, t, false);
    const auto& u = status_.providers[i];
    std::string title = provider_label(kProviderOrder[i]);
    if (provider_recommended(kProviderOrder[i])) title += "  推荐";
    renderer_.draw_text(title, D2D1::RectF(cx + 18, cy + 16, card.right - 18, cy + 40), t.ink, 15.0f, DWRITE_FONT_WEIGHT_BOLD);
    draw_progress(D2D1::RectF(cx + 18, cy + 50, card.right - 18, cy + 60), u);
    std::string rem = u.status == "ok" ? ("预计可用 " + util::format_amount(u.remaining, u.has_remaining) + " / " + util::format_amount(u.total, u.has_total) + " " + u.unit) : usage_message(u);
    renderer_.draw_text(rem, D2D1::RectF(cx + 18, cy + 72, card.right - 18, cy + 96), u.is_low_balance() ? t.danger : t.ink, 13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    renderer_.draw_text("本月本地估算用量：" + util::format_amount(u.local_used, true) + " " + u.unit, D2D1::RectF(cx + 18, cy + 100, card.right - 18, cy + 122), t.muted, 12.0f);
    if (!u.basis.empty()) {
      renderer_.draw_text(u.basis, D2D1::RectF(cx + 18, cy + 126, card.right - 18, cy + 154), t.muted, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Left, false);
    }
    if (u.is_low_balance()) {
      renderer_.draw_text("已达到 500 分钟保护线，暂不可选择。", D2D1::RectF(cx + 18, cy + 160, card.right - 18, cy + 184), t.danger, 12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    }
  }
}

void AppUI::draw_room() {
  const Theme& t = theme();
  float W = renderer_.width(), H = renderer_.height();
  bool wide = config_.prefs.wide || fullscreen_;
  if (!fullscreen_) draw_header();

  float top = fullscreen_ ? 12.0f : 62.0f;
  float max_w = wide ? (W - 36.0f) : std::min(960.0f, W - 40.0f);
  float left = (W - max_w) * 0.5f;
  float right = left + max_w;

  if (!wide) {
    renderer_.draw_text(current_room_.name, D2D1::RectF(left, top, right - 180, top + 24), t.ink, 16.0f, DWRITE_FONT_WEIGHT_BOLD);
    renderer_.draw_text(current_room_.description.empty() ? "每个人都可以分享，点击成员切换观看。" : current_room_.description,
                        D2D1::RectF(left, top + 22, right - 180, top + 40), t.muted, 11.5f);
    int sharing_count = 0;
    for (const auto& p : participants_) if (p.sharing) sharing_count++;
    renderer_.draw_text(std::to_string(participants_.size()) + " 人在线 · " + std::to_string(sharing_count) + " 路共享",
                        D2D1::RectF(right - 180, top + 10, right, top + 34), t.muted, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Right);
    top += 48.0f;
  }

  float bottom_reserve = wide ? 86.0f : 210.0f;
  float avail_h = std::max(220.0f, H - top - bottom_reserve);
  float tv_w = std::min(max_w, avail_h * 16.0f / 9.0f);
  float tv_h = tv_w * 9.0f / 16.0f;
  float tv_x = (W - tv_w) * 0.5f;
  D2D1_RECT_F tv_frame{tv_x - 8, top, tv_x + tv_w + 8, top + tv_h + 16};
  renderer_.draw_panel(tv_frame, 22.0f, t, true);

  D2D1_RECT_F screen{tv_x, top + 8, tv_x + tv_w, top + 8 + tv_h};
  renderer_.fill_round(screen, 14.0f, t.stage);
  if (renderer_.has_video()) {
    renderer_.draw_video(screen, config_.prefs.fit, 14.0f);
  } else {
    float sx = (screen.left + screen.right) * 0.5f;
    float sy = (screen.top + screen.bottom) * 0.5f;
    renderer_.draw_icon(rtc_connecting_ ? Icon::Loader : Icon::Tv, sx, sy - 16, 44, hex(0x91A6C4), 2.0f, anim_time_ * 4.0f);
    std::string msg = rtc_connecting_ ? "正在连接媒体…" : (selected_uid_ ? "暂未收到该成员的共享画面" : "等待大家分享画面");
    renderer_.draw_text(msg, D2D1::RectF(screen.left + 20, sy + 18, screen.right - 20, sy + 46), hex(0xC7D4E6), 14.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Center);
  }

  // Bottom playback overlay bar on TV
  D2D1_RECT_F pb{screen.left, screen.bottom - 48, screen.right, screen.bottom};
  renderer_.fill_round(pb, 0.0f, hex(0x101722, 0.68f));
  std::string watch_lbl = "选择下方成员，切换共享画面";
  if (renderer_.has_video()) {
    std::string target_name = "共享画面";
    for (const auto& p : participants_) if (p.uid == selected_uid_) { target_name = p.name; break; }
    watch_lbl = std::string(paused_ ? "已暂停 · " : "正在观看 · ") + target_name + (selected_uid_ == my_uid_ ? "（你）" : "");
  }
  renderer_.draw_text(watch_lbl, D2D1::RectF(pb.left + 16, pb.top, pb.right - 390, pb.bottom), hex(0xFFFFFF, 0.92f), 11.5f);

  float bx = pb.right - 12.0f;
  auto pbtn = [&](Icon icon, bool active, bool disabled, std::function<void()> fn) {
    D2D1_RECT_F br{bx - 32, pb.top + 8, bx, pb.top + 40};
    draw_icon_btn(br, icon, active, disabled, std::move(fn), true);
    bx -= 38.0f;
  };
  pbtn(fullscreen_ ? Icon::Contract : Icon::Expand, fullscreen_, false, [this] { on_fullscreen_toggle(); });
  if (!fullscreen_) {
    pbtn(Icon::Theater, config_.prefs.wide, false, [this] { config_.prefs.wide = !config_.prefs.wide; config_.save(); mark_dirty(); });
  }
  pbtn(Icon::FitFill, config_.prefs.fit == "fill", false, [this] { config_.prefs.fit = "fill"; config_.save(); mark_dirty(); });
  pbtn(Icon::FitCover, config_.prefs.fit == "cover", false, [this] { config_.prefs.fit = "cover"; config_.save(); mark_dirty(); });
  pbtn(Icon::FitContain, config_.prefs.fit == "contain", false, [this] { config_.prefs.fit = "contain"; config_.save(); mark_dirty(); });
  pbtn(Icon::Sliders, false, false, [this] { draft_prefs_ = config_.prefs; modal_ = Modal::Settings; mark_dirty(); });
  bx -= 8.0f;
  draw_slider(D2D1::RectF(bx - 74, pb.top + 14, bx, pb.top + 34), config_.prefs.volume, 0, 100, [this](int v) {
    config_.prefs.volume = v;
    volc_.set_playback_volume(config_.prefs.muted ? 0 : v);
    config_.save();
    mark_dirty();
  }, true);
  bx -= 82.0f;
  pbtn(config_.prefs.muted ? Icon::SpeakerOff : Icon::Speaker, config_.prefs.muted, false, [this] {
    config_.prefs.muted = !config_.prefs.muted;
    volc_.set_playback_volume(config_.prefs.muted ? 0 : config_.prefs.volume);
    config_.save();
    mark_dirty();
  });
  pbtn(paused_ ? Icon::Play : Icon::Pause, paused_, !renderer_.has_video(), [this] { paused_ = !paused_; mark_dirty(); });

  // Control dock capsule
  float dy = tv_frame.bottom + 14.0f;
  float dock_w = 576.0f;
  D2D1_RECT_F dock{(W - dock_w) * 0.5f, dy, (W + dock_w) * 0.5f, dy + 52.0f};
  renderer_.draw_panel(dock, 22.0f, t, true);
  float dx = dock.left + 8.0f;
  if (sharing_) {
    draw_button(D2D1::RectF(dx, dock.top + 6, dx + 114, dock.bottom - 6), "停止共享", Icon::Stop, false, true, false, false, [this] { stop_share(); }, true);
  } else {
    draw_button(D2D1::RectF(dx, dock.top + 6, dx + 114, dock.bottom - 6), "开始共享", Icon::Share, true, false, false, rtc_connecting_, [this] { open_capture_picker(); }, true);
  }
  dx += 124.0f;
  draw_button(D2D1::RectF(dx, dock.top + 6, dx + 76, dock.bottom - 6), "设置", Icon::Sliders, false, false, true, false, [this] { draft_prefs_ = config_.prefs; modal_ = Modal::Settings; mark_dirty(); }, true); dx += 82.0f;
  draw_button(D2D1::RectF(dx, dock.top + 6, dx + 98, dock.bottom - 6), "复制邀请", Icon::Link, false, false, true, false, [this] { copy_invite(); }, true); dx += 104.0f;
  draw_button(D2D1::RectF(dx, dock.top + 6, dx + 76, dock.bottom - 6), "刷新", Icon::Refresh, false, false, true, false, [this] { send_presence(); mark_dirty(); }, true); dx += 82.0f;
  draw_button(D2D1::RectF(dx, dock.top + 6, dx + 76, dock.bottom - 6), "成员", Icon::Users, false, false, true, false, [this] { modal_ = Modal::Members; mark_dirty(); }, true); dx += 82.0f;
  draw_button(D2D1::RectF(dx, dock.top + 6, dock.right - 8, dock.bottom - 6), "离开", Icon::ArrowLeft, false, false, true, false, [this] { leave_room(); }, true);

  if (wide) return;

  // Couch / member seat strip
  float ry = dock.bottom + 14.0f;
  renderer_.draw_text("选择成员可切换观看，你自己的共享会继续。", D2D1::RectF(left, ry, right, ry + 18), t.muted, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Center);
  ry += 24.0f;
  float mx = left;
  for (const auto& p : participants_) {
    std::string label = p.name + (p.uid == my_uid_ ? "（你）" : "") + (p.sharing ? " · 共享中" : "");
    float tw = renderer_.measure_text_width(label, 12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    float pw = tw + 46.0f;
    if (mx + pw > right) break;
    D2D1_RECT_F seat{mx, ry, mx + pw, ry + 38.0f};
    bool sel = (p.uid == selected_uid_);
    renderer_.fill_round(seat, 14.0f, sel ? t.control_selected : t.paper);
    renderer_.stroke_round(seat, 14.0f, sel ? t.action : t.line, sel ? 1.8f : 1.0f);
    renderer_.draw_circle(seat.left + 16, seat.top + 19, 6.0f, p.sharing ? t.live : t.idle);
    renderer_.draw_text(label, D2D1::RectF(seat.left + 28, seat.top, seat.right - 12, seat.bottom), sel ? t.control_selected_ink : t.ink, 12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    add_hit(seat, [this, uid = p.uid] { select_participant(uid); });
    mx += pw + 10.0f;
  }

  // Bottom Deck
  D2D1_RECT_F deck{left, H - 56, right, H - 14};
  renderer_.draw_panel(deck, 14.0f, t, false);
  renderer_.draw_icon(Icon::Tv, deck.left + 22, (deck.top + deck.bottom) * 0.5f, 16, t.muted);
  renderer_.draw_text(util::to_upper(current_room_.id), D2D1::RectF(deck.left + 38, deck.top, deck.left + 200, deck.bottom), t.muted, 12.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Left, true, true, true);
  char res_txt[96];
  std::snprintf(res_txt, sizeof(res_txt), "内存 %.0f MB · CPU %.1f%%", mem_mb_, cpu_pct_);
  renderer_.draw_text(res_txt, D2D1::RectF(deck.left + 160, deck.top, deck.right - 290, deck.bottom), t.muted, 11.5f);
  float drx = deck.right - 10.0f;
  if (current_room_.is_owner) {
    draw_button(D2D1::RectF(drx - 94, deck.top + 6, drx, deck.bottom - 6), "编辑房间", Icon::Pencil, false, false, true, false, [this] {
      edit_name_ = current_room_.name;
      edit_desc_ = current_room_.description;
      modal_ = Modal::EditRoom;
      focused_input_ = "room_name";
      mark_dirty();
    }, true);
    drx -= 100.0f;
  }
  draw_button(D2D1::RectF(drx - 96, deck.top + 6, drx, deck.bottom - 6), "连接详情", Icon::Gauge, false, false, true, false, [this] { modal_ = Modal::Connection; mark_dirty(); }, true);
}

void AppUI::draw_notice() {
  if (notice_msg_.empty()) return;
  const Theme& t = theme();
  float W = renderer_.width(), H = renderer_.height();
  float tw = std::min(W - 80.0f, renderer_.measure_text_width(notice_msg_, 13.0f, DWRITE_FONT_WEIGHT_MEDIUM) + 74.0f);
  D2D1_RECT_F r{(W - tw) * 0.5f, H - 62, (W + tw) * 0.5f, H - 18};
  renderer_.draw_shadow_round(r, 22.0f, 0.25f);
  renderer_.fill_round(r, 22.0f, t.paper);
  renderer_.stroke_round(r, 22.0f, notice_error_ ? t.danger : t.live, 1.5f);
  renderer_.draw_icon(notice_error_ ? Icon::Alert : Icon::Check, r.left + 22, (r.top + r.bottom) * 0.5f, 16, notice_error_ ? t.danger : t.live);
  renderer_.draw_text(notice_msg_, D2D1::RectF(r.left + 38, r.top, r.right - 36, r.bottom), t.ink, 12.5f, DWRITE_FONT_WEIGHT_MEDIUM);
  draw_icon_btn(D2D1::RectF(r.right - 32, r.top + 8, r.right - 6, r.bottom - 8), Icon::Close, false, false, [this] { notice_msg_.clear(); mark_dirty(); });
}

void AppUI::draw_modal_backdrop(const D2D1_RECT_F& card) {
  const Theme& t = theme();
  float W = renderer_.width(), H = renderer_.height();
  // Capture background click to dismiss
  hits_.clear();
  sliders_.clear();
  inputs_.clear();
  renderer_.fill_rect(D2D1::RectF(0, 0, W, H), t.backdrop);
  add_hit(D2D1::RectF(0, 0, W, H), [this] { modal_ = Modal::None; focused_input_.clear(); mark_dirty(); });
  renderer_.draw_panel(card, 24.0f, t, true);
  // Absorb clicks inside the dialog card
  add_hit(card, [] {});
}

void AppUI::draw_modal_create_edit() {
  const Theme& t = theme();
  bool editing = (modal_ == Modal::EditRoom);
  float W = renderer_.width(), H = renderer_.height();
  float cw = std::min(540.0f, W - 40.0f);
  float ch = editing ? 360.0f : 610.0f;
  D2D1_RECT_F card{(W - cw) * 0.5f, (H - ch) * 0.5f, (W + cw) * 0.5f, (H + ch) * 0.5f};
  draw_modal_backdrop(card);

  float px = card.left + 26, pr = card.right - 26, y = card.top + 22;
  renderer_.draw_text(editing ? "编辑房间" : "给大家留个位置。", D2D1::RectF(px, y, pr - 40, y + 32), t.ink, 20.0f, DWRITE_FONT_WEIGHT_BOLD);
  draw_icon_btn(D2D1::RectF(pr - 34, y, pr, y + 34), Icon::Close, false, false, [this] { modal_ = Modal::None; focused_input_.clear(); mark_dirty(); });
  y += 48;

  renderer_.draw_text(editing ? "房间名称" : "房间名称（选填）", D2D1::RectF(px, y, pr, y + 20), t.ink, 13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
  draw_input("room_name", D2D1::RectF(px, y + 24, pr, y + 68), edit_name_, editing ? "请输入房间名称" : "留空使用用户名：" + config_.username, Icon::Tv, false, false, 40);
  y += 82;

  renderer_.draw_text("房间描述（选填）", D2D1::RectF(px, y, pr, y + 20), t.ink, 13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
  draw_input("room_desc", D2D1::RectF(px, y + 24, pr, y + 98), edit_desc_, "正在分享什么，想一起做什么？", Icon::None, false, true, 160);
  y += 114;

  if (!editing) {
    renderer_.draw_text("RTC 服务商", D2D1::RectF(px, y, pr, y + 20), t.ink, 13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    y += 26;
    for (int i = 0; i < 4; ++i) {
      if (!providers_configured_[i]) continue;
      std::string key = kProviderOrder[i];
      const auto& u = status_.providers[i];
      bool low = u.is_low_balance();
      bool sel = (edit_provider_ == key);
      D2D1_RECT_F row{px, y, pr, y + 54};
      renderer_.fill_round(row, 12.0f, sel ? t.control_selected : t.paper);
      renderer_.stroke_round(row, 12.0f, sel ? t.action : t.line, sel ? 1.6f : 1.0f);
      renderer_.stroke_circle(row.left + 18, row.top + 27, 7.0f, sel ? t.action : t.control_edge, 1.8f);
      if (sel) renderer_.draw_circle(row.left + 18, row.top + 27, 3.8f, t.action);
      std::string name = provider_label(key);
      if (provider_recommended(key)) name += "  · 推荐";
      renderer_.draw_text(name, D2D1::RectF(row.left + 34, row.top + 7, row.left + 210, row.top + 28), low ? t.muted : t.ink, 13.0f, DWRITE_FONT_WEIGHT_BOLD);
      std::string bal = u.status == "ok" ? ("预计剩余 " + util::format_amount(u.remaining, u.has_remaining) + " / " + util::format_amount(u.total, u.has_total) + " " + u.unit + (low ? " · 500 分钟保护" : "")) : usage_message(u);
      renderer_.draw_text(bal, D2D1::RectF(row.left + 180, row.top + 7, row.right - 12, row.top + 28), low ? t.danger : t.muted, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Right);
      draw_progress(D2D1::RectF(row.left + 34, row.top + 35, row.right - 12, row.top + 42), u);
      if (!low) add_hit(row, [this, key] { edit_provider_ = key; mark_dirty(); });
      y += 62;
    }
    renderer_.draw_text("余量达到或低于 500 分钟时不可选择；创建后不可更改服务商。", D2D1::RectF(px, y, pr, y + 20), t.muted, 11.5f);
  }

  draw_button(D2D1::RectF(pr - 150, card.bottom - 62, pr, card.bottom - 20), editing ? "保存修改" : "创建并进入", Icon::ArrowRight, true, false, false, busy_.load(), [this] { save_room(); });
}

void AppUI::draw_modal_join_invite() {
  const Theme& t = theme();
  float W = renderer_.width(), H = renderer_.height();
  D2D1_RECT_F card{(W - 480) * 0.5f, (H - 240) * 0.5f, (W + 480) * 0.5f, (H + 240) * 0.5f};
  draw_modal_backdrop(card);
  float px = card.left + 26, pr = card.right - 26;
  renderer_.draw_text("进入朋友的房间", D2D1::RectF(px, card.top + 22, pr - 40, card.top + 54), t.ink, 20.0f, DWRITE_FONT_WEIGHT_BOLD);
  draw_icon_btn(D2D1::RectF(pr - 34, card.top + 22, pr, card.top + 56), Icon::Close, false, false, [this] { modal_ = Modal::None; focused_input_.clear(); mark_dirty(); });
  renderer_.draw_text("房间邀请链接", D2D1::RectF(px, card.top + 74, pr, card.top + 96), t.ink, 13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
  draw_input("invite", D2D1::RectF(px, card.top + 100, pr, card.top + 148), invite_input_, "粘贴邀请链接或房间 ID", Icon::Link);
  draw_button(D2D1::RectF(pr - 140, card.bottom - 64, pr, card.bottom - 22), "进入房间", Icon::ArrowRight, true, false, false, busy_.load(), [this] { join_invite(invite_input_); });
}

void AppUI::draw_modal_settings() {
  const Theme& t = theme();
  bool is_zego = (current_room_.provider == "zego");
  float W = renderer_.width(), H = renderer_.height();
  float cw = std::min(780.0f, W - 40.0f), ch = std::min(620.0f, H - 40.0f);
  D2D1_RECT_F card{(W - cw) * 0.5f, (H - ch) * 0.5f, (W + cw) * 0.5f, (H + ch) * 0.5f};
  draw_modal_backdrop(card);
  float px = card.left + 26, pr = card.right - 26, y = card.top + 20;
  renderer_.draw_text("共享与观看设置", D2D1::RectF(px, y, pr - 40, y + 32), t.ink, 20.0f, DWRITE_FONT_WEIGHT_BOLD);
  draw_icon_btn(D2D1::RectF(pr - 34, y, pr, y + 34), Icon::Close, false, false, [this] { modal_ = Modal::None; mark_dirty(); });
  y += 46;

  // 3 Preset tiles
  struct Preset { const char* name; const char* res; int fps; int br; const char* desc; };
  Preset presets[] = {{"轻量", "720", 30, 3000, "720p 30帧"}, {"高清", "1080", 30, 5000, "1080p 30帧"}, {"高帧率", "1080", 60, 16000, "1080p 60帧"}};
  float tw = (pr - px - 24) / 3.0f;
  for (int i = 0; i < 3; ++i) {
    D2D1_RECT_F tr{px + i * (tw + 12), y, px + i * (tw + 12) + tw, y + 66};
    bool sel = draft_prefs_.bitrate_mode == "auto" && draft_prefs_.resolution == presets[i].res && draft_prefs_.fps == presets[i].fps;
    renderer_.fill_round(tr, 14.0f, sel ? t.control_selected : t.wall);
    renderer_.stroke_round(tr, 14.0f, sel ? t.action : t.line, sel ? 1.8f : 1.0f);
    renderer_.draw_text(presets[i].name, D2D1::RectF(tr.left, tr.top + 10, tr.right, tr.top + 36), sel ? t.control_selected_ink : t.ink, 14.0f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Center);
    renderer_.draw_text(presets[i].desc, D2D1::RectF(tr.left, tr.top + 36, tr.right, tr.top + 56), t.muted, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Center);
    add_hit(tr, [this, p = presets[i]] { draft_prefs_.resolution = p.res; draft_prefs_.fps = p.fps; draft_prefs_.bitrate = p.br; draft_prefs_.bitrate_mode = "auto"; mark_dirty(); });
  }
  y += 82;

  renderer_.draw_text("目标分辨率", D2D1::RectF(px, y, pr, y + 20), t.ink, 12.5f, DWRITE_FONT_WEIGHT_BOLD);
  y += 24;
  std::vector<std::pair<std::string, std::string>> res_opts = {{"480", "480p"}, {"720", "720p"}, {"1080", "1080p"}};
  if (!is_zego) { res_opts.push_back({"1440", "1440p"}); res_opts.push_back({"native", "原画"}); }
  float x = px;
  for (const auto& [val, lbl] : res_opts) {
    draw_chip(D2D1::RectF(x, y, x + 78, y + 34), lbl, draft_prefs_.resolution == val, false, [this, val] { draft_prefs_.resolution = val; mark_dirty(); });
    x += 86;
  }
  if (is_zego) renderer_.draw_text("即构最高 1080P / 10 Mbps", D2D1::RectF(x + 8, y, pr, y + 34), t.muted, 11.5f);
  y += 48;

  renderer_.draw_text("目标帧率", D2D1::RectF(px, y, px + 340, y + 20), t.ink, 12.5f, DWRITE_FONT_WEIGHT_BOLD);
  renderer_.draw_text("弱网优化", D2D1::RectF(px + 370, y, pr, y + 20), t.ink, 12.5f, DWRITE_FONT_WEIGHT_BOLD);
  y += 24;
  int fps_vals[] = {15, 24, 30, 60};
  x = px;
  for (int fv : fps_vals) {
    draw_chip(D2D1::RectF(x, y, x + 74, y + 34), std::to_string(fv) + " fps", draft_prefs_.fps == fv, false, [this, fv] { draft_prefs_.fps = fv; mark_dirty(); });
    x += 82;
  }
  x = px + 370;
  std::pair<std::string, std::string> opt_vals[] = {{"detail", "清晰优先"}, {"balanced", "均衡"}, {"motion", "流畅优先"}};
  for (const auto& [ov, ol] : opt_vals) {
    draw_chip(D2D1::RectF(x, y, x + 98, y + 34), ol, draft_prefs_.optimization == ov, false, [this, ov] { draft_prefs_.optimization = ov; mark_dirty(); });
    x += 106;
  }
  y += 48;

  renderer_.draw_text("最大视频码率", D2D1::RectF(px, y, pr, y + 20), t.ink, 12.5f, DWRITE_FONT_WEIGHT_BOLD);
  y += 24;
  int auto_br = std::min(draft_prefs_.auto_bitrate(), is_zego ? kZegoMaxBitrate : 16000);
  draw_chip(D2D1::RectF(px, y, px + 96, y + 34), "自动 " + std::to_string(auto_br / 1000) + "M", draft_prefs_.bitrate_mode == "auto", false, [this, auto_br] { draft_prefs_.bitrate_mode = "auto"; draft_prefs_.bitrate = auto_br; mark_dirty(); });
  x = px + 104;
  int brs[] = {2000, 3000, 5000, 8000, 10000, 12000, 16000};
  for (int br : brs) {
    if (is_zego && br > kZegoMaxBitrate) continue;
    draw_chip(D2D1::RectF(x, y, x + 64, y + 34), std::to_string(br / 1000) + "M", draft_prefs_.bitrate_mode == "manual" && draft_prefs_.bitrate == br, false, [this, br] { draft_prefs_.bitrate_mode = "manual"; draft_prefs_.bitrate = br; mark_dirty(); });
    x += 70;
  }
  y += 50;

  draw_switch(D2D1::RectF(px, y, px + 340, y + 32), "默认共享所选来源音频", Icon::Speaker, draft_prefs_.audio, [this] { draft_prefs_.audio = !draft_prefs_.audio; mark_dirty(); });
  draw_switch(D2D1::RectF(px + 370, y, pr, y + 32), "默认过滤语音软件声音", Icon::HeadphonesOff, draft_prefs_.filter_voice, [this] { draft_prefs_.filter_voice = !draft_prefs_.filter_voice; mark_dirty(); });
  y += 42;

  renderer_.draw_text("观看音量 " + std::to_string(draft_prefs_.volume) + "%", D2D1::RectF(px, y, px + 130, y + 28), t.ink, 12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
  draw_slider(D2D1::RectF(px + 136, y + 4, px + 340, y + 24), draft_prefs_.volume, 0, 100, [this](int v) {
    draft_prefs_.volume = v;
    volc_.set_playback_volume(draft_prefs_.muted ? 0 : v);
    mark_dirty();
  });
  draw_switch(D2D1::RectF(px + 370, y, pr, y + 28), "静音观看", Icon::SpeakerOff, draft_prefs_.muted, [this] { draft_prefs_.muted = !draft_prefs_.muted; volc_.set_playback_volume(draft_prefs_.muted ? 0 : config_.prefs.volume); mark_dirty(); });

  renderer_.draw_line(px, card.bottom - 72, pr, card.bottom - 72, t.line, 1.0f);
  draw_button(D2D1::RectF(px, card.bottom - 56, px + 114, card.bottom - 18), "恢复默认", Icon::Refresh, false, false, false, false, [this] { draft_prefs_ = Preferences{}; mark_dirty(); }, true);
  renderer_.draw_text("共享参数在下次开始共享时生效。", D2D1::RectF(px + 120, card.bottom - 56, pr - 130, card.bottom - 18), t.muted, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Center);
  draw_button(D2D1::RectF(pr - 118, card.bottom - 56, pr, card.bottom - 18), "保存设置", Icon::Check, true, false, false, false, [this] {
    config_.prefs = draft_prefs_;
    config_.save();
    volc_.set_playback_volume(config_.prefs.muted ? 0 : config_.prefs.volume);
    modal_ = Modal::None;
    mark_dirty();
  }, true);
}

void AppUI::draw_modal_capture() {
  const Theme& t = theme();
  bool is_zego = (current_room_.provider == "zego");
  float W = renderer_.width(), H = renderer_.height();
  float cw = std::min(1020.0f, W - 36.0f), ch = std::min(660.0f, H - 36.0f);
  D2D1_RECT_F card{(W - cw) * 0.5f, (H - ch) * 0.5f, (W + cw) * 0.5f, (H + ch) * 0.5f};
  draw_modal_backdrop(card);

  // Header
  renderer_.draw_text("屏幕共享", D2D1::RectF(card.left + 24, card.top + 16, card.left + 140, card.top + 44), t.ink, 19.0f, DWRITE_FONT_WEIGHT_BOLD);
  renderer_.draw_text("选择程序或屏幕，再开始共享（显卡硬编直通）", D2D1::RectF(card.left + 120, card.top + 18, card.right - 80, card.top + 44), t.muted, 11.5f);
  draw_icon_btn(D2D1::RectF(card.right - 48, card.top + 14, card.right - 14, card.top + 48), Icon::Close, false, false, [this] { modal_ = Modal::None; mark_dirty(); });

  float body_top = card.top + 58.0f;
  renderer_.draw_line(card.left, body_top, card.right, body_top, t.line, 1.0f);
  float side_w = 304.0f;
  D2D1_RECT_F main_r{card.left, body_top, card.right - side_w, card.bottom};
  D2D1_RECT_F side_r{card.right - side_w, body_top, card.right, card.bottom};
  renderer_.fill_rect(side_r, t.wall);
  renderer_.draw_line(side_r.left, side_r.top, side_r.left, side_r.bottom, t.line, 1.0f);

  // Toolbar tabs
  int win_cnt = 0, scr_cnt = 0;
  for (const auto& s : sources_.sources) { if (s.kind == "window") win_cnt++; else scr_cnt++; }
  auto draw_tab = [&](float x, const std::string& id, const std::string& label, int cnt) {
    bool act = (picker_tab_ == id);
    std::string full = label + "  " + std::to_string(cnt);
    D2D1_RECT_F tr{x, body_top + 10, x + 76, body_top + 46};
    renderer_.draw_text(full, tr, act ? t.ink : t.muted, 13.0f, act ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL);
    if (act) renderer_.fill_round(D2D1::RectF(tr.left, tr.bottom - 3, tr.right - 10, tr.bottom), 1.5f, t.action);
    add_hit(tr, [this, id] { picker_tab_ = id; mark_dirty(); });
  };
  draw_tab(main_r.left + 22, "window", "程序", win_cnt);
  draw_tab(main_r.left + 110, "screen", "屏幕", scr_cnt);
  draw_button(D2D1::RectF(main_r.right - 92, body_top + 12, main_r.right - 18, body_top + 42), "刷新", Icon::Refresh, false, false, true, sources_loading_, [this] { refresh_sources(); }, true);

  // Source grid
  D2D1_RECT_F grid_r{main_r.left + 18, body_top + 52, main_r.right - 14, main_r.bottom - 14};
  renderer_.set_clip(grid_r);
  std::vector<const DesktopSource*> items;
  for (const auto& s : sources_.sources) if (s.kind == picker_tab_) items.push_back(&s);
  const DesktopSource* selected_src = nullptr;
  for (const auto* s : items) if (s->id == picker_selected_id_) selected_src = s;

  if (items.empty()) {
    renderer_.draw_text(sources_loading_ ? "正在读取可共享的程序和屏幕…" : "没有检测到可共享来源。", grid_r, t.muted, 13.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Center);
  } else {
    float gap = 16.0f;
    int cols = std::max(2, static_cast<int>((grid_r.right - grid_r.left + gap) / 206.0f));
    float cell_w = (grid_r.right - grid_r.left - gap * (cols - 1)) / cols;
    float thumb_h = cell_w * 9.0f / 16.0f;
    for (size_t i = 0; i < items.size(); ++i) {
      int r = static_cast<int>(i) / cols;
      int c = static_cast<int>(i) % cols;
      float x = grid_r.left + c * (cell_w + gap);
      float y = grid_r.top + r * (thumb_h + 44.0f) - picker_scroll_;
      D2D1_RECT_F thumb{x, y, x + cell_w, y + thumb_h};
      D2D1_RECT_F hit_card{x, y, x + cell_w, y + thumb_h + 28};
      if (hit_card.bottom < grid_r.top || hit_card.top > grid_r.bottom) continue;

      const DesktopSource& s = *items[i];
      bool sel = (s.id == picker_selected_id_);
      renderer_.fill_round(thumb, 12.0f, t.stage);
      if (!s.thumb_bgra.empty()) {
        if (auto* bmp = renderer_.get_bitmap("th:" + s.id, s.thumb_bgra.data(), s.thumb_w, s.thumb_h)) {
          renderer_.d2d()->DrawBitmap(bmp, thumb, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }
      } else {
        renderer_.draw_icon(s.kind == "screen" ? Icon::Display : Icon::Window, (thumb.left + thumb.right) * 0.5f, (thumb.top + thumb.bottom) * 0.5f, 30, hex(0x91A6C4));
      }
      renderer_.stroke_round(thumb, 12.0f, sel ? t.action : t.line, sel ? 2.6f : 1.0f);

      float nx = x + 4;
      if (!s.icon_bgra.empty()) {
        if (auto* ib = renderer_.get_bitmap("ic:" + s.id, s.icon_bgra.data(), s.icon_w, s.icon_h)) {
          renderer_.d2d()->DrawBitmap(ib, D2D1::RectF(nx, thumb.bottom + 7, nx + 16, thumb.bottom + 23));
          nx += 22;
        }
      }
      renderer_.draw_text(s.name, D2D1::RectF(nx, thumb.bottom + 4, x + cell_w - (s.minimized ? 52 : 4), thumb.bottom + 26), t.ink, 12.0f);
      if (s.minimized) {
        D2D1_RECT_F badge{x + cell_w - 50, thumb.bottom + 7, x + cell_w - 2, thumb.bottom + 23};
        renderer_.fill_round(badge, 8.0f, hex(0x2FA66A, 0.16f));
        renderer_.draw_text("已最小化", badge, t.live, 9.5f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Center);
      }
      add_hit(hit_card, [this, id = s.id] { picker_selected_id_ = id; mark_dirty(); });
    }
  }
  renderer_.pop_clip();

  // Right sidebar
  float sx = side_r.left + 20, sr = side_r.right - 20, sy = side_r.top + 18;
  renderer_.draw_text("分辨率", D2D1::RectF(sx, sy, sr, sy + 20), t.ink, 12.5f, DWRITE_FONT_WEIGHT_BOLD);
  sy += 26;
  std::vector<std::pair<std::string, std::string>> res_opts = {{"720", "720p"}, {"1080", "1080p"}};
  if (!is_zego) { res_opts.push_back({"1440", "1440p"}); res_opts.push_back({"native", "原画"}); }
  float cx = sx;
  for (const auto& [val, lbl] : res_opts) {
    draw_chip(D2D1::RectF(cx, sy, cx + 60, sy + 34), lbl, picker_res_ == val, false, [this, val] { picker_res_ = val; mark_dirty(); });
    cx += 67;
  }
  sy += 48;

  renderer_.draw_text("帧率", D2D1::RectF(sx, sy, sr, sy + 20), t.ink, 12.5f, DWRITE_FONT_WEIGHT_BOLD);
  sy += 26;
  cx = sx;
  for (int fv : {15, 24, 30, 60}) {
    draw_chip(D2D1::RectF(cx, sy, cx + 60, sy + 34), std::to_string(fv), picker_fps_ == fv, false, [this, fv] { picker_fps_ = fv; mark_dirty(); });
    cx += 67;
  }
  sy += 50;

  renderer_.draw_text("音频（进程内 WASAPI 直采）", D2D1::RectF(sx, sy, sr, sy + 20), t.ink, 12.5f, DWRITE_FONT_WEIGHT_BOLD);
  sy += 26;
  if (picker_tab_ == "window") {
    draw_switch(D2D1::RectF(sx, sy, sr, sy + 30), "共享该程序的声音", Icon::Speaker, picker_audio_, [this] { picker_audio_ = !picker_audio_; mark_dirty(); });
    sy += 36;
    renderer_.draw_text("仅采集所选程序及其子进程的声音。", D2D1::RectF(sx, sy, sr, sy + 34), t.muted, 11.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Left, false);
  } else {
    draw_switch(D2D1::RectF(sx, sy, sr, sy + 30), "共享系统声音", Icon::Speaker, picker_audio_, [this] { picker_audio_ = !picker_audio_; mark_dirty(); });
    sy += 34;
    if (picker_audio_) {
      draw_switch(D2D1::RectF(sx, sy, sr, sy + 30), "过滤语音软件的声音", Icon::HeadphonesOff, picker_filter_voice_, [this] { picker_filter_voice_ = !picker_filter_voice_; mark_dirty(); });
      sy += 36;
      if (picker_filter_voice_) {
        std::string cur_app = "选择要过滤的程序";
        for (const auto& a : sources_.apps) if (a.pid == picker_filter_pid_) { cur_app = a.title.empty() ? a.name : a.title; break; }
        D2D1_RECT_F sel_box{sx, sy, sr, sy + 36};
        renderer_.fill_round(sel_box, 10.0f, t.paper);
        renderer_.stroke_round(sel_box, 10.0f, t.control_edge, 1.0f);
        renderer_.draw_text(cur_app, D2D1::RectF(sel_box.left + 12, sel_box.top, sel_box.right - 28, sel_box.bottom), t.ink, 12.0f);
        add_hit(sel_box, [this] { picker_filter_dropdown_open_ = !picker_filter_dropdown_open_; mark_dirty(); });
        if (picker_filter_dropdown_open_) {
          float dy = sel_box.bottom + 4;
          int shown = 0;
          for (const auto& a : sources_.apps) {
            if (shown++ >= 6) break;
            D2D1_RECT_F opt{sx, dy, sr, dy + 32};
            renderer_.fill_round(opt, 8.0f, a.pid == picker_filter_pid_ ? t.control_selected : t.paper);
            renderer_.stroke_round(opt, 8.0f, t.line, 1.0f);
            renderer_.draw_text((a.voice ? "[语音] " : "") + (a.title.empty() ? a.name : a.title), D2D1::RectF(opt.left + 10, opt.top, opt.right - 8, opt.bottom), t.ink, 11.5f);
            add_hit(opt, [this, pid = a.pid] { picker_filter_pid_ = pid; picker_filter_dropdown_open_ = false; mark_dirty(); });
            dy += 34;
          }
        }
      }
    }
  }

  // Bottom start button
  if (selected_src) {
    renderer_.draw_text("已选择：" + selected_src->name, D2D1::RectF(sx, side_r.bottom - 94, sr, side_r.bottom - 68), t.muted, 11.5f);
  }
  std::string selected_id = selected_src ? selected_src->id : "";
  draw_button(D2D1::RectF(sx, side_r.bottom - 60, sr, side_r.bottom - 18), "开始共享", Icon::Share, true, false, false, selected_id.empty(), [this, selected_id] {
    if (selected_id.empty()) return;
    const DesktopSource* src = nullptr;
    for (const auto& s : sources_.sources) {
      if (s.id == selected_id) { src = &s; break; }
    }
    if (!src) { show_notice("共享来源已失效，请重新选择。", true); return; }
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
  });
}

void AppUI::draw_modal_connection() {
  const Theme& t = theme();
  float W = renderer_.width(), H = renderer_.height();
  float cw = std::min(820.0f, W - 40.0f), ch = 430.0f;
  D2D1_RECT_F card{(W - cw) * 0.5f, (H - ch) * 0.5f, (W + cw) * 0.5f, (H + ch) * 0.5f};
  draw_modal_backdrop(card);

  float px = card.left + 26, pr = card.right - 26;
  renderer_.draw_text("连接详情与硬件编码诊断", D2D1::RectF(px, card.top + 20, pr - 40, card.top + 52), t.ink, 20.0f, DWRITE_FONT_WEIGHT_BOLD);
  draw_icon_btn(D2D1::RectF(pr - 34, card.top + 20, pr, card.top + 54), Icon::Close, false, false, [this] { modal_ = Modal::None; mark_dirty(); });

  LocalVideoStats ls;
  RemoteVideoStats rs;
  {
    std::lock_guard<std::mutex> lock(stats_gate_);
    ls = local_stats_;
    rs = remote_stats_;
  }

  float gap = 14.0f, col_w = (pr - px - gap * 2) / 3.0f;
  float cy = card.top + 74, ch_card = 266.0f;
  auto kv = [&](float x, float w, float y, const std::string& k, const std::string& v) {
    renderer_.draw_text(k, D2D1::RectF(x + 14, y, x + w * 0.52f, y + 24), t.muted, 12.0f);
    renderer_.draw_text(v, D2D1::RectF(x + w * 0.44f, y, x + w - 14, y + 24), t.ink, 12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Right);
  };

  // Card 1: Local encode
  D2D1_RECT_F c1{px, cy, px + col_w, cy + ch_card};
  renderer_.fill_round(c1, 16.0f, t.wall); renderer_.stroke_round(c1, 16.0f, t.line, 1.0f);
  renderer_.draw_text("本机采集与编码", D2D1::RectF(c1.left + 14, c1.top + 14, c1.right - 14, c1.top + 38), t.ink, 13.5f, DWRITE_FONT_WEIGHT_BOLD);
  kv(c1.left, col_w, c1.top + 48, "分辨率", ls.width > 0 ? std::to_string(ls.width) + "×" + std::to_string(ls.height) : "—");
  kv(c1.left, col_w, c1.top + 76, "采集 / 发送", util::format_fps(ls.capture_fps) + " / " + util::format_fps(ls.send_fps));
  kv(c1.left, col_w, c1.top + 104, "编码器输出", util::format_fps(ls.encoder_fps));
  kv(c1.left, col_w, c1.top + 132, "编码格式", codec_label(ls.codec_type));
  kv(c1.left, col_w, c1.top + 160, "编码耗时", ls.encode_time_ms > 0 ? std::to_string(ls.encode_time_ms) + " ms" : "—");
  kv(c1.left, col_w, c1.top + 188, "发送码率", util::format_bitrate(ls.send_bitrate));
  renderer_.draw_text(volc_.encoder_path(), D2D1::RectF(c1.left + 14, c1.top + 220, c1.right - 14, c1.top + 256), ls.d3d11_zero_copy ? t.live : t.muted, 11.0f, DWRITE_FONT_WEIGHT_MEDIUM, TextAlign::Left, false);

  // Card 2: Remote watch
  D2D1_RECT_F c2{c1.right + gap, cy, c1.right + gap + col_w, cy + ch_card};
  renderer_.fill_round(c2, 16.0f, t.wall); renderer_.stroke_round(c2, 16.0f, t.line, 1.0f);
  renderer_.draw_text("当前观看", D2D1::RectF(c2.left + 14, c2.top + 14, c2.right - 14, c2.top + 38), t.ink, 13.5f, DWRITE_FONT_WEIGHT_BOLD);
  kv(c2.left, col_w, c2.top + 48, "分辨率", rs.width > 0 ? std::to_string(rs.width) + "×" + std::to_string(rs.height) : "—");
  kv(c2.left, col_w, c2.top + 76, "解码帧率", util::format_fps(rs.decode_fps));
  kv(c2.left, col_w, c2.top + 104, "渲染帧率", util::format_fps(rs.render_fps));
  kv(c2.left, col_w, c2.top + 132, "接收码率", util::format_bitrate(rs.receive_bitrate));
  kv(c2.left, col_w, c2.top + 160, "端到端延迟", rs.e2e_delay_ms > 0 ? std::to_string(rs.e2e_delay_ms) + " ms" : "—");

  // Card 3: System & Network
  D2D1_RECT_F c3{c2.right + gap, cy, pr, cy + ch_card};
  renderer_.fill_round(c3, 16.0f, t.wall); renderer_.stroke_round(c3, 16.0f, t.line, 1.0f);
  renderer_.draw_text("资源占用与网络", D2D1::RectF(c3.left + 14, c3.top + 14, c3.right - 14, c3.top + 38), t.ink, 13.5f, DWRITE_FONT_WEIGHT_BOLD);
  char mb[32], cp[32];
  std::snprintf(mb, sizeof(mb), "%.1f MB", mem_mb_);
  std::snprintf(cp, sizeof(cp), "%.1f%%", cpu_pct_);
  kv(c3.left, col_w, c3.top + 48, "内存工作集", mb);
  kv(c3.left, col_w, c3.top + 76, "进程 CPU", cp);
  kv(c3.left, col_w, c3.top + 104, "往返时延", ls.rtt_ms > 0 ? std::to_string(ls.rtt_ms) + " ms" : "—");
  kv(c3.left, col_w, c3.top + 132, "服务商", provider_label(current_room_.provider));
  kv(c3.left, col_w, c3.top + 160, "引擎架构", "C++ 原生零 WebView");
  renderer_.draw_text(mem_mb_ < 130.0 ? "当前内存低于 130 MB 目标。" : "当前内存高于 130 MB。", D2D1::RectF(c3.left + 14, c3.top + 220, c3.right - 14, c3.top + 250), mem_mb_ < 130.0 ? t.live : t.warn, 11.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD);

  draw_button(D2D1::RectF(pr - 154, card.bottom - 60, pr, card.bottom - 20), "导出诊断 JSON", Icon::Download, true, false, false, false, [this] { export_diagnostics(); }, true);
}

void AppUI::draw_modal_members() {
  const Theme& t = theme();
  float W = renderer_.width(), H = renderer_.height();
  float ch = std::min(480.0f, 110.0f + std::max(1.0f, static_cast<float>(participants_.size())) * 54.0f);
  D2D1_RECT_F card{(W - 440) * 0.5f, (H - ch) * 0.5f, (W + 440) * 0.5f, (H + ch) * 0.5f};
  draw_modal_backdrop(card);
  float px = card.left + 24, pr = card.right - 24, y = card.top + 20;
  renderer_.draw_text("房间成员 · " + std::to_string(participants_.size()), D2D1::RectF(px, y, pr - 40, y + 32), t.ink, 19.0f, DWRITE_FONT_WEIGHT_BOLD);
  draw_icon_btn(D2D1::RectF(pr - 34, y, pr, y + 34), Icon::Close, false, false, [this] { modal_ = Modal::None; mark_dirty(); });
  y += 48;
  for (const auto& p : participants_) {
    D2D1_RECT_F row{px, y, pr, y + 46};
    bool sel = (p.uid == selected_uid_);
    renderer_.fill_round(row, 12.0f, sel ? t.control_selected : t.wall);
    float nw = 0;
    draw_name_tag(row.left + 8, row.top + 6, p.name + (p.uid == my_uid_ ? "（你）" : ""), std::to_string(p.uid), nw);
    renderer_.draw_text(std::string(p.sharing ? "正在共享" : "在线") + (p.is_owner ? " · 房主" : ""), D2D1::RectF(row.left + nw + 16, row.top, row.right - 12, row.bottom), p.sharing ? t.live : t.muted, 12.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Right);
    add_hit(row, [this, uid = p.uid] { select_participant(uid); modal_ = Modal::None; mark_dirty(); });
    y += 52;
  }
}

void AppUI::draw_modal_help() {
  const Theme& t = theme();
  float W = renderer_.width(), H = renderer_.height();
  float ch = show_troubleshoot_ ? 500.0f : 390.0f;
  D2D1_RECT_F card{(W - 500) * 0.5f, (H - ch) * 0.5f, (W + 500) * 0.5f, (H + ch) * 0.5f};
  draw_modal_backdrop(card);
  float px = card.left + 26, pr = card.right - 26, cx = (px + pr) * 0.5f;
  renderer_.draw_text("一起分享，随时切换。", D2D1::RectF(px, card.top + 20, pr - 40, card.top + 52), t.ink, 20.0f, DWRITE_FONT_WEIGHT_BOLD);
  draw_icon_btn(D2D1::RectF(pr - 34, card.top + 20, pr, card.top + 54), Icon::Close, false, false, [this] { modal_ = Modal::None; mark_dirty(); });
  renderer_.draw_brand_mark(cx, card.top + 88, 52, t.ink);
  renderer_.draw_text("Piik-RTC 原生桌面端 v" PIIK_APP_VERSION, D2D1::RectF(px, card.top + 124, pr, card.top + 148), t.ink, 14.5f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Center);
  renderer_.draw_text("基于 C++20 + Direct3D 11 + Direct2D + WGC + 进程内 WASAPI 构建，运行时无 WebView2 内核。\n共享视频优先通过 D3D11 显存纹理直通显卡硬件编码（NVENC / AMF / QSV），降低游戏 CPU 占用。",
                      D2D1::RectF(px, card.top + 158, pr, card.top + 220), t.muted, 12.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Left, false);
  draw_button(D2D1::RectF(px, card.top + 240, px + 114, card.top + 278), "问题排查", Icon::Help, false, false, false, false, [this] { show_troubleshoot_ = !show_troubleshoot_; mark_dirty(); }, true);
  draw_button(D2D1::RectF(px + 124, card.top + 240, px + 230, card.top + 278), "导出诊断", Icon::Network, false, false, false, false, [this] { export_diagnostics(); }, true);
  draw_button(D2D1::RectF(px + 240, card.top + 240, px + 362, card.top + 278), "GitHub 源码", Icon::Link, false, false, false, false, [] { open_url("https://github.com/Nth2Miss/Piik-RTC"); }, true);
  if (show_troubleshoot_) {
    D2D1_RECT_F tb{px, card.top + 294, pr, card.top + 432};
    renderer_.fill_round(tb, 12.0f, t.wall);
    renderer_.draw_text("• 硬件编码状态：进入房间后点击“连接详情”查看编码格式、耗时与路径。\n• 没有声音：请确认 Windows 为 10 2004（19041）及以上，并勾选共享音频。\n• 声网 / 即构：当前 C++ 端已内置火山引擎原生 SDK，非火山房间请用网页端。",
                        D2D1::RectF(tb.left + 12, tb.top + 10, tb.right - 12, tb.bottom - 10), t.muted, 12.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Left, false);
  }
  renderer_.draw_text("界面风格基于 Piik 开源前端 · MIT", D2D1::RectF(px, card.bottom - 42, pr, card.bottom - 18), t.muted, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Center);
}

void AppUI::draw_modal_remove() {
  const Theme& t = theme();
  float W = renderer_.width(), H = renderer_.height();
  D2D1_RECT_F card{(W - 440) * 0.5f, (H - 210) * 0.5f, (W + 440) * 0.5f, (H + 210) * 0.5f};
  draw_modal_backdrop(card);
  float px = card.left + 26, pr = card.right - 26;
  renderer_.draw_text("关闭这个房间？", D2D1::RectF(px, card.top + 24, pr, card.top + 54), t.ink, 19.0f, DWRITE_FONT_WEIGHT_BOLD);
  renderer_.draw_text("关闭“" + removing_room_.name + "”后，所有成员将退出，邀请链接会失效。", D2D1::RectF(px, card.top + 66, pr, card.top + 116), t.muted, 13.0f, DWRITE_FONT_WEIGHT_NORMAL, TextAlign::Left, false);
  draw_button(D2D1::RectF(pr - 224, card.bottom - 62, pr - 122, card.bottom - 22), "取消", Icon::Close, false, false, false, false, [this] { modal_ = Modal::None; mark_dirty(); }, true);
  draw_button(D2D1::RectF(pr - 110, card.bottom - 62, pr, card.bottom - 22), "确认关闭", Icon::Stop, false, true, false, busy_.load(), [this] { remove_room(removing_room_); }, true);
}

void AppUI::render() {
  dirty_.store(false);
  hits_.clear();
  sliders_.clear();
  inputs_.clear();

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
    case Modal::CapturePicker: draw_modal_capture(); break;
    case Modal::Connection: draw_modal_connection(); break;
    case Modal::Members: draw_modal_members(); break;
    case Modal::Help: draw_modal_help(); break;
    case Modal::RemoveRoom: draw_modal_remove(); break;
    default: break;
  }

  draw_notice();
  renderer_.end_frame();
}

std::string* AppUI::focused_value() {
  if (focused_input_ == "server") return &server_input_;
  if (focused_input_ == "auth_user") return &auth_user_;
  if (focused_input_ == "auth_pass") return &auth_pass_;
  if (focused_input_ == "username") return &name_input_;
  if (focused_input_ == "search") return &search_query_;
  if (focused_input_ == "room_name") return &edit_name_;
  if (focused_input_ == "room_desc") return &edit_desc_;
  if (focused_input_ == "invite") return &invite_input_;
  return nullptr;
}

size_t AppUI::focused_max_len() {
  for (const auto& i : inputs_) if (i.id == focused_input_) return i.max_len;
  return 160;
}

RECT AppUI::ime_caret_rect() const {
  float s = renderer_.dpi_scale();
  return {
      static_cast<LONG>((focused_rect_.left + 40) * s),
      static_cast<LONG>(focused_rect_.top * s),
      static_cast<LONG>((focused_rect_.left + 42) * s),
      static_cast<LONG>((focused_rect_.bottom - 8) * s),
  };
}

void AppUI::on_mouse_move(float x, float y) {
  mouse_x_ = x;
  mouse_y_ = y;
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
      if (!it->is_input) focused_input_.clear();
      auto fn = it->on_click;
      if (fn) fn();
      mark_dirty();
      return;
    }
  }
  focused_input_.clear();
  mark_dirty();
}

void AppUI::on_mouse_up(float, float) {
  dragging_slider_active_ = false;
}

void AppUI::on_mouse_wheel(float delta) {
  if (modal_ == Modal::CapturePicker) {
    picker_scroll_ = std::max(0.0f, picker_scroll_ - delta * 56.0f);
    mark_dirty();
  } else if (view_ == View::Lobby) {
    lobby_scroll_ = std::max(0.0f, lobby_scroll_ - delta * 56.0f);
    mark_dirty();
  }
}

void AppUI::on_char(wchar_t ch) {
  auto* val = focused_value();
  if (!val) return;
  if (ch == L'\b') {
    pop_utf8_char(*val);
    mark_dirty();
    return;
  }
  if (ch == L'\r' || ch == L'\n') {
    if (view_ == View::Setup) connect_server(server_input_);
    else if (view_ == View::Auth) submit_auth();
    else if (view_ == View::Welcome) confirm_name();
    else if (modal_ == Modal::CreateRoom || modal_ == Modal::EditRoom) save_room();
    else if (modal_ == Modal::JoinInvite) join_invite(invite_input_);
    return;
  }
  if (ch < 32) return;
  if (utf8_len(*val) >= focused_max_len()) return;
  std::wstring w(1, ch);
  val->append(util::to_utf8(w));
  mark_dirty();
}

void AppUI::on_key_down(WPARAM key) {
  if (key == VK_ESCAPE) {
    if (modal_ != Modal::None) { modal_ = Modal::None; focused_input_.clear(); mark_dirty(); }
    else if (fullscreen_) on_fullscreen_toggle();
    else if (config_.prefs.wide && view_ == View::Room) { config_.prefs.wide = false; config_.save(); mark_dirty(); }
    return;
  }
  if (key == VK_TAB) {
    if (view_ == View::Auth) {
      focused_input_ = (focused_input_ == "auth_user") ? "auth_pass" : "auth_user";
      mark_dirty();
    } else if (modal_ == Modal::CreateRoom || modal_ == Modal::EditRoom) {
      focused_input_ = (focused_input_ == "room_name") ? "room_desc" : "room_name";
      mark_dirty();
    }
    return;
  }
  if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) {
    auto* val = focused_value();
    if (!val) return;
    if (key == 'V') {
      std::string clip = util::read_from_clipboard(hwnd_);
      for (char& c : clip) if (c == '\r' || c == '\n') c = ' ';
      val->append(clip);
      mark_dirty();
    } else if (key == 'C') {
      util::copy_to_clipboard(hwnd_, *val);
    } else if (key == 'A') {
      // Simple clear-on-backspace hint: keep full value
    }
  }
}

}  // namespace piik::ui
