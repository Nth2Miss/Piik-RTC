#pragma once
#include <atomic>
#include <mutex>
#include <string>
#include "rtc/rtc_provider.hpp"

namespace piik::rtc {

class VolcProvider final : public IRtcProvider {
 public:
  VolcProvider();
  ~VolcProvider() override;

  static std::wstring find_component_directory();
  static bool is_available();

  bool join(const std::string& app_id,
            const std::string& room_id,
            const std::string& token,
            uint32_t uid,
            ID3D11Device* d3d_device,
            ID3D11DeviceContext* d3d_context,
            const RtcCallbacks& callbacks,
            std::string& error) override;
  void leave() override;

  bool start_video(int width, int height, int fps, int max_bitrate_kbps, const std::string& optimization, std::string& error) override;
  void update_video_size(int width, int height) override;
  void stop_video() override;
  bool start_audio() override;
  void stop_audio() override;

  bool push_d3d11_texture(ID3D11Texture2D* texture, int width, int height, int64_t timestamp_us, bool is_nv12) override;
  bool push_bgra_frame(const uint8_t* data, int stride, int width, int height, int64_t timestamp_us) override;
  void push_pcm_audio(const int16_t* samples, size_t frame_count, int sample_rate, int channels) override;

  bool subscribe_video(const std::string& stream_id, bool enabled) override;
  bool subscribe_audio(const std::string& stream_id, bool enabled) override;
  void request_key_frame(const std::string& stream_id) override;
  void set_playback_volume(int volume) override;
  void renew_token(const std::string& token) override;

  bool is_joined() const override { return joined_.load(); }
  bool using_d3d11_zero_copy() const override { return d3d11_active_.load(); }
  bool needs_bgra_fallback() const override { return bgra_fallback_.load(); }
  std::string encoder_path() const override;
  std::string sdk_version() const override;

 private:
  bool ensure_dll_loaded(std::string& error);

  std::mutex gate_;
  std::atomic<bool> joined_{false};
  std::atomic<bool> publishing_video_{false};
  std::atomic<bool> publishing_audio_{false};
  std::atomic<bool> d3d11_active_{false};
  std::atomic<bool> bgra_fallback_{false};
  std::atomic<int> d3d11_reject_count_{0};
  std::string encoder_path_;
  int video_fps_ = 30;
  int video_max_bitrate_kbps_ = 5000;
  std::string video_optimization_;
  RtcCallbacks callbacks_;
  void* impl_ = nullptr;
  ID3D11Device* d3d_device_ = nullptr;
  ID3D11DeviceContext* d3d_context_ = nullptr;
  PcmChunker pcm_chunker_;
};

}  // namespace piik::rtc
