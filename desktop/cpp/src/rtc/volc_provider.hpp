#pragma once
#include <d3d11.h>
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include "core/models.hpp"

namespace piik::rtc {

struct RtcCallbacks {
  std::function<void(const std::string& state)> on_connection;
  std::function<void()> on_token_will_expire;
  std::function<void(uint32_t uid, const std::string& stream_id, bool is_video, bool published)> on_publication;
  std::function<void(uint32_t uid)> on_user_left;
  std::function<void(const LocalVideoStats&)> on_local_stats;
  std::function<void(const RemoteVideoStats&)> on_remote_stats;
  std::function<void(const std::string& message)> on_error;
  std::function<void(const RawFrameI420&)> on_remote_frame;
};

class VolcProvider {
 public:
  VolcProvider();
  ~VolcProvider();

  static std::wstring find_component_directory();
  static bool is_available();

  bool join(const std::string& app_id,
            const std::string& room_id,
            const std::string& token,
            uint32_t uid,
            ID3D11Device* d3d_device,
            ID3D11DeviceContext* d3d_context,
            const RtcCallbacks& callbacks,
            std::string& error);
  void leave();

  bool start_video(int width, int height, int fps, int max_bitrate_kbps, const std::string& optimization, std::string& error);
  void stop_video();
  bool start_audio();
  void stop_audio();

  // Returns false if D3D11 texture input was rejected so caller enables CPU BGRA fallback.
  bool push_d3d11_texture(ID3D11Texture2D* texture, int width, int height, int64_t timestamp_us, bool is_nv12);
  bool push_bgra_frame(const uint8_t* data, int stride, int width, int height, int64_t timestamp_us);
  void push_pcm_audio(const int16_t* samples, size_t frame_count, int sample_rate, int channels);

  bool subscribe_video(const std::string& stream_id, bool enabled);
  bool subscribe_audio(const std::string& stream_id, bool enabled);
  void request_key_frame(const std::string& stream_id);
  void set_playback_volume(int volume);
  void renew_token(const std::string& token);

  bool is_joined() const { return joined_.load(); }
  bool using_d3d11_zero_copy() const { return d3d11_active_.load(); }
  bool needs_bgra_fallback() const { return bgra_fallback_.load(); }
  std::string encoder_path() const;
  std::string sdk_version() const;

 private:
  bool ensure_dll_loaded(std::string& error);

  std::mutex gate_;
  std::atomic<bool> joined_{false};
  std::atomic<bool> publishing_video_{false};
  std::atomic<bool> publishing_audio_{false};
  std::atomic<bool> d3d11_active_{false};
  std::atomic<bool> bgra_fallback_{false};
  std::atomic<int> d3d11_reject_count_{0};
  std::string encoder_path_ = "未启动";
  RtcCallbacks callbacks_;
  void* impl_ = nullptr;
  ID3D11Device* d3d_device_ = nullptr;
  ID3D11DeviceContext* d3d_context_ = nullptr;
  int16_t audio_pending_[4800 * 2]{};
  size_t audio_pending_frames_ = 0;
  int audio_rate_ = 0;
  int audio_channels_ = 0;
  std::mutex audio_gate_;
};

}  // namespace piik::rtc
