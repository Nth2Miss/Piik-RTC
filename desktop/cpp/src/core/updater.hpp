#pragma once
#include <windows.h>
#include <atomic>
#include <functional>
#include <string>
#include <vector>
#include "net/http_client.hpp"

namespace piik::core {

struct ReleaseInfo {
  std::string version;
  std::string tag;
  std::string html_url;
  std::vector<std::string> asset_urls;
  std::vector<std::string> trusted_sha256s;
};

struct UpdateCheckResult {
  std::string state;  // "disabled", "latest", "available", "error"
  std::string current_version;
  std::string latest_version;
  std::string html_url;
  bool already_downloaded = false;
  std::string error;
  ReleaseInfo release;
};

struct UpdateProgress {
  std::string phase;  // "probing", "downloading", "verifying", "starting"
  int percent = -1;
  double bytes_per_sec = 0.0;
};

class Updater {
 public:
  static bool is_disabled();
  static std::wstring target_exe_path(const std::string& version);
  static UpdateCheckResult check(net::HttpClient& http, bool manual, const std::atomic<bool>& cancel_flag);
  static bool install(net::HttpClient& http,
                      const ReleaseInfo& release,
                      const std::atomic<bool>& cancel_flag,
                      std::function<void(const UpdateProgress&)> on_progress,
                      std::wstring& out_target_path,
                      std::string& error);
  static bool handoff_and_launch(const std::wstring& target_exe, std::string& error);
};

}  // namespace piik::core
