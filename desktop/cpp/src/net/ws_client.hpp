#pragma once
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include "core/json.hpp"

namespace piik::net {

class WsClient {
 public:
  using MessageCallback = std::function<void(const json::Value&)>;

  WsClient();
  ~WsClient();

  void connect(const std::string& origin,
               const std::string& cookie,
               const std::string& auth_header,
               const std::string& room_id,
               const std::string& session_key,
               MessageCallback on_message);
  void disconnect();
  bool send_json(const json::Value& value);
  bool is_connected() const { return connected_.load(); }

 private:
  void run_loop(std::string origin,
                std::string cookie,
                std::string auth_header,
                std::string room_id,
                std::string session_key,
                uint64_t generation);

  std::atomic<bool> stop_{true};
  std::atomic<bool> connected_{false};
  std::atomic<uint64_t> generation_{0};
  std::mutex send_gate_;
  void* session_ = nullptr;
  void* conn_ = nullptr;
  void* ws_ = nullptr;
  MessageCallback on_message_;
  std::thread thread_;
};

}  // namespace piik::net
