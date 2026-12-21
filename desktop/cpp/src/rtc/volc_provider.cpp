#include "volc_provider.hpp"
#include <windows.h>
#include <algorithm>
#include <cstring>
#include <memory>
#include <unordered_map>
#include "core/util.hpp"

#if PIIK_HAS_VOLC_HEADERS
#include "bytertc_engine.h"
#include "bytertc_room.h"
#include "rtc/bytertc_advance.h"
#include "rtc/bytertc_audio_frame.h"
#include "rtc/bytertc_video_frame.h"
#endif

namespace piik::rtc {

namespace {

bool dir_has_volc(const std::wstring& dir) {
  return util::file_exists(dir + L"\\VolcEngineRTC.dll");
}

std::wstring find_latest_installed_volc() {
  std::wstring base = util::data_directory() + L"\\native-volc";
  if (!util::dir_exists(base)) return {};
  WIN32_FIND_DATAW fd{};
  HANDLE h = FindFirstFileW((base + L"\\*").c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return {};
  std::wstring best;
  do {
    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
    if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
    std::wstring candidate = base + L"\\" + fd.cFileName;
    if (dir_has_volc(candidate) && candidate > best) best = candidate;
  } while (FindNextFileW(h, &fd));
  FindClose(h);
  return best;
}

}  // namespace

std::wstring VolcProvider::find_component_directory() {
  std::wstring exe_dir = util::exe_directory();
  const std::wstring candidates[] = {
      exe_dir + L"\\native-volc",
      exe_dir + L"\\..\\native-volc",
      exe_dir + L"\\..\\..\\release\\native-volc",
      exe_dir + L"\\..\\..\\..\\release\\native-volc",
      exe_dir + L"\\..\\..\\desktop\\PiikRTC\\bin\\Release\\net48\\native-volc",
  };
  for (const auto& c : candidates) {
    if (dir_has_volc(c)) return c;
  }
  return find_latest_installed_volc();
}

bool VolcProvider::is_available() {
#if PIIK_HAS_VOLC_HEADERS
  return !find_component_directory().empty();
#else
  return false;
#endif
}

#if PIIK_HAS_VOLC_HEADERS

namespace {

class RemoteSink final : public bytertc::IVideoSink {
 public:
  RemoteSink(std::string stream_id, RtcCallbacks* cb) : stream_id_(std::move(stream_id)), cb_(cb) {}
  bool onFrame(bytertc::IVideoFrame* frame) override {
    if (!frame || !cb_ || !cb_->on_remote_frame) return true;
    if (frame->pixelFormat() != bytertc::kVideoPixelFormatI420 || frame->numberOfPlanes() < 3) return true;
    int w = frame->width(), h = frame->height();
    if (w <= 0 || h <= 0) return true;
    int cw = (w + 1) / 2, ch = (h + 1) / 2;
    RawFrameI420 out;
    out.stream_id = stream_id_;
    out.width = w;
    out.height = h;
    out.y_stride = w;
    out.uv_stride = cw;
    out.timestamp_us = frame->timestampUs();
    out.y.resize(static_cast<size_t>(w) * h);
    out.u.resize(static_cast<size_t>(cw) * ch);
    out.v.resize(static_cast<size_t>(cw) * ch);
    for (int r = 0; r < h; ++r) {
      std::memcpy(out.y.data() + static_cast<size_t>(r) * w,
                  frame->planeData(0) + static_cast<size_t>(r) * frame->planeStride(0),
                  static_cast<size_t>(w));
    }
    for (int r = 0; r < ch; ++r) {
      std::memcpy(out.u.data() + static_cast<size_t>(r) * cw,
                  frame->planeData(1) + static_cast<size_t>(r) * frame->planeStride(1),
                  static_cast<size_t>(cw));
      std::memcpy(out.v.data() + static_cast<size_t>(r) * cw,
                  frame->planeData(2) + static_cast<size_t>(r) * frame->planeStride(2),
                  static_cast<size_t>(cw));
    }
    cb_->on_remote_frame(out);
    return true;
  }
  int getRenderElapse() override { return 0; }
  void release() override {}

 private:
  std::string stream_id_;
  RtcCallbacks* cb_;
};

struct VolcImpl final : public bytertc::IRTCEngineEventHandler, public bytertc::IRTCRoomEventHandler {
  VolcProvider* owner = nullptr;
  bytertc::IRTCEngine* engine = nullptr;
  bytertc::IRTCRoom* room = nullptr;
  bytertc::IHWDeviceContext* hw_ctx = nullptr;
  RtcCallbacks callbacks;
  double last_cpu_app = 0.0;
  std::mutex sink_gate;
  std::unordered_map<std::string, std::unique_ptr<RemoteSink>> sinks;

  void onError(int code) override {
    util::log_write("volc onError: " + std::to_string(code));
    if (callbacks.on_error) callbacks.on_error("火山 RTC 错误（" + std::to_string(code) + "）。");
  }
  void onRoomStateChangedWithReason(const char*, const char*, bytertc::RoomState state, bytertc::RoomStateChangeReason reason) override {
    if (!callbacks.on_connection) return;
    if (state == bytertc::kRoomStateJoinSuccess) callbacks.on_connection("CONNECTED");
    else if (state == bytertc::kRoomStateJoinFailed) {
      callbacks.on_connection("FAILED");
      if (callbacks.on_error) callbacks.on_error("火山房间连接失败（" + std::to_string(static_cast<int>(reason)) + "）。");
    } else {
      callbacks.on_connection("DISCONNECTED");
    }
  }
  void onTokenWillExpire() override {
    if (callbacks.on_token_will_expire) callbacks.on_token_will_expire();
  }
  void onPublishPrivilegeTokenWillExpire() override { onTokenWillExpire(); }
  void onSubscribePrivilegeTokenWillExpire() override { onTokenWillExpire(); }
  void onRoomStats(const bytertc::RtcRoomStats& stats) override {
    last_cpu_app = stats.cpu_app_usage;
  }
  void onUserPublishStreamVideo(const char* stream_id, const bytertc::StreamInfo& info, bool published) override {
    if (callbacks.on_publication && stream_id && info.user_id) {
      uint32_t uid = static_cast<uint32_t>(std::strtoul(info.user_id, nullptr, 10));
      callbacks.on_publication(uid, stream_id, true, published);
    }
  }
  void onUserPublishStreamAudio(const char* stream_id, const bytertc::StreamInfo& info, bool published) override {
    if (callbacks.on_publication && stream_id && info.user_id) {
      uint32_t uid = static_cast<uint32_t>(std::strtoul(info.user_id, nullptr, 10));
      callbacks.on_publication(uid, stream_id, false, published);
    }
  }
  void onUserLeave(const char* uid_str, bytertc::UserOfflineReason) override {
    if (callbacks.on_user_left && uid_str) {
      uint32_t uid = static_cast<uint32_t>(std::strtoul(uid_str, nullptr, 10));
      callbacks.on_user_left(uid);
    }
  }
  void onLocalStreamStats(const char*, const bytertc::StreamInfo&, const bytertc::LocalStreamStats& stats) override {
    if (!callbacks.on_local_stats) return;
    const auto& v = stats.video_stats;
    LocalVideoStats out;
    out.width = v.encoded_frame_width;
    out.height = v.encoded_frame_height;
    out.capture_fps = v.input_frame_rate;
    out.encoder_fps = v.encoder_output_frame_rate;
    out.send_fps = v.sent_frame_rate;
    out.send_bitrate = static_cast<int64_t>(v.sent_kbitrate) * 1000;
    out.rtt_ms = v.rtt;
    out.codec_type = static_cast<int>(v.codec_type);
    out.encode_time_ms = v.codec_elapse_per_frame;
    out.cpu_app_percent = last_cpu_app;
    out.d3d11_zero_copy = owner && owner->using_d3d11_zero_copy();
    out.encoder_path = owner ? owner->encoder_path() : "";
    callbacks.on_local_stats(out);
  }
  void onRemoteStreamStats(const char* stream_id, const bytertc::StreamInfo& info, const bytertc::RemoteStreamStats& stats) override {
    if (!callbacks.on_remote_stats || !stream_id) return;
    const auto& v = stats.video_stats;
    RemoteVideoStats out;
    out.stream_id = stream_id;
    out.uid = info.user_id ? static_cast<uint32_t>(std::strtoul(info.user_id, nullptr, 10)) : 0;
    out.width = v.width;
    out.height = v.height;
    out.decode_fps = v.decoder_output_frame_rate;
    out.render_fps = v.renderer_output_frame_rate;
    out.receive_bitrate = static_cast<int64_t>(v.received_kbitrate) * 1000;
    out.loss_percent = v.video_loss_rate * 100.0;
    out.rtt_ms = v.rtt;
    out.e2e_delay_ms = v.e2e_delay;
    callbacks.on_remote_stats(out);
  }
};

}  // namespace

VolcProvider::VolcProvider() = default;
VolcProvider::~VolcProvider() { leave(); }

bool VolcProvider::ensure_dll_loaded(std::string& error) {
  static bool loaded = false;
  if (loaded) return true;
  std::wstring dir = find_component_directory();
  if (dir.empty()) {
    error = "未找到火山原生组件（VolcEngineRTC.dll）。请运行 npm run desktop:native:build 或先用旧桌面端安装组件。";
    return false;
  }
  SetDllDirectoryW(dir.c_str());
  HMODULE mod = LoadLibraryExW((dir + L"\\VolcEngineRTC.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
  if (!mod) {
    error = "加载 VolcEngineRTC.dll 失败，错误码：" + std::to_string(GetLastError());
    return false;
  }
  loaded = true;
  util::log_write("Loaded VolcEngineRTC.dll from: " + util::to_utf8(dir));
  return true;
}

bool VolcProvider::join(const std::string& app_id,
                        const std::string& room_id,
                        const std::string& token,
                        uint32_t uid,
                        ID3D11Device* d3d_device,
                        ID3D11DeviceContext* d3d_context,
                        const RtcCallbacks& callbacks,
                        std::string& error) {
  std::lock_guard<std::mutex> lock(gate_);
  if (joined_.load()) return true;
  if (!ensure_dll_loaded(error)) return false;

  d3d_device_ = d3d_device;
  d3d_context_ = d3d_context;
  callbacks_ = callbacks;

  auto* impl = new VolcImpl();
  impl->owner = this;
  impl->callbacks = callbacks;

  bytertc::EngineConfig cfg{};
  cfg.app_id = app_id.c_str();
  impl->engine = bytertc::IRTCEngine::createRTCEngine(cfg, impl);
  if (!impl->engine) {
    delete impl;
    error = "创建火山 RTC 引擎失败。";
    return false;
  }

  // Provide our shared D3D11 device so the SDK hardware encoder can consume
  // WGC textures directly from VRAM (NVENC / AMF / QSV).
  if (d3d_device_ && d3d_context_) {
    impl->hw_ctx = bytertc::createHwDeviceContext(bytertc::kHWDeviceTypeD3D11);
    if (impl->hw_ctx) {
      impl->hw_ctx->setProperty(bytertc::kHWDeviceContextKeyD3D11Device, d3d_device_);
      impl->hw_ctx->setProperty(bytertc::kHWDeviceContextKeyD3D11DeviceContext, d3d_context_);
      impl->hw_ctx->setOwnContext(false);
      bytertc::setVideoSourceHWDeviceContext(impl->engine, impl->hw_ctx);
      util::log_write("Configured Volc D3D11 HW device context");
    }
  }

  impl->room = impl->engine->createRTCRoom(room_id.c_str());
  if (!impl->room) {
    bytertc::IRTCEngine::destroyRTCEngine();
    delete impl;
    error = "创建火山 RTC 房间失败。";
    return false;
  }
  impl->room->setRTCRoomEventHandler(impl);

  bytertc::RTCRoomConfig rc{};
  rc.is_auto_publish_audio = false;
  rc.is_auto_publish_video = false;
  rc.is_auto_subscribe_audio = false;
  rc.is_auto_subscribe_video = false;

  std::string uid_str = std::to_string(uid);
  bytertc::UserInfo ui{};
  ui.uid = uid_str.c_str();
  int ret = impl->room->joinRoom(token.c_str(), ui, true, rc);
  if (ret < 0) {
    impl->room->destroy();
    bytertc::IRTCEngine::destroyRTCEngine();
    delete impl;
    error = "加入火山房间失败，错误码：" + std::to_string(ret);
    return false;
  }

  impl_ = impl;
  joined_.store(true);
  d3d11_active_.store(impl->hw_ctx != nullptr);
  bgra_fallback_.store(false);
  d3d11_reject_count_.store(0);
  return true;
}

void VolcProvider::leave() {
  std::lock_guard<std::mutex> lock(gate_);
  if (!impl_) {
    joined_.store(false);
    return;
  }
  auto* impl = static_cast<VolcImpl*>(impl_);
  impl_ = nullptr;
  joined_.store(false);
  publishing_video_.store(false);
  publishing_audio_.store(false);
  impl->callbacks = {};
  if (impl->room) {
    impl->room->publishStreamVideo(false);
    impl->room->publishStreamAudio(false);
    impl->room->leaveRoom();
    impl->room->destroy();
    impl->room = nullptr;
  }
  if (impl->engine) {
    // Detach all remote sinks before destroying the engine.
    std::lock_guard<std::mutex> slock(impl->sink_gate);
    for (const auto& [stream_id, _] : impl->sinks) {
      bytertc::RemoteVideoSinkConfig cfg{};
      impl->engine->setRemoteVideoSink(stream_id.c_str(), nullptr, cfg);
    }
    impl->sinks.clear();
    // Do not call setVideoSourceHWDeviceContext(engine, nullptr) (SDK dereferences
    // non-null hw_context) and do not call hw_ctx->release() after destroyRTCEngine().
    bytertc::IRTCEngine::destroyRTCEngine();
    impl->engine = nullptr;
  }
  impl->hw_ctx = nullptr;
  delete impl;
  d3d11_active_.store(false);
  bgra_fallback_.store(false);
  encoder_path_ = "未启动";
}

bool VolcProvider::start_video(int width, int height, int fps, int max_bitrate_kbps, const std::string& optimization, std::string& error) {
  std::lock_guard<std::mutex> lock(gate_);
  auto* impl = static_cast<VolcImpl*>(impl_);
  if (!impl || !impl->engine || !impl->room) { error = "火山引擎未连接。"; return false; }

  bytertc::VideoEncoderConfig cfg{};
  cfg.width = width;
  cfg.height = height;
  cfg.frame_rate = fps;
  cfg.max_bitrate = max_bitrate_kbps;
  cfg.encoder_preference = (optimization == "detail")
                               ? bytertc::VideoEncodePreference::kVideoEncodePreferenceQuality
                               : (optimization == "balanced")
                                     ? bytertc::VideoEncodePreference::kVideoEncodePreferenceAuto
                                     : bytertc::VideoEncodePreference::kVideoEncodePreferenceFramerate;
  int r = impl->engine->setVideoEncoderConfig(cfg);
  if (r < 0) { error = "设置编码参数失败（" + std::to_string(r) + "）。"; return false; }

  r = impl->engine->setVideoSourceType(bytertc::kVideoSourceTypeExternal);
  if (r < 0) { error = "设置外部视频源失败（" + std::to_string(r) + "）。"; return false; }

  r = impl->room->publishStreamVideo(true);
  if (r < 0) { error = "发布视频流失败（" + std::to_string(r) + "）。"; return false; }

  bgra_fallback_.store(false);
  d3d11_reject_count_.store(0);
  d3d11_active_.store(impl->hw_ctx != nullptr);
  encoder_path_ = impl->hw_ctx ? "D3D11 纹理直通（尝试硬编）" : "BGRA 内存（自动硬/软编）";
  publishing_video_.store(true);
  return true;
}

void VolcProvider::stop_video() {
  std::lock_guard<std::mutex> lock(gate_);
  publishing_video_.store(false);
  auto* impl = static_cast<VolcImpl*>(impl_);
  if (impl && impl->room) impl->room->publishStreamVideo(false);
  encoder_path_ = "未启动";
}

bool VolcProvider::start_audio() {
  std::lock_guard<std::mutex> lock(gate_);
  auto* impl = static_cast<VolcImpl*>(impl_);
  if (!impl || !impl->engine || !impl->room) return false;
  impl->engine->setScreenAudioSourceType(bytertc::kAudioSourceTypeExternal);
  int r = impl->room->publishStreamAudio(true);
  publishing_audio_.store(r >= 0);
  return r >= 0;
}

void VolcProvider::stop_audio() {
  std::lock_guard<std::mutex> lock(gate_);
  publishing_audio_.store(false);
  auto* impl = static_cast<VolcImpl*>(impl_);
  if (impl && impl->room) impl->room->publishStreamAudio(false);
}

bool VolcProvider::push_d3d11_texture(ID3D11Texture2D* texture, int width, int height, int64_t timestamp_us, bool is_nv12) {
  if (!publishing_video_.load() || bgra_fallback_.load() || !texture) return false;
  auto* impl = static_cast<VolcImpl*>(impl_);
  if (!impl || !impl->engine || !impl->hw_ctx) {
    bgra_fallback_.store(true);
    d3d11_active_.store(false);
    encoder_path_ = "BGRA 内存（无 D3D11 上下文）";
    return false;
  }

  bytertc::VideoFrameData frame{};
  frame.buffer_type = bytertc::kVideoBufferTypeD3D11;
  frame.pixel_format = is_nv12 ? bytertc::kVideoPixelFormatNV12 : bytertc::kVideoPixelFormatBGRA;
  frame.content_type = bytertc::kVideoContentTypeNormalFrame;
  frame.width = width;
  frame.height = height;
  frame.timestamp_us = timestamp_us;
  frame.hw_buffer = texture;
  frame.hw_context = d3d_device_;

  int ret = impl->engine->pushExternalVideoFrame(frame);
  if (ret == -202 || ret >= 0) {
    return true;
  }
  int rejects = d3d11_reject_count_.fetch_add(1) + 1;
  if (rejects == 1) {
    util::log_write("volc D3D11 texture push rejected: " + std::to_string(ret));
  }
  if (rejects >= 3) {
    bgra_fallback_.store(true);
    d3d11_active_.store(false);
    encoder_path_ = "BGRA 内存回退（SDK 拒绝 D3D11 纹理 " + std::to_string(ret) + "）";
    util::log_write("volc falling back to BGRA raw memory after D3D11 error " + std::to_string(ret));
  }
  return false;
}

bool VolcProvider::push_bgra_frame(const uint8_t* data, int stride, int width, int height, int64_t timestamp_us) {
  if (!publishing_video_.load() || !data) return false;
  auto* impl = static_cast<VolcImpl*>(impl_);
  if (!impl || !impl->engine) return false;

  bytertc::VideoFrameData frame{};
  frame.buffer_type = bytertc::kVideoBufferTypeRawMemory;
  frame.pixel_format = bytertc::kVideoPixelFormatBGRA;
  frame.content_type = bytertc::kVideoContentTypeNormalFrame;
  frame.number_of_planes = 1;
  frame.plane_data[0] = const_cast<uint8_t*>(data);
  frame.plane_stride[0] = stride;
  frame.width = width;
  frame.height = height;
  frame.timestamp_us = timestamp_us;

  int ret = impl->engine->pushExternalVideoFrame(frame);
  return ret >= 0 || ret == -202;
}

void VolcProvider::push_pcm_audio(const int16_t* samples, size_t frame_count, int sample_rate, int channels) {
  if (!publishing_audio_.load() || !samples || frame_count == 0) return;
  auto* impl = static_cast<VolcImpl*>(impl_);
  if (!impl || !impl->engine) return;
  channels = std::clamp(channels, 1, 2);
  size_t chunk_frames = static_cast<size_t>(std::max(1, sample_rate / 100));  // 10ms slices required by SDK

  std::lock_guard<std::mutex> lock(audio_gate_);
  if (sample_rate != audio_rate_ || channels != audio_channels_) {
    audio_rate_ = sample_rate;
    audio_channels_ = channels;
    audio_pending_frames_ = 0;
  }

  size_t offset = 0;
  while (offset < frame_count) {
    size_t max_buf_frames = (sizeof(audio_pending_) / sizeof(int16_t)) / static_cast<size_t>(channels);
    size_t copy_n = std::min(frame_count - offset, max_buf_frames - audio_pending_frames_);
    if (copy_n == 0) { audio_pending_frames_ = 0; continue; }
    std::memcpy(audio_pending_ + audio_pending_frames_ * channels,
                samples + offset * channels,
                copy_n * channels * sizeof(int16_t));
    audio_pending_frames_ += copy_n;
    offset += copy_n;

    while (audio_pending_frames_ >= chunk_frames) {
      bytertc::AudioFrameBuilder b{};
      b.sample_rate = static_cast<bytertc::AudioSampleRate>(sample_rate);
      b.channel = static_cast<bytertc::AudioChannel>(channels);
      b.data = reinterpret_cast<uint8_t*>(audio_pending_);
      b.data_size = static_cast<int>(chunk_frames * channels * sizeof(int16_t));
      b.deep_copy = true;
      bytertc::IAudioFrame* frame = bytertc::buildAudioFrame(b);
      if (frame) {
        impl->engine->pushScreenAudioFrame(frame);
        frame->release();
      }
      size_t remain = audio_pending_frames_ - chunk_frames;
      if (remain > 0) {
        std::memmove(audio_pending_, audio_pending_ + chunk_frames * channels, remain * channels * sizeof(int16_t));
      }
      audio_pending_frames_ = remain;
    }
  }
}

bool VolcProvider::subscribe_video(const std::string& stream_id, bool enabled) {
  auto* impl = static_cast<VolcImpl*>(impl_);
  if (!impl || !impl->room || !impl->engine) return false;
  std::lock_guard<std::mutex> slock(impl->sink_gate);
  if (enabled) {
    auto it = impl->sinks.find(stream_id);
    if (it == impl->sinks.end()) {
      auto sink = std::make_unique<RemoteSink>(stream_id, &impl->callbacks);
      bytertc::RemoteVideoSinkConfig cfg{};
      cfg.position = bytertc::kRemoteVideoSinkPositionAfterPostProcess;
      cfg.pixel_format = bytertc::kVideoPixelFormatI420;
      impl->engine->setRemoteVideoSink(stream_id.c_str(), sink.get(), cfg);
      impl->sinks[stream_id] = std::move(sink);
    }
  } else {
    auto it = impl->sinks.find(stream_id);
    if (it != impl->sinks.end()) {
      bytertc::RemoteVideoSinkConfig cfg{};
      impl->engine->setRemoteVideoSink(stream_id.c_str(), nullptr, cfg);
      impl->sinks.erase(it);
    }
  }
  return impl->room->subscribeStreamVideo(stream_id.c_str(), enabled) >= 0;
}

bool VolcProvider::subscribe_audio(const std::string& stream_id, bool enabled) {
  auto* impl = static_cast<VolcImpl*>(impl_);
  if (!impl || !impl->room) return false;
  return impl->room->subscribeStreamAudio(stream_id.c_str(), enabled) >= 0;
}

void VolcProvider::request_key_frame(const std::string& stream_id) {
  auto* impl = static_cast<VolcImpl*>(impl_);
  if (impl && impl->engine && !stream_id.empty()) {
    impl->engine->requestRemoteVideoKeyFrame(stream_id.c_str());
  }
}

void VolcProvider::set_playback_volume(int volume) {
  auto* impl = static_cast<VolcImpl*>(impl_);
  if (impl && impl->engine) {
    impl->engine->setPlaybackVolume(std::clamp(volume, 0, 100));
  }
}

void VolcProvider::renew_token(const std::string& token) {
  auto* impl = static_cast<VolcImpl*>(impl_);
  if (impl && impl->room) impl->room->updateToken(token.c_str());
}

std::string VolcProvider::encoder_path() const {
  return encoder_path_;
}

std::string VolcProvider::sdk_version() const {
  auto* impl = static_cast<VolcImpl*>(impl_);
  if (impl && impl->engine) return bytertc::IRTCEngine::getSDKVersion();
  return "3.60.107.2100";
}

#else

VolcProvider::VolcProvider() = default;
VolcProvider::~VolcProvider() = default;
bool VolcProvider::ensure_dll_loaded(std::string& error) { error = "构建时未找到火山 SDK。"; return false; }
bool VolcProvider::join(const std::string&, const std::string&, const std::string&, uint32_t, ID3D11Device*, ID3D11DeviceContext*, const RtcCallbacks&, std::string& error) { error = "构建时未找到火山 SDK。"; return false; }
void VolcProvider::leave() {}
bool VolcProvider::start_video(int, int, int, int, const std::string&, std::string& error) { error = "构建时未找到火山 SDK。"; return false; }
void VolcProvider::stop_video() {}
bool VolcProvider::start_audio() { return false; }
void VolcProvider::stop_audio() {}
bool VolcProvider::push_d3d11_texture(ID3D11Texture2D*, int, int, int64_t, bool) { return false; }
bool VolcProvider::push_bgra_frame(const uint8_t*, int, int, int, int64_t) { return false; }
void VolcProvider::push_pcm_audio(const int16_t*, size_t, int, int) {}
bool VolcProvider::subscribe_video(const std::string&, bool) { return false; }
bool VolcProvider::subscribe_audio(const std::string&, bool) { return false; }
void VolcProvider::request_key_frame(const std::string&) {}
void VolcProvider::set_playback_volume(int) {}
void VolcProvider::renew_token(const std::string&) {}
std::string VolcProvider::encoder_path() const { return "未集成"; }
std::string VolcProvider::sdk_version() const { return "unavailable"; }

#endif

}  // namespace piik::rtc
