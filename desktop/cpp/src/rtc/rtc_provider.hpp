#pragma once
#include <d3d11.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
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

// Accumulates variable-size WASAPI PCM buffers and emits exact 10ms slices expected by RTC SDKs.
class PcmChunker {
 public:
  template <typename EmitFn>
  void push(const int16_t* samples, size_t frame_count, int sample_rate, int channels, EmitFn&& emit) {
    if (!samples || frame_count == 0 || sample_rate <= 0) return;
    channels = std::clamp(channels, 1, 2);
    size_t chunk_frames = static_cast<size_t>(std::max(1, sample_rate / 100));

    std::lock_guard<std::mutex> lock(gate_);
    if (sample_rate != rate_ || channels != channels_) {
      rate_ = sample_rate;
      channels_ = channels;
      pending_frames_ = 0;
    }

    size_t offset = 0;
    size_t max_buf_frames = (sizeof(pending_) / sizeof(int16_t)) / static_cast<size_t>(channels);
    while (offset < frame_count) {
      size_t copy_n = std::min(frame_count - offset, max_buf_frames - pending_frames_);
      if (copy_n == 0) {
        pending_frames_ = 0;
        continue;
      }
      std::memcpy(pending_ + pending_frames_ * channels,
                  samples + offset * channels,
                  copy_n * channels * sizeof(int16_t));
      pending_frames_ += copy_n;
      offset += copy_n;

      while (pending_frames_ >= chunk_frames) {
        emit(pending_, chunk_frames, sample_rate, channels);
        size_t remain = pending_frames_ - chunk_frames;
        if (remain > 0) {
          std::memmove(pending_, pending_ + chunk_frames * channels, remain * channels * sizeof(int16_t));
        }
        pending_frames_ = remain;
      }
    }
  }

  void reset() {
    std::lock_guard<std::mutex> lock(gate_);
    pending_frames_ = 0;
    rate_ = 0;
    channels_ = 0;
  }

 private:
  std::mutex gate_;
  int16_t pending_[4800 * 2]{};
  size_t pending_frames_ = 0;
  int rate_ = 0;
  int channels_ = 0;
};

class IRtcProvider {
 public:
  virtual ~IRtcProvider() = default;

  virtual bool join(const std::string& app_id,
                    const std::string& room_id,
                    const std::string& token,
                    uint32_t uid,
                    ID3D11Device* d3d_device,
                    ID3D11DeviceContext* d3d_context,
                    const RtcCallbacks& callbacks,
                    std::string& error) = 0;
  virtual void leave() = 0;

  virtual bool start_video(int width, int height, int fps, int max_bitrate_kbps, const std::string& optimization, std::string& error) = 0;
  virtual void update_video_size(int /*width*/, int /*height*/) {}
  virtual void stop_video() = 0;
  virtual bool start_audio() = 0;
  virtual void stop_audio() = 0;

  virtual bool prefer_nv12_capture() const { return true; }
  virtual bool push_d3d11_texture(ID3D11Texture2D* texture, int width, int height, int64_t timestamp_us, bool is_nv12) = 0;
  virtual bool push_bgra_frame(const uint8_t* data, int stride, int width, int height, int64_t timestamp_us) = 0;
  virtual void push_pcm_audio(const int16_t* samples, size_t frame_count, int sample_rate, int channels) = 0;

  virtual bool subscribe_video(const std::string& stream_id, bool enabled) = 0;
  virtual bool subscribe_audio(const std::string& stream_id, bool enabled) = 0;
  virtual void request_key_frame(const std::string& stream_id) = 0;
  virtual void set_playback_volume(int volume) = 0;
  virtual void renew_token(const std::string& token) = 0;

  virtual bool is_joined() const = 0;
  virtual bool using_d3d11_zero_copy() const = 0;
  virtual bool needs_bgra_fallback() const = 0;
  virtual std::string encoder_path() const = 0;
  virtual std::string sdk_version() const = 0;
};

}  // namespace piik::rtc
