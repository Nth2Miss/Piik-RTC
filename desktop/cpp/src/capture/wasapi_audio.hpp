#pragma once
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>

namespace piik::capture {

enum class AudioMode { System, Include, Exclude };

class WasapiAudioCapture {
 public:
  // Emits interleaved S16LE PCM frames
  using PcmCallback = std::function<void(const int16_t* samples, size_t frame_count, int sample_rate, int channels)>;
  using ErrorCallback = std::function<void(const std::string& message)>;

  WasapiAudioCapture() = default;
  ~WasapiAudioCapture();

  static bool process_loopback_supported();

  bool start(AudioMode mode, DWORD pid, PcmCallback on_pcm, ErrorCallback on_error, std::string& error);
  void stop();
  bool is_running() const { return running_.load(); }

 private:
  void run(AudioMode mode, DWORD pid);

  std::atomic<bool> running_{false};
  HANDLE stop_event_ = nullptr;
  std::thread thread_;
  PcmCallback on_pcm_;
  ErrorCallback on_error_;
};

}  // namespace piik::capture
