#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>
#include "net/http_client.hpp"

namespace piik::rtc {

struct RuntimeSpec {
  std::string key;           // "volc", "agora", "zego"
  std::string folder;        // "native-volc", "native-agora", "native-zego"
  std::string title;         // "火山原生组件", "声网原生组件", "即构原生组件"
  std::string version;       // "3.60.107", "4.6.2.70", "3.25.0.50976"
  std::string sdk;           // Full SDK version string
  std::string url;           // Official CDN archive URL
  int64_t archive_size = 0;  // Exact compressed archive byte size
  std::string sha256;        // Expected lowercase SHA-256 of archive
  std::string zip_prefix;    // Path inside archive before DLL name
  int strip_components = 0;
  std::vector<std::string> required_dlls;
  bool recommended = false;
  std::string size_hint;     // Human-readable download size (e.g. "约 52 MB")
};

struct RuntimeStatus {
  bool supported = false;
  bool available = false;
  bool bundled = false;
  std::string key;
  std::string title;
  std::string version;
  std::string installed_version;
  std::string size_hint;
  std::wstring directory;
};

struct RuntimeProgress {
  std::string phase;  // "downloading", "verifying", "extracting", "done"
  int percent = 0;
  int64_t received = 0;
  int64_t total = 0;
  double bytes_per_sec = 0.0;
};

class NativeRuntime {
 public:
  static std::string canonical_key(const std::string& provider);
  static const RuntimeSpec* spec_for(const std::string& provider);
  static bool headers_compiled_for(const std::string& provider);
  static std::wstring resolve_directory(const std::string& provider);
  static std::wstring prepare_load_directory(const std::string& provider);
  static void cleanup_stale_caches();
  static RuntimeStatus status(const std::string& provider);
  static bool uninstall(const std::string& provider, std::string& error);

  static bool install(net::HttpClient& http,
                      const std::string& provider,
                      const std::atomic<bool>& cancel_flag,
                      std::function<void(const RuntimeProgress&)> on_progress,
                      std::string& error);
};

}  // namespace piik::rtc
