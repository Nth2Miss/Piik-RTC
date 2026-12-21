#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include "core/json.hpp"

namespace piik::net {

struct HttpResponse {
  int status = 0;
  std::string body;
  std::string error;
  bool auth_required = false;
  bool ok() const { return status >= 200 && status < 300; }
  json::Value json() const { return json::parse_or_null(body); }
};

class HttpClient {
 public:
  HttpClient();
  ~HttpClient();

  void set_origin(const std::string& origin);
  std::string origin() const;

  void set_basic_auth(const std::string& user, const std::string& pass);
  void clear_basic_auth();
  std::string basic_auth_header() const;

  std::string identity_cookie() const;

  HttpResponse request(const std::string& method, const std::string& path, const std::string& json_body = "", int timeout_ms = 15000);
  HttpResponse get(const std::string& path, int timeout_ms = 15000) { return request("GET", path, "", timeout_ms); }
  HttpResponse post(const std::string& path, const json::Value& body, int timeout_ms = 15000) { return request("POST", path, body.dump(), timeout_ms); }
  HttpResponse patch(const std::string& path, const json::Value& body, int timeout_ms = 15000) { return request("PATCH", path, body.dump(), timeout_ms); }
  HttpResponse del(const std::string& path, int timeout_ms = 15000) { return request("DELETE", path, "", timeout_ms); }

  // Direct GET for external HTTPS URLs (e.g. GitHub Release update check)
  HttpResponse get_external(const std::string& url, int timeout_ms = 15000);

  // Speed probe for mirror ranking (requests first 256 KB via Range header)
  bool probe_download(const std::string& url,
                      int64_t& content_length,
                      double& speed_bps,
                      int timeout_ms = 6000,
                      const std::atomic<bool>* cancel_flag = nullptr);

  static bool probe_url(const std::shared_ptr<void>& session,
                        const std::string& url,
                        int64_t& content_length,
                        double& speed_bps,
                        int timeout_ms = 6000,
                        const std::atomic<bool>* cancel_flag = nullptr);
  static HttpResponse get_url(const std::shared_ptr<void>& session,
                              const std::string& url,
                              int timeout_ms = 15000);
  std::shared_ptr<void> session_handle() const { return session_; }

  // Streaming file download with redirect handling, progress updates, and cancellation
  bool download_file(const std::string& url,
                     const std::wstring& dest_path,
                     int timeout_ms,
                     std::function<void(int64_t received, int64_t total, double speed_bps)> on_progress,
                     const std::atomic<bool>* cancel_flag,
                     std::string& error);

 private:
  std::shared_ptr<void> session_;
  mutable std::mutex gate_;
  std::string origin_;
  std::string cookie_;
  std::string auth_user_;
  std::string auth_pass_;
};

}  // namespace piik::net
