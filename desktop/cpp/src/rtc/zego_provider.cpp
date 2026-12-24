#include "zego_provider.hpp"
#include <windows.h>
#include <mmsystem.h>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_set>
#include "core/util.hpp"
#include "rtc/native_runtime.hpp"

#if PIIK_HAS_ZEGO_HEADERS
#include "ZegoExpressSDK.h"
#endif

namespace piik::rtc {

#if PIIK_HAS_ZEGO_HEADERS

namespace {

using namespace ZEGO::EXPRESS;

struct ZegoImpl final : public IZegoEventHandler, public IZegoCustomVideoRenderHandler {
  IZegoExpressEngine* engine = nullptr;
  RtcCallbacks callbacks;
  std::atomic<bool> leaving{false};
  std::string room_id;
  uint32_t my_uid = 0;
  std::string publish_stream_id;
  std::string* encoder_path_ptr = nullptr;
  std::atomic<int>* playback_vol_ptr = nullptr;

  std::mutex state_gate;
  int pub_width = 0;
  int pub_height = 0;
  std::string active_play_stream;
  std::unordered_set<std::string> subscribed_video_streams;
  std::unordered_set<std::string> subscribed_audio_streams;
  int last_play_w = 0;
  int last_play_h = 0;

  std::atomic<bool> audio_render_stop{false};
  std::thread audio_render_thread;

  void start_audio_render_loop() {
    if (audio_render_thread.joinable()) return;
    audio_render_stop.store(false);
    audio_render_thread = std::thread([this] {
      WAVEFORMATEX wf{};
      wf.wFormatTag = WAVE_FORMAT_PCM;
      wf.nChannels = 2;
      wf.nSamplesPerSec = 48000;
      wf.wBitsPerSample = 16;
      wf.nBlockAlign = wf.nChannels * (wf.wBitsPerSample / 8);
      wf.nAvgBytesPerSec = wf.nSamplesPerSec * wf.nBlockAlign;

      HWAVEOUT hwo = nullptr;
      if (waveOutOpen(&hwo, WAVE_MAPPER, &wf, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR || !hwo) {
        util::log_write("zego waveOutOpen failed");
        return;
      }

      constexpr int kBufCount = 4;
      constexpr size_t kChunkFrames = 480 * 2;  // 20ms at 48kHz
      constexpr size_t kChunkBytes = kChunkFrames * 2 * sizeof(int16_t);
      struct Slot {
        WAVEHDR hdr{};
        std::vector<uint8_t> data;
      } slots[kBufCount];
      for (auto& s : slots) {
        s.data.assign(kChunkBytes, 0);
        s.hdr.lpData = reinterpret_cast<LPSTR>(s.data.data());
        s.hdr.dwBufferLength = static_cast<DWORD>(kChunkBytes);
        waveOutPrepareHeader(hwo, &s.hdr, sizeof(WAVEHDR));
        s.hdr.dwFlags |= WHDR_DONE;
      }

      ZegoAudioFrameParam ap;
      ap.sampleRate = ZEGO_AUDIO_SAMPLE_RATE_48K;
      ap.channel = ZEGO_AUDIO_CHANNEL_STEREO;

      while (!audio_render_stop.load()) {
        bool pushed_any = false;
        bool has_audio_sub = false;
        {
          std::lock_guard<std::mutex> lk(state_gate);
          has_audio_sub = !subscribed_audio_streams.empty();
        }
        for (auto& s : slots) {
          if ((s.hdr.dwFlags & WHDR_DONE) == 0) continue;
          if (engine && has_audio_sub) {
            engine->fetchCustomAudioRenderPCMData(s.data.data(), static_cast<unsigned int>(kChunkBytes), ap);
            int vol = playback_vol_ptr ? std::clamp(playback_vol_ptr->load(), 0, 100) : 80;
            if (vol == 0) {
              std::memset(s.data.data(), 0, kChunkBytes);
            } else if (vol < 100) {
              int16_t* pcm = reinterpret_cast<int16_t*>(s.data.data());
              size_t samples = kChunkBytes / sizeof(int16_t);
              for (size_t i = 0; i < samples; ++i) {
                pcm[i] = static_cast<int16_t>((static_cast<int32_t>(pcm[i]) * vol) / 100);
              }
            }
          } else {
            std::memset(s.data.data(), 0, kChunkBytes);
          }
          waveOutWrite(hwo, &s.hdr, sizeof(WAVEHDR));
          pushed_any = true;
        }
        Sleep(pushed_any ? 8 : 10);
      }

      waveOutReset(hwo);
      for (auto& s : slots) waveOutUnprepareHeader(hwo, &s.hdr, sizeof(WAVEHDR));
      waveOutClose(hwo);
    });
  }

  void stop_audio_render_loop() {
    audio_render_stop.store(true);
    if (audio_render_thread.joinable()) audio_render_thread.join();
  }

  void onRoomStateChanged(const std::string&, ZegoRoomStateChangedReason reason, int errorCode, const std::string&) override {
    if (reason == ZEGO_ROOM_STATE_CHANGED_REASON_LOGINED || reason == ZEGO_ROOM_STATE_CHANGED_REASON_RECONNECTED) {
      if (callbacks.on_connection) callbacks.on_connection("CONNECTED");
    } else if (reason == ZEGO_ROOM_STATE_CHANGED_REASON_LOGINING || reason == ZEGO_ROOM_STATE_CHANGED_REASON_RECONNECTING) {
      if (callbacks.on_connection) callbacks.on_connection("RECONNECTING");
    } else if (reason == ZEGO_ROOM_STATE_CHANGED_REASON_LOGIN_FAILED || reason == ZEGO_ROOM_STATE_CHANGED_REASON_RECONNECT_FAILED) {
      if (callbacks.on_connection) callbacks.on_connection("FAILED");
      if (callbacks.on_error && errorCode != 0) {
        callbacks.on_error(t("rtc.zego.joinError", {{"code", std::to_string(errorCode)}}));
      }
    } else {
      if (callbacks.on_connection) callbacks.on_connection("DISCONNECTED");
    }
  }

  void onRoomTokenWillExpire(const std::string&, int) override {
    if (callbacks.on_token_will_expire) callbacks.on_token_will_expire();
  }

  void onRoomStreamUpdate(const std::string&, ZegoUpdateType updateType,
                          const std::vector<ZegoStream>& streamList, const std::string&) override {
    if (!callbacks.on_publication) return;
    bool published = (updateType == ZEGO_UPDATE_TYPE_ADD);
    for (const auto& s : streamList) {
      uint32_t uid = static_cast<uint32_t>(std::strtoul(s.user.userID.c_str(), nullptr, 10));
      if (uid == 0 || uid == my_uid) continue;
      callbacks.on_publication(uid, s.streamID, true, published);
      callbacks.on_publication(uid, s.streamID, false, published);
    }
  }

  void onRoomUserUpdate(const std::string&, ZegoUpdateType updateType, const std::vector<ZegoUser>& userList) override {
    if (updateType != ZEGO_UPDATE_TYPE_DELETE || !callbacks.on_user_left) return;
    for (const auto& u : userList) {
      uint32_t uid = static_cast<uint32_t>(std::strtoul(u.userID.c_str(), nullptr, 10));
      if (uid != 0 && uid != my_uid) callbacks.on_user_left(uid);
    }
  }

  void onPublisherStateUpdate(const std::string&, ZegoPublisherState, int errorCode, const std::string&) override {
    if (errorCode != 0) {
      util::log_write("zego publish error: " + std::to_string(errorCode));
      if (callbacks.on_error) callbacks.on_error(t("rtc.zego.publishError", {{"code", std::to_string(errorCode)}}));
    }
  }

  void onPublisherQualityUpdate(const std::string&, const ZegoPublishStreamQuality& q) override {
    std::string enc_desc = q.isHardwareEncode
                               ? t("rtc.zego.bgHw")
                               : t("rtc.zego.bgSw");
    int w = 0, h = 0;
    {
      std::lock_guard<std::mutex> lk(state_gate);
      w = pub_width;
      h = pub_height;
      if (encoder_path_ptr) *encoder_path_ptr = enc_desc;
    }
    if (!callbacks.on_local_stats) return;
    LocalVideoStats out;
    out.width = w;
    out.height = h;
    out.capture_fps = q.videoCaptureFPS;
    out.encoder_fps = q.videoEncodeFPS;
    out.send_fps = q.videoSendFPS;
    out.send_bitrate = static_cast<int64_t>(q.videoKBPS * 1000.0);
    out.rtt_ms = q.rtt;
    out.codec_type = (q.videoCodecID == ZEGO_VIDEO_CODEC_ID_H265) ? 2 : 1;
    out.d3d11_zero_copy = false;
    out.encoder_path = enc_desc;
    callbacks.on_local_stats(out);
  }

  void onPlayerVideoSizeChanged(const std::string& streamID, int width, int height) override {
    std::lock_guard<std::mutex> lk(state_gate);
    if (streamID == active_play_stream) {
      last_play_w = width;
      last_play_h = height;
    }
  }

  void onPlayerQualityUpdate(const std::string& streamID, const ZegoPlayStreamQuality& q) override {
    if (!callbacks.on_remote_stats) return;
    RemoteVideoStats out;
    out.stream_id = streamID;
    {
      std::lock_guard<std::mutex> lk(state_gate);
      out.width = last_play_w;
      out.height = last_play_h;
    }
    size_t us = streamID.rfind('_');
    if (us != std::string::npos) {
      out.uid = static_cast<uint32_t>(std::strtoul(streamID.c_str() + us + 1, nullptr, 10));
    }
    out.decode_fps = q.videoDecodeFPS;
    out.render_fps = q.videoRenderFPS;
    out.receive_bitrate = static_cast<int64_t>(q.videoKBPS * 1000.0);
    out.loss_percent = (q.packetLostRate <= 1.0) ? (q.packetLostRate * 100.0) : q.packetLostRate;
    out.rtt_ms = q.rtt;
    out.e2e_delay_ms = q.peerToPeerDelay;
    callbacks.on_remote_stats(out);
  }

  void onRemoteVideoFrameRawData(unsigned char** data, unsigned int*, ZegoVideoFrameParam param, const std::string& streamID) override {
    if (leaving.load(std::memory_order_acquire) || !callbacks.on_remote_frame || !data || !data[0]) return;
    if (param.width <= 0 || param.height <= 0) return;
    int w = param.width, h = param.height;
    int cw = (w + 1) / 2, ch = (h + 1) / 2;

    if (param.format == ZEGO_VIDEO_FRAME_FORMAT_I420 && data[1] && data[2]) {
      {
        std::lock_guard<std::mutex> lk(state_gate);
        if (streamID == active_play_stream) { last_play_w = w; last_play_h = h; }
      }
      RawFrameI420 out;
      out.stream_id = streamID;
      out.width = w;
      out.height = h;
      out.y_stride = w;
      out.uv_stride = cw;
      out.timestamp_us = util::monotonic_us();
      out.y.resize(static_cast<size_t>(w) * h);
      out.u.resize(static_cast<size_t>(cw) * ch);
      out.v.resize(static_cast<size_t>(cw) * ch);
      int ys = param.strides[0] > 0 ? param.strides[0] : w;
      int us = param.strides[1] > 0 ? param.strides[1] : cw;
      int vs = param.strides[2] > 0 ? param.strides[2] : cw;
      for (int r = 0; r < h; ++r) {
        std::memcpy(out.y.data() + static_cast<size_t>(r) * w, data[0] + static_cast<size_t>(r) * ys, static_cast<size_t>(w));
      }
      for (int r = 0; r < ch; ++r) {
        std::memcpy(out.u.data() + static_cast<size_t>(r) * cw, data[1] + static_cast<size_t>(r) * us, static_cast<size_t>(cw));
        std::memcpy(out.v.data() + static_cast<size_t>(r) * cw, data[2] + static_cast<size_t>(r) * vs, static_cast<size_t>(cw));
      }
      callbacks.on_remote_frame(out);
    } else if (param.format == ZEGO_VIDEO_FRAME_FORMAT_NV12 && data[1]) {
      {
        std::lock_guard<std::mutex> lk(state_gate);
        if (streamID == active_play_stream) { last_play_w = w; last_play_h = h; }
      }
      RawFrameI420 out;
      out.stream_id = streamID;
      out.width = w;
      out.height = h;
      out.y_stride = w;
      out.uv_stride = cw;
      out.timestamp_us = util::monotonic_us();
      out.y.resize(static_cast<size_t>(w) * h);
      out.u.resize(static_cast<size_t>(cw) * ch);
      out.v.resize(static_cast<size_t>(cw) * ch);
      int ys = param.strides[0] > 0 ? param.strides[0] : w;
      int uvs = param.strides[1] > 0 ? param.strides[1] : cw * 2;
      for (int r = 0; r < h; ++r) {
        std::memcpy(out.y.data() + static_cast<size_t>(r) * w, data[0] + static_cast<size_t>(r) * ys, static_cast<size_t>(w));
      }
      for (int r = 0; r < ch; ++r) {
        const uint8_t* src = data[1] + static_cast<size_t>(r) * uvs;
        uint8_t* dst_u = out.u.data() + static_cast<size_t>(r) * cw;
        uint8_t* dst_v = out.v.data() + static_cast<size_t>(r) * cw;
        for (int c = 0; c < cw; ++c) {
          dst_u[c] = src[c * 2];
          dst_v[c] = src[c * 2 + 1];
        }
      }
      callbacks.on_remote_frame(out);
    }
  }
};

struct ZegoHolder {
  std::shared_ptr<ZegoImpl> impl;
};

}  // namespace

ZegoProvider::ZegoProvider() = default;
ZegoProvider::~ZegoProvider() { leave(); }

namespace {
std::mutex g_zego_dll_gate;
HMODULE g_zego_mod = nullptr;
std::wstring g_zego_loaded_dir;
}  // namespace

bool ZegoProvider::ensure_dll_loaded(std::string& error) {
  std::lock_guard<std::mutex> lock(g_zego_dll_gate);
  if (NativeRuntime::resolve_directory("zego").empty()) {
    error = t("rtc.zego.missingDll");
    return false;
  }
  if (g_zego_mod) {
    SetDllDirectoryW(g_zego_loaded_dir.c_str());
    return true;
  }
  std::wstring dir = NativeRuntime::prepare_load_directory("zego");
  if (dir.empty()) {
    error = t("rtc.zego.missingDll");
    return false;
  }
  SetDllDirectoryW(dir.c_str());
  HMODULE mod = LoadLibraryExW((dir + L"\\ZegoExpressEngine.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
  if (!mod) {
    error = t("rtc.zego.loadFailed", {{"code", std::to_string(GetLastError())}});
    return false;
  }
  g_zego_mod = mod;
  g_zego_loaded_dir = dir;
  util::log_write("Loaded ZegoExpressEngine.dll from: " + util::to_utf8(dir));
  return true;
}

bool ZegoProvider::join(const std::string& app_id,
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

  auto impl = std::make_shared<ZegoImpl>();
  impl->callbacks = callbacks;
  impl->room_id = room_id;
  impl->my_uid = uid;
  // Server Token04 binds stream_id_list to "<roomId>_<uid>".
  impl->publish_stream_id = room_id + "_" + std::to_string(uid);
  impl->encoder_path_ptr = &encoder_path_;
  impl->playback_vol_ptr = &playback_volume_;

  ZegoEngineProfile profile;
  profile.appID = static_cast<unsigned int>(std::strtoul(app_id.c_str(), nullptr, 10));
  profile.appSign = "";
  profile.scenario = ZEGO_SCENARIO_DEFAULT;
  profile.callbackSwitchToMainThread = false;

  impl->engine = ZegoExpressSDK::createEngine(profile, impl);
  if (!impl->engine) {
    error = t("rtc.zego.createEngineFailed");
    return false;
  }

  impl->engine->enableHardwareEncoder(true);
  impl->engine->enableHardwareDecoder(true);

  ZegoCustomVideoCaptureConfig vcap{};
  vcap.bufferType = ZEGO_VIDEO_BUFFER_TYPE_RAW_DATA;
  impl->engine->enableCustomVideoCapture(true, &vcap);

  ZegoCustomVideoRenderConfig vren{};
  vren.bufferType = ZEGO_VIDEO_BUFFER_TYPE_RAW_DATA;
  vren.frameFormatSeries = ZEGO_VIDEO_FRAME_FORMAT_SERIES_YUV;
  vren.enableEngineRender = false;
  impl->engine->enableCustomVideoRender(true, &vren);
  impl->engine->setCustomVideoRenderHandler(impl);

  ZegoCustomAudioConfig acfg{};
  acfg.sourceType = ZEGO_AUDIO_SOURCE_TYPE_CUSTOM;
  impl->engine->enableCustomAudioIO(true, &acfg);
  impl->start_audio_render_loop();

  ZegoUser user(std::to_string(uid), std::to_string(uid));
  ZegoRoomConfig rc;
  rc.token = token;
  rc.isUserStatusNotify = true;
  impl->engine->loginRoom(room_id, user, rc);

  impl_holder_ = new ZegoHolder{impl};
  joined_.store(true);
  return true;
}

void ZegoProvider::leave() {
  std::lock_guard<std::mutex> lock(gate_);
  if (!impl_holder_) {
    joined_.store(false);
    return;
  }
  auto* holder = static_cast<ZegoHolder*>(impl_holder_);
  impl_holder_ = nullptr;
  auto impl = holder->impl;
  delete holder;

  joined_.store(false);
  publishing_video_.store(false);
  publishing_audio_.store(false);

  if (impl) {
    impl->leaving.store(true, std::memory_order_release);
    {
      std::lock_guard<std::mutex> lk(impl->state_gate);
      impl->encoder_path_ptr = nullptr;
      impl->playback_vol_ptr = nullptr;
      impl->subscribed_video_streams.clear();
      impl->subscribed_audio_streams.clear();
      impl->active_play_stream.clear();
    }
    impl->stop_audio_render_loop();
    if (impl->engine) {
      impl->engine->stopPublishingStream();
      impl->engine->setCustomVideoRenderHandler(nullptr);
      impl->engine->logoutRoom(impl->room_id);
      std::mutex dm;
      std::condition_variable dcv;
      bool done = false;
      ZegoExpressSDK::destroyEngine(impl->engine, [&] {
        std::lock_guard<std::mutex> dlk(dm);
        done = true;
        dcv.notify_all();
      });
      std::unique_lock<std::mutex> dlk(dm);
      dcv.wait_for(dlk, std::chrono::milliseconds(1500), [&] { return done; });
      impl->engine = nullptr;
    }
    impl->callbacks = {};
  }
  pcm_chunker_.reset();
  encoder_path_.clear();
}

bool ZegoProvider::start_video(int width, int height, int fps, int max_bitrate_kbps, const std::string& optimization, std::string& error) {
  std::lock_guard<std::mutex> lock(gate_);
  auto* holder = static_cast<ZegoHolder*>(impl_holder_);
  auto impl = holder ? holder->impl : nullptr;
  if (!impl || !impl->engine) { error = t("rtc.zego.notConnected"); return false; }

  int capped_w = std::min(width, 1920);
  int capped_h = std::min(height, 1080);
  int capped_br = std::min(max_bitrate_kbps, kZegoMaxBitrate);

  ZegoVideoConfig vcfg(ZEGO_VIDEO_CONFIG_PRESET_1080P);
  vcfg.captureWidth = capped_w;
  vcfg.captureHeight = capped_h;
  vcfg.encodeWidth = capped_w;
  vcfg.encodeHeight = capped_h;
  vcfg.fps = fps;
  vcfg.bitrate = capped_br;
  impl->engine->setVideoConfig(vcfg);

  int tc_prop = (optimization == "detail")
                    ? ZEGO_TRAFFIC_CONTROL_PROPERTY_ADAPTIVE_FPS
                    : ZEGO_TRAFFIC_CONTROL_PROPERTY_ADAPTIVE_RESOLUTION;
  impl->engine->enableTrafficControl(true, tc_prop);

  video_fps_ = fps;
  video_max_bitrate_kbps_ = capped_br;
  {
    std::lock_guard<std::mutex> lk(impl->state_gate);
    impl->pub_width = capped_w;
    impl->pub_height = capped_h;
    encoder_path_ = t("rtc.zego.bgHwReq");
  }

  impl->engine->enableCamera(true);
  impl->engine->mutePublishStreamVideo(false);
  if (!publishing_audio_.load()) {
    impl->engine->mutePublishStreamAudio(true);
    impl->engine->startPublishingStream(impl->publish_stream_id);
  }
  publishing_video_.store(true);
  return true;
}

void ZegoProvider::update_video_size(int width, int height) {
  std::lock_guard<std::mutex> lock(gate_);
  if (!publishing_video_.load() || width <= 0 || height <= 0) return;
  auto* holder = static_cast<ZegoHolder*>(impl_holder_);
  auto impl = holder ? holder->impl : nullptr;
  if (!impl || !impl->engine) return;
  int capped_w = std::min(width, 1920);
  int capped_h = std::min(height, 1080);
  ZegoVideoConfig vcfg(ZEGO_VIDEO_CONFIG_PRESET_1080P);
  vcfg.captureWidth = capped_w;
  vcfg.captureHeight = capped_h;
  vcfg.encodeWidth = capped_w;
  vcfg.encodeHeight = capped_h;
  vcfg.fps = video_fps_;
  vcfg.bitrate = video_max_bitrate_kbps_;
  impl->engine->setVideoConfig(vcfg);
  std::lock_guard<std::mutex> lk(impl->state_gate);
  impl->pub_width = capped_w;
  impl->pub_height = capped_h;
}

void ZegoProvider::stop_video() {
  std::lock_guard<std::mutex> lock(gate_);
  publishing_video_.store(false);
  auto* holder = static_cast<ZegoHolder*>(impl_holder_);
  auto impl = holder ? holder->impl : nullptr;
  if (impl && impl->engine) {
    impl->engine->mutePublishStreamVideo(true);
    if (!publishing_audio_.load()) {
      impl->engine->stopPublishingStream();
    }
  }
  encoder_path_.clear();
}

bool ZegoProvider::start_audio() {
  std::lock_guard<std::mutex> lock(gate_);
  auto* holder = static_cast<ZegoHolder*>(impl_holder_);
  auto impl = holder ? holder->impl : nullptr;
  if (!impl || !impl->engine) return false;
  impl->engine->mutePublishStreamAudio(false);
  if (!publishing_video_.load()) {
    impl->engine->mutePublishStreamVideo(true);
    impl->engine->startPublishingStream(impl->publish_stream_id);
  }
  publishing_audio_.store(true);
  return true;
}

void ZegoProvider::stop_audio() {
  std::lock_guard<std::mutex> lock(gate_);
  publishing_audio_.store(false);
  auto* holder = static_cast<ZegoHolder*>(impl_holder_);
  auto impl = holder ? holder->impl : nullptr;
  if (impl && impl->engine) {
    impl->engine->mutePublishStreamAudio(true);
    if (!publishing_video_.load()) {
      impl->engine->stopPublishingStream();
    }
  }
  pcm_chunker_.reset();
}

bool ZegoProvider::push_d3d11_texture(ID3D11Texture2D*, int, int, int64_t, bool) {
  return false;
}

bool ZegoProvider::push_bgra_frame(const uint8_t* data, int stride, int width, int height, int64_t) {
  if (!publishing_video_.load() || !data || width <= 0 || height <= 0) return false;
  auto* holder = static_cast<ZegoHolder*>(impl_holder_);
  auto impl = holder ? holder->impl : nullptr;
  if (!impl || !impl->engine) return false;

  ZegoVideoFrameParam param{};
  param.format = ZEGO_VIDEO_FRAME_FORMAT_BGRA32;
  param.strides[0] = stride;
  param.width = width;
  param.height = height;
  param.rotation = 0;

  unsigned long long now_ms = static_cast<unsigned long long>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
  unsigned int data_len = static_cast<unsigned int>(stride * height);
  impl->engine->sendCustomVideoCaptureRawData(data, data_len, param, now_ms);
  return true;
}

void ZegoProvider::push_pcm_audio(const int16_t* samples, size_t frame_count, int sample_rate, int channels) {
  if (!publishing_audio_.load() || !samples || frame_count == 0) return;
  auto* holder = static_cast<ZegoHolder*>(impl_holder_);
  auto impl = holder ? holder->impl : nullptr;
  if (!impl || !impl->engine) return;
  pcm_chunker_.push(samples, frame_count, sample_rate, channels,
                    [impl](const int16_t* chunk, size_t chunk_frames, int rate, int ch) {
                      ZegoAudioFrameParam ap;
                      ap.sampleRate = static_cast<ZegoAudioSampleRate>(rate);
                      ap.channel = (ch == 1) ? ZEGO_AUDIO_CHANNEL_MONO : ZEGO_AUDIO_CHANNEL_STEREO;
                      unsigned int len = static_cast<unsigned int>(chunk_frames * ch * sizeof(int16_t));
                      impl->engine->sendCustomAudioCapturePCMData(
                          reinterpret_cast<unsigned char*>(const_cast<int16_t*>(chunk)), len, ap);
                    });
}

bool ZegoProvider::subscribe_video(const std::string& stream_id, bool enabled) {
  std::lock_guard<std::mutex> lock(gate_);
  auto* holder = static_cast<ZegoHolder*>(impl_holder_);
  auto impl = holder ? holder->impl : nullptr;
  if (!impl || !impl->engine || stream_id.empty()) return false;

  bool need_start = false;
  bool need_stop = false;
  {
    std::lock_guard<std::mutex> lk(impl->state_gate);
    bool was_playing = impl->subscribed_video_streams.count(stream_id) || impl->subscribed_audio_streams.count(stream_id);
    if (enabled) {
      impl->subscribed_video_streams.insert(stream_id);
      impl->active_play_stream = stream_id;
      need_start = !was_playing;
    } else {
      impl->subscribed_video_streams.erase(stream_id);
      if (impl->active_play_stream == stream_id) impl->active_play_stream.clear();
      bool still_playing = impl->subscribed_audio_streams.count(stream_id) > 0;
      need_stop = was_playing && !still_playing;
    }
  }
  if (need_start) impl->engine->startPlayingStream(stream_id);
  impl->engine->mutePlayStreamVideo(stream_id, !enabled);
  if (need_stop) impl->engine->stopPlayingStream(stream_id);
  return true;
}

bool ZegoProvider::subscribe_audio(const std::string& stream_id, bool enabled) {
  std::lock_guard<std::mutex> lock(gate_);
  auto* holder = static_cast<ZegoHolder*>(impl_holder_);
  auto impl = holder ? holder->impl : nullptr;
  if (!impl || !impl->engine || stream_id.empty()) return false;

  bool need_start = false;
  bool need_stop = false;
  {
    std::lock_guard<std::mutex> lk(impl->state_gate);
    bool was_playing = impl->subscribed_video_streams.count(stream_id) || impl->subscribed_audio_streams.count(stream_id);
    if (enabled) {
      impl->subscribed_audio_streams.insert(stream_id);
      need_start = !was_playing;
    } else {
      impl->subscribed_audio_streams.erase(stream_id);
      bool still_playing = impl->subscribed_video_streams.count(stream_id) > 0;
      need_stop = was_playing && !still_playing;
    }
  }
  if (need_start) impl->engine->startPlayingStream(stream_id);
  impl->engine->mutePlayStreamAudio(stream_id, !enabled);
  if (need_stop) impl->engine->stopPlayingStream(stream_id);
  return true;
}

void ZegoProvider::request_key_frame(const std::string&) {}

void ZegoProvider::set_playback_volume(int volume) {
  int v = std::clamp(volume, 0, 100);
  playback_volume_.store(v);
  std::lock_guard<std::mutex> lock(gate_);
  auto* holder = static_cast<ZegoHolder*>(impl_holder_);
  auto impl = holder ? holder->impl : nullptr;
  if (impl && impl->engine) {
    impl->engine->setAllPlayStreamVolume(v * 2);
  }
}

void ZegoProvider::renew_token(const std::string& token) {
  std::lock_guard<std::mutex> lock(gate_);
  auto* holder = static_cast<ZegoHolder*>(impl_holder_);
  auto impl = holder ? holder->impl : nullptr;
  if (impl && impl->engine) impl->engine->renewToken(impl->room_id, token);
}

std::string ZegoProvider::encoder_path() const {
  auto* holder = static_cast<ZegoHolder*>(impl_holder_);
  auto impl = holder ? holder->impl : nullptr;
  std::string path;
  if (!impl) {
    path = encoder_path_;
  } else {
    std::lock_guard<std::mutex> lk(impl->state_gate);
    path = encoder_path_;
  }
  return path.empty() ? t("rtc.encoderNotStarted") : path;
}

std::string ZegoProvider::sdk_version() const {
  auto* holder = static_cast<ZegoHolder*>(impl_holder_);
  auto impl = holder ? holder->impl : nullptr;
  if (impl && impl->engine) return ZegoExpressSDK::getVersion();
  return "3.25.0.50976";
}

#else

ZegoProvider::ZegoProvider() = default;
ZegoProvider::~ZegoProvider() = default;
bool ZegoProvider::ensure_dll_loaded(std::string& error) { error = t("rtc.zego.noSdk"); return false; }
bool ZegoProvider::join(const std::string&, const std::string&, const std::string&, uint32_t, ID3D11Device*, ID3D11DeviceContext*, const RtcCallbacks&, std::string& error) { error = t("rtc.zego.noSdk"); return false; }
void ZegoProvider::leave() {}
bool ZegoProvider::start_video(int, int, int, int, const std::string&, std::string& error) { error = t("rtc.zego.noSdk"); return false; }
void ZegoProvider::update_video_size(int, int) {}
void ZegoProvider::stop_video() {}
bool ZegoProvider::start_audio() { return false; }
void ZegoProvider::stop_audio() {}
bool ZegoProvider::push_d3d11_texture(ID3D11Texture2D*, int, int, int64_t, bool) { return false; }
bool ZegoProvider::push_bgra_frame(const uint8_t*, int, int, int, int64_t) { return false; }
void ZegoProvider::push_pcm_audio(const int16_t*, size_t, int, int) {}
bool ZegoProvider::subscribe_video(const std::string&, bool) { return false; }
bool ZegoProvider::subscribe_audio(const std::string&, bool) { return false; }
void ZegoProvider::request_key_frame(const std::string&) {}
void ZegoProvider::set_playback_volume(int) {}
void ZegoProvider::renew_token(const std::string&) {}
std::string ZegoProvider::encoder_path() const { return t("rtc.encoderNotIntegrated"); }
std::string ZegoProvider::sdk_version() const { return "unavailable"; }

#endif

}  // namespace piik::rtc
