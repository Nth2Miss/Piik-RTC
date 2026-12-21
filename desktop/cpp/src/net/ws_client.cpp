#include "ws_client.hpp"
#include <windows.h>
#include <winhttp.h>
#include <vector>
#include "core/util.hpp"

namespace piik::net {

WsClient::WsClient() = default;
WsClient::~WsClient() { disconnect(); }

void WsClient::connect(const std::string& origin,
                       const std::string& cookie,
                       const std::string& auth_header,
                       const std::string& room_id,
                       const std::string& session_key,
                       MessageCallback on_message) {
  disconnect();
  on_message_ = std::move(on_message);
  stop_.store(false);
  uint64_t gen = ++generation_;
  thread_ = std::thread(&WsClient::run_loop, this, origin, cookie, auth_header, room_id, session_key, gen);
}

void WsClient::disconnect() {
  stop_.store(true);
  ++generation_;
  connected_.store(false);
  {
    std::lock_guard<std::mutex> lock(send_gate_);
    if (ws_) {
      WinHttpWebSocketClose(static_cast<HINTERNET>(ws_), WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
      WinHttpCloseHandle(static_cast<HINTERNET>(ws_));
      ws_ = nullptr;
    }
    if (conn_) {
      WinHttpCloseHandle(static_cast<HINTERNET>(conn_));
      conn_ = nullptr;
    }
    if (session_) {
      WinHttpCloseHandle(static_cast<HINTERNET>(session_));
      session_ = nullptr;
    }
  }
  if (thread_.joinable()) thread_.join();
}

bool WsClient::send_json(const json::Value& value) {
  std::lock_guard<std::mutex> lock(send_gate_);
  if (!ws_ || !connected_.load()) return false;
  std::string text = value.dump();
  DWORD err = WinHttpWebSocketSend(static_cast<HINTERNET>(ws_),
                                   WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                                   const_cast<char*>(text.data()),
                                   static_cast<DWORD>(text.size()));
  return err == NO_ERROR;
}

void WsClient::run_loop(std::string origin,
                        std::string cookie,
                        std::string auth_header,
                        std::string room_id,
                        std::string session_key,
                        uint64_t generation) {
  bool https = false;
  std::string host, dummy;
  int port = 80;
  if (!util::parse_url(origin, https, host, port, dummy)) return;

  int backoff_ms = 1000;
  while (!stop_.load() && generation_.load() == generation) {
    HINTERNET session = WinHttpOpen(L"Piik-RTC-Native-WS", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) session = WinHttpOpen(L"Piik-RTC-Native-WS", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET conn = session ? WinHttpConnect(session, util::to_wide(host).c_str(), static_cast<INTERNET_PORT>(port), 0) : nullptr;
    HINTERNET req = conn ? WinHttpOpenRequest(conn, L"GET", L"/ws", nullptr, WINHTTP_NO_REFERER,
                                              WINHTTP_DEFAULT_ACCEPT_TYPES, https ? WINHTTP_FLAG_SECURE : 0) : nullptr;
    HINTERNET ws = nullptr;
    bool upgraded = false;
    if (req) {
      WinHttpSetTimeouts(req, 10000, 10000, 10000, 60000);
      WinHttpSetOption(req, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0);
      std::wstring headers;
      if (!cookie.empty()) headers += L"Cookie: screen_identity=" + util::to_wide(cookie) + L"\r\n";
      if (!auth_header.empty()) headers += L"Authorization: " + util::to_wide(auth_header) + L"\r\n";
      if (WinHttpSendRequest(req, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
                             headers.empty() ? 0 : static_cast<DWORD>(headers.size()),
                             WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
          WinHttpReceiveResponse(req, nullptr)) {
        ws = WinHttpWebSocketCompleteUpgrade(req, 0);
        upgraded = (ws != nullptr);
      }
      WinHttpCloseHandle(req);
    }

    if (upgraded && !stop_.load() && generation_.load() == generation) {
      {
        std::lock_guard<std::mutex> lock(send_gate_);
        session_ = session;
        conn_ = conn;
        ws_ = ws;
        connected_.store(true);
      }
      backoff_ms = 1000;
      util::log_write("ws connected");

      json::Value sub = json::Value::object();
      sub["type"] = "subscribe";
      sub["roomId"] = room_id;
      sub["sessionKey"] = session_key;
      send_json(sub);

      std::string message;
      std::vector<char> buf(4096);
      while (!stop_.load() && generation_.load() == generation) {
        DWORD read = 0;
        WINHTTP_WEB_SOCKET_BUFFER_TYPE type = WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE;
        DWORD err = WinHttpWebSocketReceive(ws, buf.data(), static_cast<DWORD>(buf.size()), &read, &type);
        if (err != NO_ERROR) break;
        if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) break;
        if (read > 0) message.append(buf.data(), read);
        if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) {
          json::Value parsed;
          if (json::parse(message, parsed) && on_message_) on_message_(parsed);
          message.clear();
        }
        if (message.size() > 65536) message.clear();
      }
    }

    connected_.store(false);
    {
      std::lock_guard<std::mutex> lock(send_gate_);
      if (ws_ == ws && ws) { WinHttpCloseHandle(ws); ws_ = nullptr; }
      else if (ws) WinHttpCloseHandle(ws);
      if (conn_ == conn && conn) { WinHttpCloseHandle(conn); conn_ = nullptr; }
      else if (conn) WinHttpCloseHandle(conn);
      if (session_ == session && session) { WinHttpCloseHandle(session); session_ = nullptr; }
      else if (session) WinHttpCloseHandle(session);
    }

    if (stop_.load() || generation_.load() != generation) break;
    int slept = 0;
    while (slept < backoff_ms && !stop_.load() && generation_.load() == generation) {
      Sleep(100);
      slept += 100;
    }
    backoff_ms = std::min(15000, backoff_ms * 2);
  }
}

}  // namespace piik::net
