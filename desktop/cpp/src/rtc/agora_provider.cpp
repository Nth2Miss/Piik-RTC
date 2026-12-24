#include "agora_provider.hpp"
#include <windows.h>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include "core/util.hpp"
#include "rtc/native_runtime.hpp"

#if PIIK_HAS_AGORA_HEADERS
#include "AgoraBase.h"
#include "AgoraMediaBase.h"
#include "IAgoraMediaEngine.h"
#include "IAgoraRtcEngine.h"
#endif

namespace piik::rtc {

#if PIIK_HAS_AGORA_HEADERS

namespace {

uint32_t parse_uid_str(const std::string& s) {
  if (s.empty()) return 0;
  return static_cast<uint32_t>(std::strtoul(s.c_str(), nullptr, 10));
}

struct AgoraImpl final : public agora::rtc::IRtcEngineEventHandler, public agora::media::IVideoFrameObserver {
  AgoraProvider* owner = nullptr;
  agora::rtc::IRtcEngine* engine = nullptr;
  agora::media::IMediaEngine* media = nullptr;
  RtcCallbacks callbacks;
  std::atomic<bool> leaving{false};
  std::string* encoder_path_ptr = nullptr;
  std::mutex state_gate;
  uint32_t active_video_uid = 0;
  double last_cpu_app = 0.0;
  int last_rtt_ms = 0;
  std::string sdk_ver;

  void onError(int err, const char* msg) override {
    std::string detail = msg ? msg : "";
    util::log_write("agora onError: " + std::to_string(err) + " " + detail);
    if (err == agora::ERR_TOKEN_EXPIRED || err == agora::ERR_INVALID_TOKEN) {
      if (callbacks.on_error) callbacks.on_error(t("rtc.agora.tokenExpired", {{"code", std::to_string(err)}}));
    }
  }

  void onJoinChannelSuccess(const char*, agora::rtc::uid_t, int) override {
    if (callbacks.on_connection) callbacks.on_connection("CONNECTED");
  }

  void onRejoinChannelSuccess(const char*, agora::rtc::uid_t, int) override {
    if (callbacks.on_connection) callbacks.on_connection("CONNECTED");
  }

  void onConnectionStateChanged(agora::rtc::CONNECTION_STATE_TYPE state, agora::rtc::CONNECTION_CHANGED_REASON_TYPE) override {
    if (!callbacks.on_connection) return;
    if (state == agora::rtc::CONNECTION_STATE_CONNECTED) callbacks.on_connection("CONNECTED");
    else if (state == agora::rtc::CONNECTION_STATE_RECONNECTING || state == agora::rtc::CONNECTION_STATE_CONNECTING) callbacks.on_connection("RECONNECTING");
    else if (state == agora::rtc::CONNECTION_STATE_FAILED) callbacks.on_connection("FAILED");
    else if (state == agora::rtc::CONNECTION_STATE_DISCONNECTED) callbacks.on_connection("DISCONNECTED");
  }

  void onTokenPrivilegeWillExpire(const char*) override {
    if (callbacks.on_token_will_expire) callbacks.on_token_will_expire();
  }

  void onRequestToken() override {
    if (callbacks.on_token_will_expire) callbacks.on_token_will_expire();
  }

  void onUserOffline(agora::rtc::uid_t uid, agora::rtc::USER_OFFLINE_REASON_TYPE) override {
    if (callbacks.on_user_left) callbacks.on_user_left(static_cast<uint32_t>(uid));
  }

  void onRemoteVideoStateChanged(agora::rtc::uid_t uid, agora::rtc::REMOTE_VIDEO_STATE state,
                                 agora::rtc::REMOTE_VIDEO_STATE_REASON reason, int) override {
    if (leaving.load(std::memory_order_acquire) || !callbacks.on_publication) return;
    if (reason == agora::rtc::REMOTE_VIDEO_STATE_REASON_LOCAL_MUTED) return;
    std::string sid = std::to_string(uid);
    if (state == agora::rtc::REMOTE_VIDEO_STATE_STARTING || state == agora::rtc::REMOTE_VIDEO_STATE_DECODING) {
      callbacks.on_publication(static_cast<uint32_t>(uid), sid, true, true);
    } else if (state == agora::rtc::REMOTE_VIDEO_STATE_STOPPED || state == agora::rtc::REMOTE_VIDEO_STATE_FAILED ||
               reason == agora::rtc::REMOTE_VIDEO_STATE_REASON_REMOTE_MUTED ||
               reason == agora::rtc::REMOTE_VIDEO_STATE_REASON_REMOTE_OFFLINE) {
      callbacks.on_publication(static_cast<uint32_t>(uid), sid, true, false);
    }
  }

  void onUserMuteVideo(agora::rtc::uid_t uid, bool muted) override {
    if (leaving.load(std::memory_order_acquire)) return;
    if (callbacks.on_publication) {
      callbacks.on_publication(static_cast<uint32_t>(uid), std::to_string(uid), true, !muted);
    }
  }

  void onRemoteAudioStateChanged(agora::rtc::uid_t uid, agora::rtc::REMOTE_AUDIO_STATE state,
                                 agora::rtc::REMOTE_AUDIO_STATE_REASON reason, int) override {
    if (leaving.load(std::memory_order_acquire) || !callbacks.on_publication) return;
    if (reason == agora::rtc::REMOTE_AUDIO_REASON_LOCAL_MUTED) return;
    std::string sid = std::to_string(uid);
    if (state == agora::rtc::REMOTE_AUDIO_STATE_STARTING || state == agora::rtc::REMOTE_AUDIO_STATE_DECODING) {
      callbacks.on_publication(static_cast<uint32_t>(uid), sid, false, true);
    } else if (state == agora::rtc::REMOTE_AUDIO_STATE_STOPPED || state == agora::rtc::REMOTE_AUDIO_STATE_FAILED ||
               reason == agora::rtc::REMOTE_AUDIO_REASON_REMOTE_MUTED ||
               reason == agora::rtc::REMOTE_AUDIO_REASON_REMOTE_OFFLINE) {
      callbacks.on_publication(static_cast<uint32_t>(uid), sid, false, false);
    }
  }

  void onUserMuteAudio(agora::rtc::uid_t uid, bool muted) override {
    if (leaving.load(std::memory_order_acquire)) return;
    if (callbacks.on_publication) {
      callbacks.on_publication(static_cast<uint32_t>(uid), std::to_string(uid), false, !muted);
    }
  }

  void onRtcStats(const agora::rtc::RtcStats& stats) override {
    last_cpu_app = stats.cpuAppUsage;
    last_rtt_ms = stats.lastmileDelay;
  }

  void onLocalVideoStats(agora::rtc::VIDEO_SOURCE_TYPE, const agora::rtc::LocalVideoStats& stats) override {
    std::string enc_desc = stats.hwEncoderAccelerating
                               ? t("rtc.agora.bgHw")
                               : t("rtc.agora.bgSw");
    {
      std::lock_guard<std::mutex> lk(state_gate);
      if (encoder_path_ptr) *encoder_path_ptr = enc_desc;
    }
    if (!callbacks.on_local_stats) return;
    LocalVideoStats out;
    out.width = stats.encodedFrameWidth;
    out.height = stats.encodedFrameHeight;
    out.capture_fps = stats.captureFrameRate;
    out.encoder_fps = stats.encoderOutputFrameRate;
    out.send_fps = stats.sentFrameRate;
    out.send_bitrate = static_cast<int64_t>(stats.sentBitrate) * 1000LL;
    out.rtt_ms = last_rtt_ms;
    out.codec_type = (stats.codecType == agora::rtc::VIDEO_CODEC_H265) ? 2 : 1;
    out.cpu_app_percent = last_cpu_app;
    out.d3d11_zero_copy = false;
    out.encoder_path = enc_desc;
    callbacks.on_local_stats(out);
  }

  void onRemoteVideoStats(const agora::rtc::RemoteVideoStats& stats) override {
    if (!callbacks.on_remote_stats) return;
    RemoteVideoStats out;
    out.uid = static_cast<uint32_t>(stats.uid);
    out.stream_id = std::to_string(stats.uid);
    out.width = stats.width;
    out.height = stats.height;
    out.decode_fps = stats.decoderOutputFrameRate;
    out.render_fps = stats.rendererOutputFrameRate;
    out.receive_bitrate = static_cast<int64_t>(stats.receivedBitrate) * 1000LL;
    out.loss_percent = static_cast<double>(stats.packetLossRate);
    out.rtt_ms = last_rtt_ms;
    out.e2e_delay_ms = stats.e2eDelay;
    callbacks.on_remote_stats(out);
  }

  // IVideoFrameObserver
  bool onCaptureVideoFrame(agora::rtc::VIDEO_SOURCE_TYPE, VideoFrame&) override { return false; }
  bool onPreEncodeVideoFrame(agora::rtc::VIDEO_SOURCE_TYPE, VideoFrame&) override { return false; }
  bool onMediaPlayerVideoFrame(VideoFrame&, int) override { return false; }
  bool onTranscodedVideoFrame(VideoFrame&) override { return false; }

  agora::media::base::VIDEO_PIXEL_FORMAT getVideoFormatPreference() override {
    return agora::media::base::VIDEO_PIXEL_I420;
  }
  uint32_t getObservedFramePosition() override {
    return agora::media::base::POSITION_PRE_RENDERER;
  }

  bool onRenderVideoFrame(const char*, agora::rtc::uid_t remoteUid, VideoFrame& vf) override {
    if (leaving.load(std::memory_order_acquire) || !callbacks.on_remote_frame) return true;
    uint32_t target = 0;
    {
      std::lock_guard<std::mutex> lk(state_gate);
      target = active_video_uid;
    }
    if (target == 0 || static_cast<uint32_t>(remoteUid) != target) return true;
    if (vf.type != agora::media::base::VIDEO_PIXEL_I420 || !vf.yBuffer || !vf.uBuffer || !vf.vBuffer) return true;
    if (vf.width <= 0 || vf.height <= 0) return true;

    int w = vf.width, h = vf.height;
    int cw = (w + 1) / 2, ch = (h + 1) / 2;
    RawFrameI420 out;
    out.stream_id = std::to_string(remoteUid);
    out.width = w;
    out.height = h;
    out.y_stride = w;
    out.uv_stride = cw;
    out.timestamp_us = vf.renderTimeMs * 1000LL;
    out.y.resize(static_cast<size_t>(w) * h);
    out.u.resize(static_cast<size_t>(cw) * ch);
    out.v.resize(static_cast<size_t>(cw) * ch);
    for (int r = 0; r < h; ++r) {
      std::memcpy(out.y.data() + static_cast<size_t>(r) * w,
                  vf.yBuffer + static_cast<size_t>(r) * vf.yStride, static_cast<size_t>(w));
    }
    for (int r = 0; r < ch; ++r) {
      std::memcpy(out.u.data() + static_cast<size_t>(r) * cw,
                  vf.uBuffer + static_cast<size_t>(r) * vf.uStride, static_cast<size_t>(cw));
      std::memcpy(out.v.data() + static_cast<size_t>(r) * cw,
                  vf.vBuffer + static_cast<size_t>(r) * vf.vStride, static_cast<size_t>(cw));
    }
    callbacks.on_remote_frame(out);
    return true;
  }
};

}  // namespace

namespace {
std::mutex g_agora_dll_gate;
HMODULE g_agora_mod = nullptr;
std::wstring g_agora_loaded_dir;
}  // namespace

AgoraProvider::AgoraProvider() = default;
AgoraProvider::~AgoraProvider() { leave(); }

bool AgoraProvider::ensure_dll_loaded(std::string& error) {
  std::lock_guard<std::mutex> lock(g_agora_dll_gate);
  if (NativeRuntime::resolve_directory("agora").empty()) {
    error = t("rtc.agora.missingDll");
    return false;
  }
  if (g_agora_mod) {
    SetDllDirectoryW(g_agora_loaded_dir.c_str());
    return true;
  }
  std::wstring dir = NativeRuntime::prepare_load_directory("agora");
  if (dir.empty()) {
    error = t("rtc.agora.missingDll");
    return false;
  }
  SetDllDirectoryW(dir.c_str());
  HMODULE mod = LoadLibraryExW((dir + L"\\agora_rtc_sdk.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
  if (!mod) {
    error = t("rtc.agora.loadFailed", {{"code", std::to_string(GetLastError())}});
    return false;
  }
  g_agora_mod = mod;
  g_agora_loaded_dir = dir;
  util::log_write("Loaded agora_rtc_sdk.dll from: " + util::to_utf8(dir));
  return true;
}

bool AgoraProvider::join(const std::string& app_id,
                         const std::string& room_id,
                         const std::string& token,
                         uint32_t uid,
                         ID3D11Device*,
                         ID3D11DeviceContext*,
                         const RtcCallbacks& callbacks,
                         std::string& error) {
  std::lock_guard<std::mutex> lock(gate_);
  if (joined_.load()) return true;
  if (!ensure_dll_loaded(error)) return false;

  auto* impl = new AgoraImpl();
  impl->owner = this;
  impl->callbacks = callbacks;
  impl->encoder_path_ptr = &encoder_path_;

  impl->engine = createAgoraRtcEngine();
  if (!impl->engine) {
    delete impl;
    error = t("rtc.agora.createEngineFailed");
    return false;
  }

  agora::rtc::RtcEngineContext ctx{};
  ctx.appId = app_id.c_str();
  ctx.eventHandler = impl;
  ctx.channelProfile = agora::CHANNEL_PROFILE_LIVE_BROADCASTING;
  int r = impl->engine->initialize(ctx);
  if (r != 0) {
    impl->engine->release();
    delete impl;
    error = t("rtc.agora.initEngineFailed", {{"code", std::to_string(r)}});
    return false;
  }

  int build = 0;
  const char* ver = impl->engine->getVersion(&build);
  impl->sdk_ver = ver ? ver : "4.6.2";

  impl->engine->enableVideo();
  impl->engine->enableAudio();
  impl->engine->queryInterface(agora::rtc::AGORA_IID_MEDIA_ENGINE, reinterpret_cast<void**>(&impl->media));
  if (impl->media) {
    impl->media->setExternalVideoSource(true, false, agora::media::VIDEO_FRAME);
    impl->media->setExternalAudioSource(true, 48000, 2, false, true);
    impl->media->registerVideoFrameObserver(impl);
  }

  agora::rtc::ChannelMediaOptions opt;
  opt.channelProfile = agora::CHANNEL_PROFILE_LIVE_BROADCASTING;
  opt.clientRoleType = agora::rtc::CLIENT_ROLE_BROADCASTER;
  opt.publishCameraTrack = false;
  opt.publishMicrophoneTrack = false;
  opt.publishCustomVideoTrack = false;
  opt.publishCustomAudioTrack = false;
  opt.autoSubscribeAudio = false;
  opt.autoSubscribeVideo = false;
  opt.enableAudioRecordingOrPlayout = true;

  r = impl->engine->joinChannel(token.c_str(), room_id.c_str(), static_cast<agora::rtc::uid_t>(uid), opt);
  if (r != 0) {
    if (impl->media) impl->media->registerVideoFrameObserver(nullptr);
    impl->engine->release();
    delete impl;
    error = t("rtc.agora.joinFailed", {{"code", std::to_string(r)}});
    return false;
  }

  impl_ = impl;
  joined_.store(true);
  return true;
}

void AgoraProvider::leave() {
  std::lock_guard<std::mutex> lock(gate_);
  if (!impl_) {
    joined_.store(false);
    return;
  }
  auto* impl = static_cast<AgoraImpl*>(impl_);
  impl_ = nullptr;
  joined_.store(false);
  publishing_video_.store(false);
  publishing_audio_.store(false);
  impl->leaving.store(true, std::memory_order_release);
  {
    std::lock_guard<std::mutex> lk(impl->state_gate);
    impl->active_video_uid = 0;
    impl->encoder_path_ptr = nullptr;
  }
  if (impl->media) {
    impl->media->registerVideoFrameObserver(nullptr);
    impl->media = nullptr;
  }
  if (impl->engine) {
    impl->engine->leaveChannel();
    impl->engine->release();
    impl->engine = nullptr;
  }
  impl->callbacks = {};
  delete impl;
  pcm_chunker_.reset();
  encoder_path_.clear();
}

bool AgoraProvider::start_video(int width, int height, int fps, int max_bitrate_kbps, const std::string& optimization, std::string& error) {
  std::lock_guard<std::mutex> lock(gate_);
  auto* impl = static_cast<AgoraImpl*>(impl_);
  if (!impl || !impl->engine) { error = t("rtc.agora.notConnected"); return false; }

  agora::rtc::VideoEncoderConfiguration cfg;
  cfg.codecType = agora::rtc::VIDEO_CODEC_H264;
  cfg.dimensions = agora::rtc::VideoDimensions(width, height);
  cfg.frameRate = fps;
  cfg.bitrate = max_bitrate_kbps;
  cfg.orientationMode = agora::rtc::ORIENTATION_MODE_ADAPTIVE;
  cfg.degradationPreference = (optimization == "detail")
                                  ? agora::rtc::MAINTAIN_QUALITY
                                  : (optimization == "motion")
                                        ? agora::rtc::MAINTAIN_FRAMERATE
                                        : agora::rtc::MAINTAIN_BALANCED;
  cfg.advanceOptions.encodingPreference = agora::rtc::PREFER_HARDWARE;

  int r = impl->engine->setVideoEncoderConfiguration(cfg);
  if (r != 0) { error = t("rtc.agora.setConfigFailed", {{"code", std::to_string(r)}}); return false; }

  agora::rtc::ChannelMediaOptions opt;
  opt.publishCustomVideoTrack = true;
  r = impl->engine->updateChannelMediaOptions(opt);
  if (r != 0) { error = t("rtc.agora.publishFailed", {{"code", std::to_string(r)}}); return false; }

  video_fps_ = fps;
  video_max_bitrate_kbps_ = max_bitrate_kbps;
  video_optimization_ = optimization;
  {
    std::lock_guard<std::mutex> lk(impl->state_gate);
    encoder_path_ = t("rtc.agora.bgHwReq");
  }
  publishing_video_.store(true);
  return true;
}

void AgoraProvider::update_video_size(int width, int height) {
  std::lock_guard<std::mutex> lock(gate_);
  if (!publishing_video_.load() || width <= 0 || height <= 0) return;
  auto* impl = static_cast<AgoraImpl*>(impl_);
  if (!impl || !impl->engine) return;
  agora::rtc::VideoEncoderConfiguration cfg;
  cfg.codecType = agora::rtc::VIDEO_CODEC_H264;
  cfg.dimensions = agora::rtc::VideoDimensions(width, height);
  cfg.frameRate = video_fps_;
  cfg.bitrate = video_max_bitrate_kbps_;
  cfg.orientationMode = agora::rtc::ORIENTATION_MODE_ADAPTIVE;
  cfg.degradationPreference = (video_optimization_ == "detail")
                                  ? agora::rtc::MAINTAIN_QUALITY
                                  : (video_optimization_ == "motion")
                                        ? agora::rtc::MAINTAIN_FRAMERATE
                                        : agora::rtc::MAINTAIN_BALANCED;
  cfg.advanceOptions.encodingPreference = agora::rtc::PREFER_HARDWARE;
  impl->engine->setVideoEncoderConfiguration(cfg);
}

void AgoraProvider::stop_video() {
  std::lock_guard<std::mutex> lock(gate_);
  publishing_video_.store(false);
  auto* impl = static_cast<AgoraImpl*>(impl_);
  if (impl && impl->engine) {
    agora::rtc::ChannelMediaOptions opt;
    opt.publishCustomVideoTrack = false;
    impl->engine->updateChannelMediaOptions(opt);
  }
  encoder_path_.clear();
}

bool AgoraProvider::start_audio() {
  std::lock_guard<std::mutex> lock(gate_);
  auto* impl = static_cast<AgoraImpl*>(impl_);
  if (!impl || !impl->engine) return false;
  agora::rtc::ChannelMediaOptions opt;
  opt.publishCustomAudioTrack = true;
  int r = impl->engine->updateChannelMediaOptions(opt);
  publishing_audio_.store(r == 0);
  return r == 0;
}

void AgoraProvider::stop_audio() {
  std::lock_guard<std::mutex> lock(gate_);
  publishing_audio_.store(false);
  auto* impl = static_cast<AgoraImpl*>(impl_);
  if (impl && impl->engine) {
    agora::rtc::ChannelMediaOptions opt;
    opt.publishCustomAudioTrack = false;
    impl->engine->updateChannelMediaOptions(opt);
  }
  pcm_chunker_.reset();
}

bool AgoraProvider::push_d3d11_texture(ID3D11Texture2D*, int, int, int64_t, bool) {
  return false;
}

bool AgoraProvider::push_bgra_frame(const uint8_t* data, int stride, int width, int height, int64_t timestamp_us) {
  if (!publishing_video_.load() || !data || width <= 0 || height <= 0) return false;
  auto* impl = static_cast<AgoraImpl*>(impl_);
  if (!impl || !impl->media) return false;

  agora::media::base::ExternalVideoFrame frame;
  frame.type = agora::media::base::ExternalVideoFrame::VIDEO_BUFFER_RAW_DATA;
  frame.format = agora::media::base::VIDEO_PIXEL_BGRA;
  frame.buffer = const_cast<uint8_t*>(data);
  frame.stride = stride / 4;  // Agora ExternalVideoFrame::stride is measured in pixels
  frame.height = height;
  frame.timestamp = timestamp_us / 1000LL;
  return impl->media->pushVideoFrame(&frame) == 0;
}

void AgoraProvider::push_pcm_audio(const int16_t* samples, size_t frame_count, int sample_rate, int channels) {
  if (!publishing_audio_.load() || !samples || frame_count == 0) return;
  auto* impl = static_cast<AgoraImpl*>(impl_);
  if (!impl || !impl->media) return;
  pcm_chunker_.push(samples, frame_count, sample_rate, channels,
                    [impl](const int16_t* chunk, size_t chunk_frames, int rate, int ch) {
                      agora::media::IAudioFrameObserverBase::AudioFrame af{};
                      af.type = agora::media::IAudioFrameObserverBase::FRAME_TYPE_PCM16;
                      af.samplesPerChannel = static_cast<int>(chunk_frames);
                      af.bytesPerSample = agora::rtc::TWO_BYTES_PER_SAMPLE;
                      af.channels = ch;
                      af.samplesPerSec = rate;
                      af.buffer = const_cast<int16_t*>(chunk);
                      af.renderTimeMs = 0;
                      impl->media->pushAudioFrame(&af);
                    });
}

bool AgoraProvider::subscribe_video(const std::string& stream_id, bool enabled) {
  std::lock_guard<std::mutex> lock(gate_);
  auto* impl = static_cast<AgoraImpl*>(impl_);
  if (!impl || !impl->engine) return false;
  uint32_t uid = parse_uid_str(stream_id);
  if (uid == 0) return false;
  {
    std::lock_guard<std::mutex> lk(impl->state_gate);
    if (enabled) impl->active_video_uid = uid;
    else if (impl->active_video_uid == uid) impl->active_video_uid = 0;
  }
  return impl->engine->muteRemoteVideoStream(static_cast<agora::rtc::uid_t>(uid), !enabled) == 0;
}

bool AgoraProvider::subscribe_audio(const std::string& stream_id, bool enabled) {
  std::lock_guard<std::mutex> lock(gate_);
  auto* impl = static_cast<AgoraImpl*>(impl_);
  if (!impl || !impl->engine) return false;
  uint32_t uid = parse_uid_str(stream_id);
  if (uid == 0) return false;
  return impl->engine->muteRemoteAudioStream(static_cast<agora::rtc::uid_t>(uid), !enabled) == 0;
}

void AgoraProvider::request_key_frame(const std::string&) {}

void AgoraProvider::set_playback_volume(int volume) {
  std::lock_guard<std::mutex> lock(gate_);
  auto* impl = static_cast<AgoraImpl*>(impl_);
  if (impl && impl->engine) {
    impl->engine->adjustPlaybackSignalVolume(std::clamp(volume, 0, 100));
  }
}

void AgoraProvider::renew_token(const std::string& token) {
  std::lock_guard<std::mutex> lock(gate_);
  auto* impl = static_cast<AgoraImpl*>(impl_);
  if (impl && impl->engine) impl->engine->renewToken(token.c_str());
}

std::string AgoraProvider::encoder_path() const {
  auto* impl = static_cast<AgoraImpl*>(impl_);
  std::string path;
  if (!impl) {
    path = encoder_path_;
  } else {
    std::lock_guard<std::mutex> lk(impl->state_gate);
    path = encoder_path_;
  }
  return path.empty() ? t("rtc.encoderNotStarted") : path;
}

std::string AgoraProvider::sdk_version() const {
  auto* impl = static_cast<AgoraImpl*>(impl_);
  if (impl && !impl->sdk_ver.empty()) return impl->sdk_ver;
  return "4.6.2.70";
}

#else

AgoraProvider::AgoraProvider() = default;
AgoraProvider::~AgoraProvider() = default;
bool AgoraProvider::ensure_dll_loaded(std::string& error) { error = t("rtc.agora.noSdk"); return false; }
bool AgoraProvider::join(const std::string&, const std::string&, const std::string&, uint32_t, ID3D11Device*, ID3D11DeviceContext*, const RtcCallbacks&, std::string& error) { error = t("rtc.agora.noSdk"); return false; }
void AgoraProvider::leave() {}
bool AgoraProvider::start_video(int, int, int, int, const std::string&, std::string& error) { error = t("rtc.agora.noSdk"); return false; }
void AgoraProvider::update_video_size(int, int) {}
void AgoraProvider::stop_video() {}
bool AgoraProvider::start_audio() { return false; }
void AgoraProvider::stop_audio() {}
bool AgoraProvider::push_d3d11_texture(ID3D11Texture2D*, int, int, int64_t, bool) { return false; }
bool AgoraProvider::push_bgra_frame(const uint8_t*, int, int, int, int64_t) { return false; }
void AgoraProvider::push_pcm_audio(const int16_t*, size_t, int, int) {}
bool AgoraProvider::subscribe_video(const std::string&, bool) { return false; }
bool AgoraProvider::subscribe_audio(const std::string&, bool) { return false; }
void AgoraProvider::request_key_frame(const std::string&) {}
void AgoraProvider::set_playback_volume(int) {}
void AgoraProvider::renew_token(const std::string&) {}
std::string AgoraProvider::encoder_path() const { return t("rtc.encoderNotIntegrated"); }
std::string AgoraProvider::sdk_version() const { return "unavailable"; }

#endif

}  // namespace piik::rtc
