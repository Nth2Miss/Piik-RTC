#pragma once
#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>
#include "core/i18n_catalog.hpp"

namespace piik {

// Exact product rule: provider order is volc, volc2, agora, zego; volc & volc2 are recommended.
inline constexpr const char* kProviderOrder[4] = {"volc", "volc2", "agora", "zego"};
inline constexpr int kQuotaReserveMinutes = 500;
inline constexpr int kZegoMaxBitrate = 10000;

inline std::atomic<bool> g_english{false};

inline bool is_english() {
  return g_english.load(std::memory_order_relaxed);
}

inline void set_english(bool en) {
  g_english.store(en, std::memory_order_relaxed);
}

using I18nArg = std::pair<std::string_view, std::string>;

inline std::string t(std::string_view key) {
  const auto* e = i18n::find_entry(key);
  if (!e) return std::string(key);
  return std::string(is_english() ? e->en : e->zh);
}

inline std::string t(std::string_view key, std::initializer_list<I18nArg> params) {
  const std::string tmpl = t(key);
  std::string out;
  out.reserve(tmpl.size() + 16);
  for (size_t i = 0; i < tmpl.size(); ++i) {
    if (tmpl[i] == '{') {
      size_t close = tmpl.find('}', i + 1);
      if (close != std::string::npos) {
        std::string_view name(tmpl.data() + i + 1, close - i - 1);
        const I18nArg* found = nullptr;
        for (const auto& p : params) {
          if (p.first == name) {
            found = &p;
            break;
          }
        }
        if (found) {
          out.append(found->second);
          i = close;
          continue;
        }
      }
    }
    out.push_back(tmpl[i]);
  }
  return out;
}

inline std::string provider_label(const std::string& provider) {
  if (provider == "volc") return t("provider.volc");
  if (provider == "volc2") return t("provider.volc2");
  if (provider == "agora") return t("provider.agora");
  if (provider == "zego") return t("provider.zego");
  return provider;
}

inline bool provider_recommended(const std::string& provider) {
  return provider == "volc" || provider == "volc2";
}

struct Preferences {
  std::string resolution = "1080";  // "480", "720", "1080", "1440", "native"
  int fps = 30;                     // 15, 24, 30, 60
  int bitrate = 3000;               // kbps: 1000..16000
  std::string bitrate_mode = "auto";  // "auto", "manual"
  std::string optimization = "detail";  // "detail", "motion", "balanced"
  bool audio = true;
  bool filter_voice = true;
  bool include_self = false;
  int volume = 80;
  bool muted = false;
  std::string fit = "contain";  // "contain", "cover", "fill"
  bool wide = false;

  int auto_bitrate() const {
    if (resolution == "480") return fps >= 50 ? 2000 : 1000;
    if (resolution == "720") return fps >= 50 ? 5000 : (fps >= 24 ? 3000 : 2000);
    if (resolution == "1080") return fps >= 50 ? 16000 : (fps >= 24 ? 5000 : 3000);
    return fps >= 50 ? 16000 : (fps >= 24 ? 10000 : 5000);
  }
  int effective_bitrate() const {
    return bitrate_mode == "auto" ? auto_bitrate() : bitrate;
  }
  std::pair<int, int> target_dimensions(int source_w = 0, int source_h = 0) const {
    int w = 1920, h = 1080;
    if (resolution == "480") { w = 854; h = 480; }
    else if (resolution == "720") { w = 1280; h = 720; }
    else if (resolution == "1080") { w = 1920; h = 1080; }
    else if (resolution == "1440") { w = 2560; h = 1440; }
    else if (resolution == "native") {
      w = source_w > 0 ? source_w : 1920;
      h = source_h > 0 ? source_h : 1080;
    }
    if (source_w > 0 && source_h > 0) {
      double scale = std::min({1.0, static_cast<double>(w) / source_w, static_cast<double>(h) / source_h});
      w = std::max(2, static_cast<int>(source_w * scale) / 2 * 2);
      h = std::max(2, static_cast<int>(source_h * scale) / 2 * 2);
    }
    return {w, h};
  }
};

struct UsageInfo {
  std::string status = "loading";  // ok, partial, unconfigured, auth_expired, forbidden, unavailable, error
  bool has_remaining = false;
  bool has_total = false;
  bool has_used = false;
  double remaining = 0.0;
  double total = 0.0;
  double used = 0.0;
  double local_used = 0.0;
  std::string unit = "分钟";
  std::string basis;
  std::string kind;
  std::string from;
  std::string to;
  int delay_hours = -1;
  bool has_supplier = false;
  std::string supplier_status;
  bool supplier_has_remaining = false;
  double supplier_remaining = 0.0;
  bool supplier_has_total = false;
  double supplier_total = 0.0;
  bool supplier_has_used = false;
  double supplier_used = 0.0;
  std::string supplier_kind;

  bool is_low_balance() const {
    return status == "ok" && has_remaining && remaining <= static_cast<double>(kQuotaReserveMinutes);
  }
};

struct ServiceStatus {
  UsageInfo providers[4];  // indexed matching kProviderOrder
  std::string updated_at;
  int cache_seconds = 60;
  bool loaded = false;
  bool error = false;

  const UsageInfo& find(const std::string& name) const {
    for (int i = 0; i < 4; ++i) {
      if (name == kProviderOrder[i]) return providers[i];
    }
    return providers[0];
  }
};

struct Room {
  std::string id;
  std::string name;
  std::string description;
  std::string provider = "volc";
  std::string invite_key;
  std::string min_version;
  bool joinable = true;
  bool is_owner = false;
  int online_count = 0;
  int64_t created_at = 0;
  int64_t updated_at = 0;
  int64_t closes_at = 0;
};

struct Participant {
  uint32_t uid = 0;
  std::string name;
  bool sharing = false;
  bool is_owner = false;
  bool has_video = false;
  bool has_audio = false;
  std::string stream_id;
};

struct DesktopSource {
  std::string id;
  std::string kind = "window";  // "window" or "screen"
  std::string name;
  HWND hwnd = nullptr;
  DWORD pid = 0;
  std::string app_name;
  bool voice = false;
  bool minimized = false;
  int screen_index = -1;
  RECT bounds{};
  // Raw BGRA thumbnail & icon kept in memory (no JPEG/base64 round-trip)
  int thumb_w = 0;
  int thumb_h = 0;
  std::vector<uint8_t> thumb_bgra;
  int icon_w = 0;
  int icon_h = 0;
  std::vector<uint8_t> icon_bgra;
};

struct DesktopAppInfo {
  DWORD pid = 0;
  std::string name;
  std::string exe;
  std::string title;
  bool voice = false;
  int windows = 0;
};

struct CaptureSelection {
  std::string source_id;
  std::string kind = "window";
  std::string name;
  HWND hwnd = nullptr;
  int screen_index = -1;
  DWORD pid = 0;
  std::string audio_mode = "none";  // "none", "app", "system"
  DWORD filter_pid = 0;
  std::string filter_name;
};

struct LocalVideoStats {
  int width = 0;
  int height = 0;
  double capture_fps = 0.0;
  double encoder_fps = 0.0;
  double send_fps = 0.0;
  int64_t send_bitrate = 0;  // bps
  int rtt_ms = 0;
  int codec_type = 0;  // 0=unknown, 1=H264, 2=ByteVC1
  int encode_time_ms = 0;
  double cpu_app_percent = 0.0;
  bool d3d11_zero_copy = false;
  std::string encoder_path;
};

struct RemoteVideoStats {
  std::string stream_id;
  uint32_t uid = 0;
  std::string name;
  int width = 0;
  int height = 0;
  double decode_fps = 0.0;
  double render_fps = 0.0;
  int64_t receive_bitrate = 0;
  double loss_percent = 0.0;
  int rtt_ms = 0;
  int e2e_delay_ms = 0;
};

struct RawFrameI420 {
  std::string stream_id;
  int width = 0;
  int height = 0;
  std::vector<uint8_t> y;
  std::vector<uint8_t> u;
  std::vector<uint8_t> v;
  int y_stride = 0;
  int uv_stride = 0;
  int64_t timestamp_us = 0;
};

}  // namespace piik
