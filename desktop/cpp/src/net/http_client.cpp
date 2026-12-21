#include "http_client.hpp"
#include <windows.h>
#include <winhttp.h>
#include <algorithm>
#include <chrono>
#include <vector>
#include "core/config.hpp"
#include "core/util.hpp"

#ifndef PIIK_APP_VERSION
#define PIIK_APP_VERSION "1.2.8"
#endif

namespace piik::net {

HttpClient::HttpClient() {
  HINTERNET h = WinHttpOpen(L"Piik-RTC-Native/" PIIK_APP_VERSION,
                            WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                            WINHTTP_NO_PROXY_NAME,
                            WINHTTP_NO_PROXY_BYPASS, 0);
  if (!h) {
    h = WinHttpOpen(L"Piik-RTC-Native/" PIIK_APP_VERSION,
                    WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                    WINHTTP_NO_PROXY_NAME,
                    WINHTTP_NO_PROXY_BYPASS, 0);
  }
  if (h) {
    session_ = std::shared_ptr<void>(h, [](void* ptr) {
      if (ptr) WinHttpCloseHandle(static_cast<HINTERNET>(ptr));
    });
  }
}

HttpClient::~HttpClient() {
  session_.reset();
}

void HttpClient::set_origin(const std::string& origin) {
  std::lock_guard<std::mutex> lock(gate_);
  if (origin_ != origin) {
    origin_ = origin;
    cookie_ = AppConfig::load_cookie(origin_);
  }
}

std::string HttpClient::origin() const {
  std::lock_guard<std::mutex> lock(gate_);
  return origin_;
}

void HttpClient::set_basic_auth(const std::string& user, const std::string& pass) {
  std::lock_guard<std::mutex> lock(gate_);
  auth_user_ = user;
  auth_pass_ = pass;
}

void HttpClient::clear_basic_auth() {
  std::lock_guard<std::mutex> lock(gate_);
  auth_user_.clear();
  auth_pass_.clear();
}

std::string HttpClient::basic_auth_header() const {
  std::lock_guard<std::mutex> lock(gate_);
  if (auth_user_.empty() && auth_pass_.empty()) return {};
  std::string raw = auth_user_ + ":" + auth_pass_;
  return "Basic " + util::base64_encode(reinterpret_cast<const uint8_t*>(raw.data()), raw.size());
}

std::string HttpClient::identity_cookie() const {
  std::lock_guard<std::mutex> lock(gate_);
  return cookie_;
}

static std::string extract_cookie(HINTERNET req, const std::string& name) {
  DWORD idx = 0;
  std::string prefix = name + "=";
  while (true) {
    DWORD size = 0;
    WinHttpQueryHeaders(req, WINHTTP_QUERY_SET_COOKIE, WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &size, &idx);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || size == 0) break;
    std::wstring buf(size / sizeof(wchar_t) + 1, L'\0');
    if (!WinHttpQueryHeaders(req, WINHTTP_QUERY_SET_COOKIE, WINHTTP_HEADER_NAME_BY_INDEX, buf.data(), &size, &idx)) break;
    std::string header = util::to_utf8(buf.c_str());
    size_t pos = header.find(prefix);
    if (pos == 0) {
      size_t end = header.find(';', pos);
      return end == std::string::npos ? header.substr(prefix.size()) : header.substr(prefix.size(), end - prefix.size());
    }
  }
  return {};
}

HttpResponse HttpClient::request(const std::string& method, const std::string& path, const std::string& json_body, int timeout_ms) {
  HttpResponse resp;
  if (!session_) {
    resp.error = t("net.initFailed");
    return resp;
  }

  std::string origin_copy, cookie_copy, auth_header;
  {
    std::lock_guard<std::mutex> lock(gate_);
    origin_copy = origin_;
    cookie_copy = cookie_;
    if (!auth_user_.empty() || !auth_pass_.empty()) {
      std::string raw = auth_user_ + ":" + auth_pass_;
      auth_header = "Basic " + util::base64_encode(reinterpret_cast<const uint8_t*>(raw.data()), raw.size());
    }
  }

  if (origin_copy.empty()) {
    resp.error = t("net.serverNotSet");
    return resp;
  }

  bool https = false;
  std::string host, dummy;
  int port = 80;
  if (!util::parse_url(origin_copy, https, host, port, dummy)) {
    resp.error = t("net.invalidServerUrl");
    return resp;
  }

  std::wstring whost = util::to_wide(host);
  HINTERNET conn = WinHttpConnect(static_cast<HINTERNET>(session_.get()), whost.c_str(), static_cast<INTERNET_PORT>(port), 0);
  if (!conn) {
    resp.error = t("net.connectErrorCode", {{"code", std::to_string(GetLastError())}});
    return resp;
  }

  std::wstring wmethod = util::to_wide(method);
  std::wstring wpath = util::to_wide(path);
  DWORD flags = https ? WINHTTP_FLAG_SECURE : 0;
  HINTERNET req = WinHttpOpenRequest(conn, wmethod.c_str(), wpath.c_str(), nullptr,
                                     WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
  if (!req) {
    resp.error = t("net.createRequestFailed", {{"code", std::to_string(GetLastError())}});
    WinHttpCloseHandle(conn);
    return resp;
  }

  WinHttpSetTimeouts(req, timeout_ms, timeout_ms, timeout_ms, timeout_ms);
  // Disable automatic credentials UI / auto-logon so we handle 401 cleanly
  DWORD disable_flags = WINHTTP_DISABLE_COOKIES;
  WinHttpSetOption(req, WINHTTP_OPTION_DISABLE_FEATURE, &disable_flags, sizeof(disable_flags));

  std::wstring headers;
  headers += L"Accept: application/json\r\n";
  headers += L"X-Client-Version: " + util::to_wide(PIIK_APP_VERSION) + L"\r\n";
  headers += L"X-Desktop-Version: " + util::to_wide(PIIK_APP_VERSION) + L"\r\n";
  if (!json_body.empty()) headers += L"Content-Type: application/json\r\n";
  if (!cookie_copy.empty()) headers += L"Cookie: screen_identity=" + util::to_wide(cookie_copy) + L"\r\n";
  if (!auth_header.empty()) headers += L"Authorization: " + util::to_wide(auth_header) + L"\r\n";

  BOOL ok = WinHttpSendRequest(
      req,
      headers.c_str(), static_cast<DWORD>(headers.size()),
      json_body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(json_body.data()),
      static_cast<DWORD>(json_body.size()),
      static_cast<DWORD>(json_body.size()),
      0);

  if (ok) ok = WinHttpReceiveResponse(req, nullptr);
  if (!ok) {
    DWORD err = GetLastError();
    resp.error = err == ERROR_WINHTTP_TIMEOUT
                     ? t("net.requestTimedOutDetail")
                     : t("net.connectNetworkError", {{"code", std::to_string(err)}});
    WinHttpCloseHandle(req);
    WinHttpCloseHandle(conn);
    return resp;
  }

  DWORD status_code = 0;
  DWORD size = sizeof(status_code);
  WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                      WINHTTP_HEADER_NAME_BY_INDEX, &status_code, &size, WINHTTP_NO_HEADER_INDEX);
  resp.status = static_cast<int>(status_code);
  if (resp.status == 401) {
    // Check if it's HTTP Basic Auth (WWW-Authenticate header) vs app 401 ("请先输入用户名")
    DWORD auth_size = 0;
    WinHttpQueryHeaders(req, WINHTTP_QUERY_WWW_AUTHENTICATE, WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &auth_size, WINHTTP_NO_HEADER_INDEX);
    if (auth_size > 0) resp.auth_required = true;
  }

  std::string new_cookie = extract_cookie(req, "screen_identity");
  if (!new_cookie.empty()) {
    std::lock_guard<std::mutex> lock(gate_);
    cookie_ = new_cookie;
    AppConfig::save_cookie(origin_, cookie_);
  }

  std::vector<char> chunk;
  while (true) {
    DWORD avail = 0;
    if (!WinHttpQueryDataAvailable(req, &avail) || avail == 0) break;
    if (avail > 1024 * 1024) avail = 1024 * 1024;
    chunk.resize(avail);
    DWORD read = 0;
    if (!WinHttpReadData(req, chunk.data(), avail, &read) || read == 0) break;
    resp.body.append(chunk.data(), read);
    if (resp.body.size() > 8 * 1024 * 1024) break;
  }

  if (!resp.ok() && resp.error.empty()) {
    auto j = resp.json();
    if (j.is_object() && j.has("error") && j["error"].is_string()) {
      resp.error = j["error"].as_string();
    } else if (resp.auth_required) {
      resp.error = t("net.authRequired");
    } else {
      resp.error = t("net.httpFailedStatus", {{"status", std::to_string(resp.status)}});
    }
  }

  WinHttpCloseHandle(req);
  WinHttpCloseHandle(conn);
  return resp;
}

HttpResponse HttpClient::get_external(const std::string& url, int timeout_ms) {
  return get_url(session_, url, timeout_ms);
}

HttpResponse HttpClient::get_url(const std::shared_ptr<void>& session, const std::string& url, int timeout_ms) {
  HttpResponse resp;
  if (!session) {
    resp.error = t("net.uninitialized");
    return resp;
  }
  bool https = true;
  std::string host, path;
  int port = 443;
  if (!util::parse_url(url, https, host, port, path)) {
    resp.error = t("net.invalidUrl");
    return resp;
  }
  HINTERNET conn = WinHttpConnect(static_cast<HINTERNET>(session.get()), util::to_wide(host).c_str(), static_cast<INTERNET_PORT>(port), 0);
  if (!conn) { resp.error = t("net.connectFailed"); return resp; }
  HINTERNET req = WinHttpOpenRequest(conn, L"GET", util::to_wide(path).c_str(), nullptr,
                                     WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, https ? WINHTTP_FLAG_SECURE : 0);
  if (!req) { WinHttpCloseHandle(conn); resp.error = t("net.createReqFailed"); return resp; }
  WinHttpSetTimeouts(req, timeout_ms, timeout_ms, timeout_ms, timeout_ms);
  DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
  WinHttpSetOption(req, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect));
  DWORD decomp = WINHTTP_DECOMPRESSION_FLAG_GZIP | WINHTTP_DECOMPRESSION_FLAG_DEFLATE;
  WinHttpSetOption(req, WINHTTP_OPTION_DECOMPRESSION, &decomp, sizeof(decomp));
  const wchar_t* headers = L"Accept: application/vnd.github+json, application/json\r\nUser-Agent: Piik-RTC-Native\r\n";
  if (WinHttpSendRequest(req, headers, static_cast<DWORD>(wcslen(headers)), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
      WinHttpReceiveResponse(req, nullptr)) {
    DWORD status_code = 0, sz = sizeof(status_code);
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status_code, &sz, WINHTTP_NO_HEADER_INDEX);
    resp.status = static_cast<int>(status_code);
    std::vector<char> chunk;
    while (true) {
      DWORD avail = 0;
      if (!WinHttpQueryDataAvailable(req, &avail) || avail == 0) break;
      if (avail > 256 * 1024) avail = 256 * 1024;
      chunk.resize(avail);
      DWORD read = 0;
      if (!WinHttpReadData(req, chunk.data(), avail, &read) || read == 0) break;
      resp.body.append(chunk.data(), read);
      if (resp.body.size() > 2 * 1024 * 1024) break;
    }
    if (!resp.ok()) {
      auto j = resp.json();
      if (j.is_object() && j.has("message") && j["message"].is_string()) {
        resp.error = "HTTP " + std::to_string(resp.status) + " (" + j["message"].as_string() + ")";
      } else if (j.is_object() && j.has("error") && j["error"].is_string()) {
        resp.error = j["error"].as_string();
      } else {
        resp.error = "HTTP " + std::to_string(resp.status);
      }
    }
  } else {
    DWORD err = GetLastError();
    resp.error = err == ERROR_WINHTTP_TIMEOUT
                     ? t("net.requestTimedOut")
                     : t("net.requestFailedCode", {{"code", std::to_string(err)}});
  }
  WinHttpCloseHandle(req);
  WinHttpCloseHandle(conn);
  return resp;
}

bool HttpClient::probe_download(const std::string& url,
                                int64_t& content_length,
                                double& speed_bps,
                                int timeout_ms,
                                const std::atomic<bool>* cancel_flag) {
  return probe_url(session_, url, content_length, speed_bps, timeout_ms, cancel_flag);
}

bool HttpClient::probe_url(const std::shared_ptr<void>& session,
                           const std::string& url,
                           int64_t& content_length,
                           double& speed_bps,
                           int timeout_ms,
                           const std::atomic<bool>* cancel_flag) {
  content_length = -1;
  speed_bps = 0.0;
  if (!session || (cancel_flag && cancel_flag->load())) return false;
  bool https = true;
  std::string host, path;
  int port = 443;
  if (!util::parse_url(url, https, host, port, path)) return false;

  HINTERNET conn = WinHttpConnect(static_cast<HINTERNET>(session.get()), util::to_wide(host).c_str(), static_cast<INTERNET_PORT>(port), 0);
  if (!conn) return false;
  HINTERNET req = WinHttpOpenRequest(conn, L"GET", util::to_wide(path).c_str(), nullptr,
                                     WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, https ? WINHTTP_FLAG_SECURE : 0);
  if (!req) { WinHttpCloseHandle(conn); return false; }

  WinHttpSetTimeouts(req, timeout_ms, timeout_ms, timeout_ms, timeout_ms);
  DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
  WinHttpSetOption(req, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect));
  const wchar_t* headers = L"Range: bytes=0-262143\r\nUser-Agent: Piik-RTC-Native\r\n";

  bool ok = false;
  auto t0 = std::chrono::steady_clock::now();
  if (WinHttpSendRequest(req, headers, static_cast<DWORD>(wcslen(headers)), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
      WinHttpReceiveResponse(req, nullptr)) {
    DWORD status = 0, sz = sizeof(status);
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
    bool is_html = false;
    wchar_t ct_buf[128]{};
    DWORD ct_sz = sizeof(ct_buf);
    if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_TYPE, WINHTTP_HEADER_NAME_BY_INDEX, ct_buf, &ct_sz, WINHTTP_NO_HEADER_INDEX)) {
      std::string ct = util::to_lower(util::to_utf8(ct_buf));
      if (ct.find("text/html") != std::string::npos) is_html = true;
    }
    if (status >= 200 && status < 300 && !is_html) {
      wchar_t cr_buf[128]{};
      DWORD cr_sz = sizeof(cr_buf);
      if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_RANGE, WINHTTP_HEADER_NAME_BY_INDEX, cr_buf, &cr_sz, WINHTTP_NO_HEADER_INDEX)) {
        std::string cr = util::to_utf8(cr_buf);
        size_t slash = cr.rfind('/');
        if (slash != std::string::npos) {
          int64_t len = std::atoll(cr.c_str() + slash + 1);
          if (len > 0) content_length = len;
        }
      }
      if (content_length < 0) {
        wchar_t cl_buf[64]{};
        DWORD cl_sz = sizeof(cl_buf);
        if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, cl_buf, &cl_sz, WINHTTP_NO_HEADER_INDEX)) {
          int64_t len = _wtoi64(cl_buf);
          if (len > 0) content_length = len;
        }
      }
      int64_t received = 0;
      std::vector<char> buf(32768);
      while (received < 262144) {
        if (cancel_flag && cancel_flag->load()) break;
        auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration_cast<std::chrono::milliseconds>(now - t0).count() > timeout_ms) break;
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(req, &avail) || avail == 0) break;
        DWORD want = std::min<DWORD>(avail, static_cast<DWORD>(buf.size()));
        DWORD read = 0;
        if (!WinHttpReadData(req, buf.data(), want, &read) || read == 0) break;
        received += read;
      }
      auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      if (received > 0 && !(cancel_flag && cancel_flag->load())) {
        speed_bps = static_cast<double>(received) / std::max(elapsed, 0.001);
        ok = true;
      }
    }
  }
  WinHttpCloseHandle(req);
  WinHttpCloseHandle(conn);
  return ok;
}

bool HttpClient::download_file(const std::string& url,
                               const std::wstring& dest_path,
                               int timeout_ms,
                               std::function<void(int64_t received, int64_t total, double speed_bps)> on_progress,
                               const std::atomic<bool>* cancel_flag,
                               std::string& error) {
  error.clear();
  if (!session_) { error = t("net.uninitialized"); return false; }
  bool https = true;
  std::string host, path;
  int port = 443;
  if (!util::parse_url(url, https, host, port, path)) {
    error = t("net.invalidDownloadUrl");
    return false;
  }

  HINTERNET conn = WinHttpConnect(static_cast<HINTERNET>(session_.get()), util::to_wide(host).c_str(), static_cast<INTERNET_PORT>(port), 0);
  if (!conn) { error = t("net.downloadConnectFailed"); return false; }
  HINTERNET req = WinHttpOpenRequest(conn, L"GET", util::to_wide(path).c_str(), nullptr,
                                     WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, https ? WINHTTP_FLAG_SECURE : 0);
  if (!req) {
    WinHttpCloseHandle(conn);
    error = t("net.downloadCreateReqFailed");
    return false;
  }

  WinHttpSetTimeouts(req, 15000, 15000, 20000, timeout_ms);
  DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
  WinHttpSetOption(req, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect));
  const wchar_t* headers = L"Accept: application/octet-stream, */*\r\nUser-Agent: Piik-RTC-Native\r\n";

  bool ok = false;
  if (WinHttpSendRequest(req, headers, static_cast<DWORD>(wcslen(headers)), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
      WinHttpReceiveResponse(req, nullptr)) {
    DWORD status = 0, sz = sizeof(status);
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
    if (status < 200 || status >= 300) {
      error = "HTTP " + std::to_string(status);
    } else {
      int64_t total = -1;
      wchar_t cl_buf[64]{};
      DWORD cl_sz = sizeof(cl_buf);
      if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, cl_buf, &cl_sz, WINHTTP_NO_HEADER_INDEX)) {
        int64_t len = _wtoi64(cl_buf);
        if (len > 0) total = len;
      }

      HANDLE file = CreateFileW(dest_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (file == INVALID_HANDLE_VALUE) {
        error = t("net.localWriteFailed", {{"code", std::to_string(GetLastError())}});
      } else {
        auto started = std::chrono::steady_clock::now();
        auto last_report = started;
        int64_t received = 0;
        std::vector<char> buf(65536);
        bool write_ok = true;
        while (true) {
          if (cancel_flag && cancel_flag->load()) {
            error = t("net.downloadCanceled");
            write_ok = false;
            break;
          }
          DWORD avail = 0;
          if (!WinHttpQueryDataAvailable(req, &avail)) {
            error = t("net.networkReadInterrupted", {{"code", std::to_string(GetLastError())}});
            write_ok = false;
            break;
          }
          if (avail == 0) break;
          while (avail > 0) {
            DWORD want = std::min<DWORD>(avail, static_cast<DWORD>(buf.size()));
            DWORD read = 0;
            if (!WinHttpReadData(req, buf.data(), want, &read)) {
              error = t("net.downloadReadFailed", {{"code", std::to_string(GetLastError())}});
              write_ok = false;
              break;
            }
            if (read == 0) { avail = 0; break; }
            DWORD written = 0;
            if (!WriteFile(file, buf.data(), read, &written, nullptr) || written != read) {
              error = t("net.diskWriteFailed");
              write_ok = false;
              break;
            }
            received += read;
            avail -= read;
            auto now = std::chrono::steady_clock::now();
            if (on_progress && std::chrono::duration_cast<std::chrono::milliseconds>(now - last_report).count() >= 100) {
              double sec = std::max(0.001, std::chrono::duration<double>(now - started).count());
              on_progress(received, total, static_cast<double>(received) / sec);
              last_report = now;
            }
          }
          if (!write_ok) break;
        }
        CloseHandle(file);
        if (write_ok) {
          if (total > 0 && received != total) {
            error = t("net.downloadIncomplete");
          } else if (received == 0) {
            error = t("net.downloadEmpty");
          } else {
            double sec = std::max(0.001, std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
            if (on_progress) on_progress(received, total > 0 ? total : received, static_cast<double>(received) / sec);
            ok = true;
          }
        }
        if (!ok) DeleteFileW(dest_path.c_str());
      }
    }
  } else {
    DWORD err = GetLastError();
    error = err == ERROR_WINHTTP_TIMEOUT ? t("net.downloadTimedOut") : t("net.networkErrorCode", {{"code", std::to_string(err)}});
  }
  WinHttpCloseHandle(req);
  WinHttpCloseHandle(conn);
  return ok;
}

}  // namespace piik::net
