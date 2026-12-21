#pragma once
#include <string>
#include "json.hpp"
#include "models.hpp"
#include "util.hpp"

namespace piik {

struct AppConfig {
  std::string server_url;
  bool server_locked = false;
  bool remember_auth = true;
  bool dark_theme = false;
  bool theme_overridden = false;
  std::string lang = "zh";
  std::string username;
  int width = 1280;
  int height = 860;
  int x = -2147483647;
  int y = -2147483647;
  Preferences prefs;

  static std::wstring config_path() {
    return util::data_directory() + L"\\config.json";
  }
  static std::wstring server_lock_path() {
    return util::data_directory() + L"\\server.lock";
  }
  static std::wstring native_config_path() {
    return util::data_directory() + L"\\native-config.json";
  }
  static std::wstring auth_path() {
    return util::data_directory() + L"\\native-auth.json";
  }

  static std::string embedded_default_server() {
#ifdef PIIK_DEFAULT_SERVER_URL
    return util::normalize_origin(PIIK_DEFAULT_SERVER_URL);
#else
    return {};
#endif
  }

  static std::string read_server_lock() {
    std::string raw = util::read_text_file(server_lock_path());
    if (raw.empty()) return {};
    return util::normalize_origin(raw);
  }

  static void write_server_lock(const std::string& origin) {
    if (!origin.empty()) util::write_text_file(server_lock_path(), origin + "\n");
  }

  void load(const std::wstring& cmd_server = L"") {
    dark_theme = util::system_prefers_dark();

    // Load shared config.json (compatible with existing C# desktop app)
    std::string shared = util::read_text_file(config_path());
    if (!shared.empty()) {
      auto v = json::parse_or_null(shared);
      if (v.is_object()) {
        if (v.has("serverUrl")) server_url = util::normalize_origin(v["serverUrl"].str());
        if (v.has("rememberAuth")) remember_auth = v["rememberAuth"].as_bool(true);
        if (v.has("width")) width = std::max(980, v["width"].as_int(1280));
        if (v.has("height")) height = std::max(640, v["height"].as_int(860));
        if (v.has("x")) x = v["x"].as_int(x);
        if (v.has("y")) y = v["y"].as_int(y);
      }
    }

    // Load native client preferences
    std::string raw = util::read_text_file(native_config_path());
    if (!raw.empty()) {
      auto v = json::parse_or_null(raw);
      if (v.is_object()) {
        if (v.has("username")) username = v["username"].str();
        if (v.has("lang")) lang = (v["lang"].str() == "en") ? "en" : "zh";
        set_english(lang == "en");
        if (v.has("themeOverridden")) theme_overridden = v["themeOverridden"].as_bool(false);
        if (theme_overridden && v.has("darkTheme")) dark_theme = v["darkTheme"].as_bool(dark_theme);
        if (v.has("prefs") && v["prefs"].is_object()) {
          const auto& p = v["prefs"];
          if (p.has("resolution")) prefs.resolution = p["resolution"].str("1080");
          if (p.has("fps")) prefs.fps = p["fps"].as_int(30);
          if (p.has("bitrate")) {
            int b = p["bitrate"].as_int(3000);
            prefs.bitrate = (b >= 1000 && b <= 16000) ? ((b + 500) / 1000) * 1000 : 3000;
          }
          if (p.has("bitrateMode")) prefs.bitrate_mode = p["bitrateMode"].str("auto");
          if (p.has("optimization")) prefs.optimization = p["optimization"].str("detail");
          if (p.has("audio")) prefs.audio = p["audio"].as_bool(true);
          if (p.has("filterVoice")) prefs.filter_voice = p["filterVoice"].as_bool(true);
          if (p.has("includeSelf")) prefs.include_self = p["includeSelf"].as_bool(false);
          if (p.has("volume")) prefs.volume = std::clamp(p["volume"].as_int(80), 0, 100);
          if (p.has("muted")) prefs.muted = p["muted"].as_bool(false);
          if (p.has("fit")) prefs.fit = p["fit"].str("contain");
          if (p.has("wide")) prefs.wide = p["wide"].as_bool(false);
        }
      }
    }

    // Server URL resolution (exact parity with legacy Config.cs):
    // 1) Embedded compile-time URL locks server & writes server.lock (ignores config, --server, PIIK_SERVER_URL)
    // 2) Existing server.lock locks server across updates
    // 3) Unlocked priority: --server= CLI arg > PIIK_SERVER_URL env > saved config.json
    std::string embedded = embedded_default_server();
    std::string persisted_lock = read_server_lock();
    if (!embedded.empty()) {
      server_url = embedded;
      server_locked = true;
      write_server_lock(server_url);
    } else if (!persisted_lock.empty()) {
      server_url = persisted_lock;
      server_locked = true;
      write_server_lock(server_url);
    } else {
      server_locked = false;
      if (!cmd_server.empty()) {
        auto norm = util::normalize_origin(util::to_utf8(cmd_server));
        if (!norm.empty()) server_url = norm;
      } else {
        wchar_t env[512]{};
        DWORD n = GetEnvironmentVariableW(L"PIIK_SERVER_URL", env, 512);
        if (n > 0 && n < 512) {
          auto norm = util::normalize_origin(util::to_utf8(env));
          if (!norm.empty()) server_url = norm;
        }
      }
    }
  }

  void save() const {
    // Keep config.json compatible with the WebView2 desktop client
    json::Value shared = json::Value::object();
    shared["serverUrl"] = server_url;
    shared["rememberAuth"] = remember_auth;
    shared["width"] = width;
    shared["height"] = height;
    shared["x"] = x;
    shared["y"] = y;
    util::write_text_file(config_path(), shared.dump());

    json::Value native = json::Value::object();
    native["username"] = username;
    native["lang"] = lang;
    native["themeOverridden"] = theme_overridden;
    native["darkTheme"] = dark_theme;
    json::Value p = json::Value::object();
    p["resolution"] = prefs.resolution;
    p["fps"] = prefs.fps;
    p["bitrate"] = prefs.bitrate;
    p["bitrateMode"] = prefs.bitrate_mode;
    p["optimization"] = prefs.optimization;
    p["audio"] = prefs.audio;
    p["filterVoice"] = prefs.filter_voice;
    p["includeSelf"] = prefs.include_self;
    p["volume"] = prefs.volume;
    p["muted"] = prefs.muted;
    p["fit"] = prefs.fit;
    p["wide"] = prefs.wide;
    native["prefs"] = std::move(p);
    util::write_text_file(native_config_path(), native.dump());
  }

  static void save_credential(const std::string& origin, const std::string& user, const std::string& pass) {
    if (origin.empty()) return;
    json::Value root = json::parse_or_null(util::read_text_file(auth_path()));
    if (!root.is_object()) root = json::Value::object();
    json::Value entry = json::Value::object();
    entry["user"] = user;
    entry["pass"] = util::dpapi_protect(pass);
    root[origin] = std::move(entry);
    util::write_text_file(auth_path(), root.dump());
  }

  static bool load_credential(const std::string& origin, std::string& user, std::string& pass) {
    json::Value root = json::parse_or_null(util::read_text_file(auth_path()));
    if (!root.is_object() || !root.has(origin)) return false;
    const auto& entry = root[origin];
    if (!entry.is_object()) return false;
    user = entry["user"].str();
    pass = util::dpapi_unprotect(entry["pass"].str());
    return !user.empty() || !pass.empty();
  }

  static void remove_credential(const std::string& origin) {
    json::Value root = json::parse_or_null(util::read_text_file(auth_path()));
    if (!root.is_object() || !root.has(origin)) return;
    root.as_object().erase(origin);
    util::write_text_file(auth_path(), root.dump());
  }

  static void save_cookie(const std::string& origin, const std::string& cookie_value) {
    json::Value root = json::parse_or_null(util::read_text_file(util::data_directory() + L"\\native-cookies.json"));
    if (!root.is_object()) root = json::Value::object();
    root[origin] = util::dpapi_protect(cookie_value);
    util::write_text_file(util::data_directory() + L"\\native-cookies.json", root.dump());
  }

  static std::string load_cookie(const std::string& origin) {
    json::Value root = json::parse_or_null(util::read_text_file(util::data_directory() + L"\\native-cookies.json"));
    if (!root.is_object() || !root.has(origin)) return {};
    return util::dpapi_unprotect(root[origin].str());
  }
};

}  // namespace piik
