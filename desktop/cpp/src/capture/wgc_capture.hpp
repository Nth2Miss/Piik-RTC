#pragma once
#include <d3d11.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>
#include "core/models.hpp"

namespace piik::capture {

class WgcCapture {
 public:
  using TextureCallback = std::function<void(ID3D11Texture2D* tex, int width, int height, int64_t timestamp_us, bool is_nv12)>;
  using BgraCallback = std::function<void(const uint8_t* data, int stride, int width, int height, int64_t timestamp_us)>;
  using EndedCallback = std::function<void(const std::string& reason)>;
  using SizeCallback = std::function<void(int width, int height)>;

  WgcCapture(ID3D11Device* device, ID3D11DeviceContext* context);
  ~WgcCapture();

  static bool is_supported();

  bool start(const CaptureSelection& selection,
             int target_w,
             int target_h,
             int fps,
             bool prefer_nv12,
             TextureCallback on_texture,
             BgraCallback on_bgra,
             EndedCallback on_ended,
             std::string& error);
  void stop();

  // Allows the RTC engine to ask for CPU BGRA readback only if D3D11 zero-copy fails.
  void set_readback_enabled(bool enabled) { readback_enabled_.store(enabled); }
  bool is_readback_enabled() const { return readback_enabled_.load(); }
  void set_on_size_changed(SizeCallback cb) {
    std::lock_guard<std::mutex> lock(d3d_gate_);
    on_size_changed_ = std::move(cb);
  }

  int width() const { return out_w_; }
  int height() const { return out_h_; }
  bool is_running() const { return running_.load(); }

 private:
  bool ensure_video_processor(int in_w, int in_h, bool output_nv12);
  bool process_texture(ID3D11Texture2D* src, int in_w, int in_h, int64_t ts_us);
  void emit_bgra_readback(ID3D11Texture2D* src, int w, int h, int64_t ts_us);
  void idle_loop();
  void prepare_minimized_window(HWND hwnd);
  void restore_minimized_window();

  ID3D11Device* device_ = nullptr;
  ID3D11DeviceContext* context_ = nullptr;
  std::mutex d3d_gate_;

  Microsoft::WRL::ComPtr<ID3D11VideoDevice> video_device_;
  Microsoft::WRL::ComPtr<ID3D11VideoContext> video_context_;
  Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> vp_enum_;
  Microsoft::WRL::ComPtr<ID3D11VideoProcessor> vp_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> vp_input_copy_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> out_tex_;
  Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView> out_view_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> staging_tex_;
  int vp_in_w_ = 0;
  int vp_in_h_ = 0;
  bool vp_nv12_ = false;
  bool prefer_nv12_ = false;
  bool out_is_nv12_ = false;
  int out_w_ = 0;
  int out_h_ = 0;
  int target_w_ = 0;
  int target_h_ = 0;
  int fps_ = 30;
  std::vector<uint8_t> readback_buf_;

  void* interop_state_ = nullptr;  // holds WinRT objects to keep header clean
  HWND target_hwnd_ = nullptr;
  HWND restored_minimized_ = nullptr;
  std::atomic<bool> running_{false};
  std::atomic<bool> readback_enabled_{false};
  std::atomic<int64_t> last_frame_us_{0};
  std::atomic<int64_t> last_pace_us_{0};
  std::atomic<bool> has_last_tex_{false};
  std::thread idle_thread_;

  TextureCallback on_texture_;
  BgraCallback on_bgra_;
  EndedCallback on_ended_;
  SizeCallback on_size_changed_;
};

}  // namespace piik::capture
