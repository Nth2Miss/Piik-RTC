#include "wasapi_audio.hpp"
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <ksmedia.h>
#include <wrl/client.h>
#include <wrl/implements.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>
#include "core/util.hpp"

namespace piik::capture {

namespace {

class ActivationHandler final
    : public Microsoft::WRL::RuntimeClass<
          Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
          Microsoft::WRL::FtmBase,
          IActivateAudioInterfaceCompletionHandler> {
 public:
  HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  HRESULT hr = E_FAIL;
  Microsoft::WRL::ComPtr<IAudioClient> client;

  ~ActivationHandler() override {
    if (done) CloseHandle(done);
  }

  STDMETHODIMP ActivateCompleted(IActivateAudioInterfaceAsyncOperation* operation) override {
    HRESULT activate_hr = E_FAIL;
    Microsoft::WRL::ComPtr<IUnknown> punk;
    HRESULT op_hr = operation->GetActivateResult(&activate_hr, &punk);
    if (SUCCEEDED(op_hr) && SUCCEEDED(activate_hr) && punk) {
      hr = punk.As(&client);
    } else {
      hr = FAILED(op_hr) ? op_hr : activate_hr;
    }
    SetEvent(done);
    return S_OK;
  }
};

bool is_float_format(const WAVEFORMATEX* fmt) {
  if (!fmt) return false;
  if (fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) return true;
  if (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && fmt->cbSize >= 22) {
    const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(fmt);
    return IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
  }
  return false;
}

Microsoft::WRL::ComPtr<IAudioClient> create_system_client(std::string& error) {
  Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
  if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)))) {
    error = t("capture.wasapi.enumeratorFailed");
    return nullptr;
  }
  Microsoft::WRL::ComPtr<IMMDevice> device;
  if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device))) {
    error = t("capture.wasapi.noPlaybackDevice");
    return nullptr;
  }
  Microsoft::WRL::ComPtr<IAudioClient> client;
  if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.GetAddressOf())))) {
    error = t("capture.wasapi.openPlaybackFailed");
    return nullptr;
  }
  return client;
}

bool process_exists(DWORD pid) {
  if (pid == 0) return false;
  HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!h) return false;
  DWORD code = 0;
  bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
  CloseHandle(h);
  return alive;
}

std::string hex_hr(HRESULT hr) {
  char buf[24];
  std::snprintf(buf, sizeof(buf), "0x%08X", static_cast<unsigned int>(hr));
  return buf;
}

Microsoft::WRL::ComPtr<IAudioClient> create_process_client(DWORD pid, bool include_tree, std::string& error) {
  AUDIOCLIENT_ACTIVATION_PARAMS params{};
  params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
  params.ProcessLoopbackParams.TargetProcessId = pid;
  params.ProcessLoopbackParams.ProcessLoopbackMode =
      include_tree ? PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE
                   : PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE;

  PROPVARIANT pv{};
  pv.vt = VT_BLOB;
  pv.blob.cbSize = sizeof(params);
  pv.blob.pBlobData = reinterpret_cast<BYTE*>(&params);

  auto handler = Microsoft::WRL::Make<ActivationHandler>();
  Microsoft::WRL::ComPtr<IActivateAudioInterfaceAsyncOperation> op;
  HRESULT hr = ActivateAudioInterfaceAsync(
      VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,
      __uuidof(IAudioClient),
      &pv,
      handler.Get(),
      &op);
  if (FAILED(hr)) {
    util::log_write("WASAPI ActivateAudioInterfaceAsync failed: pid=" + std::to_string(pid) + " hr=" + hex_hr(hr));
    error = t("capture.wasapi.appAudioFailed", {{"hr", hex_hr(hr)}});
    return nullptr;
  }
  if (WaitForSingleObject(handler->done, 15000) != WAIT_OBJECT_0) {
    util::log_write("WASAPI ActivateAudioInterfaceAsync timed out: pid=" + std::to_string(pid));
    error = t("capture.wasapi.appAudioTimeout");
    return nullptr;
  }
  if (FAILED(handler->hr) || !handler->client) {
    util::log_write("WASAPI process loopback activate result failed: pid=" + std::to_string(pid) + " hr=" + hex_hr(handler->hr));
    error = t("capture.wasapi.loopbackFailed", {{"hr", hex_hr(handler->hr)}});
    return nullptr;
  }
  return handler->client;
}

}  // namespace

WasapiAudioCapture::~WasapiAudioCapture() {
  stop();
}

bool WasapiAudioCapture::process_loopback_supported() {
  return util::os_build_number() >= 19041;
}

bool WasapiAudioCapture::start(AudioMode mode, DWORD pid, PcmCallback on_pcm, ErrorCallback on_error, std::string& error) {
  stop();
  if (mode != AudioMode::System) {
    if (!process_loopback_supported()) {
      error = t("capture.wasapi.win10Required");
      return false;
    }
    if (pid == 0) {
      error = t("capture.wasapi.missingPid");
      return false;
    }
  }
  on_pcm_ = std::move(on_pcm);
  on_error_ = std::move(on_error);
  stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  running_.store(true);
  thread_ = std::thread(&WasapiAudioCapture::run, this, mode, pid);
  return true;
}

void WasapiAudioCapture::stop() {
  running_.store(false);
  if (stop_event_) SetEvent(stop_event_);
  if (thread_.joinable()) thread_.join();
  if (stop_event_) {
    CloseHandle(stop_event_);
    stop_event_ = nullptr;
  }
}

void WasapiAudioCapture::run(AudioMode mode, DWORD pid) {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);

  // If excluding a voice app that already exited, cleanly fall back to full system loopback
  if (mode == AudioMode::Exclude && !process_exists(pid)) {
    util::log_write("WASAPI exclude target exited, falling back to system loopback");
    mode = AudioMode::System;
    pid = 0;
  }
  if (mode == AudioMode::Include && !process_exists(pid)) {
    running_.store(false);
    if (on_error_) on_error_(t("capture.wasapi.targetExited"));
    CoUninitialize();
    return;
  }

  struct Attempt {
    DWORD rate;
    bool mix_format;
    bool auto_convert;
  };
  std::vector<Attempt> attempts;
  if (mode == AudioMode::System) {
    attempts = {{48000, false, true}, {44100, false, false}, {0, true, false}};
  } else {
    attempts = {{48000, false, false}, {44100, false, false}};
  }

  Microsoft::WRL::ComPtr<IAudioClient> client;
  int sample_rate = 48000;
  int channels = 2;
  int bits = 16;
  bool is_float = false;
  std::string last_err;
  HRESULT last_hr = E_FAIL;

  for (const auto& att : attempts) {
    std::string cerr;
    auto cand = (mode == AudioMode::System)
                    ? create_system_client(cerr)
                    : create_process_client(pid, mode == AudioMode::Include, cerr);
    if (!cand) {
      last_err = cerr;
      break;
    }

    DWORD flags = AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
    if (att.auto_convert) {
      flags |= AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    }

    HRESULT hr = E_FAIL;
    if (att.mix_format) {
      WAVEFORMATEX* mix = nullptr;
      if (SUCCEEDED(cand->GetMixFormat(&mix)) && mix) {
        hr = cand->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 200000, 0, mix, nullptr);
        if (SUCCEEDED(hr)) {
          sample_rate = static_cast<int>(mix->nSamplesPerSec);
          channels = static_cast<int>(mix->nChannels);
          bits = static_cast<int>(mix->wBitsPerSample);
          is_float = is_float_format(mix);
        }
        CoTaskMemFree(mix);
      }
    } else {
      WAVEFORMATEX pcm{};
      pcm.wFormatTag = WAVE_FORMAT_PCM;
      pcm.nChannels = 2;
      pcm.nSamplesPerSec = att.rate;
      pcm.wBitsPerSample = 16;
      pcm.nBlockAlign = 4;
      pcm.nAvgBytesPerSec = att.rate * 4;
      hr = cand->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 200000, 0, &pcm, nullptr);
      if (SUCCEEDED(hr)) {
        sample_rate = static_cast<int>(att.rate);
        channels = 2;
        bits = 16;
        is_float = false;
      }
    }

    last_hr = hr;
    if (SUCCEEDED(hr)) {
      client = cand;
      break;
    }
    util::log_write("WASAPI Initialize attempt failed: rate=" + std::to_string(att.rate) +
                    " mix=" + std::to_string(att.mix_format) + " hr=" + hex_hr(hr));
  }

  if (!client) {
    running_.store(false);
    std::string msg = last_err.empty() ? t("capture.wasapi.startFailed", {{"hr", hex_hr(last_hr)}}) : last_err;
    if (on_error_) on_error_(msg);
    CoUninitialize();
    return;
  }

  HANDLE ready_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  Microsoft::WRL::ComPtr<IAudioCaptureClient> capture;
  HRESULT hr = S_OK;
  if (!ready_event || FAILED(hr = client->SetEventHandle(ready_event)) ||
      FAILED(hr = client->GetService(IID_PPV_ARGS(&capture))) || FAILED(hr = client->Start())) {
    util::log_write("WASAPI start/service failed: hr=" + hex_hr(hr));
    if (ready_event) CloseHandle(ready_event);
    running_.store(false);
    if (on_error_) on_error_(t("capture.wasapi.startFailed", {{"hr", hex_hr(hr)}}));
    CoUninitialize();
    return;
  }

  util::log_write("WASAPI audio started: mode=" + std::to_string(static_cast<int>(mode)) +
                  " pid=" + std::to_string(pid) + " " + std::to_string(sample_rate) + "Hz " +
                  std::to_string(channels) + "ch");
  std::vector<int16_t> s16_buf;
  HANDLE waits[2] = {stop_event_, ready_event};

  while (running_.load()) {
    DWORD w = WaitForMultipleObjects(2, waits, FALSE, 250);
    if (w == WAIT_OBJECT_0) break;
    if (w != WAIT_OBJECT_0 + 1) continue;

    while (running_.load()) {
      UINT32 packet = 0;
      if (FAILED(capture->GetNextPacketSize(&packet))) {
        running_.store(false);
        if (on_error_) on_error_(t("capture.wasapi.disconnected"));
        break;
      }
      if (packet == 0) break;

      BYTE* data = nullptr;
      UINT32 frames = 0;
      DWORD buf_flags = 0;
      hr = capture->GetBuffer(&data, &frames, &buf_flags, nullptr, nullptr);
      if (FAILED(hr) || hr == AUDCLNT_S_BUFFER_EMPTY) break;

      int out_ch = std::min(2, std::max(1, channels));
      size_t out_samples = static_cast<size_t>(frames) * out_ch;
      if (s16_buf.size() < out_samples) s16_buf.resize(out_samples);

      if (buf_flags & AUDCLNT_BUFFERFLAGS_SILENT) {
        std::memset(s16_buf.data(), 0, out_samples * sizeof(int16_t));
      } else if (!is_float && bits == 16 && channels == out_ch) {
        std::memcpy(s16_buf.data(), data, out_samples * sizeof(int16_t));
      } else if (is_float) {
        const auto* f = reinterpret_cast<const float*>(data);
        for (UINT32 i = 0; i < frames; ++i) {
          for (int c = 0; c < out_ch; ++c) {
            float sample = std::clamp(f[i * channels + c], -1.0f, 1.0f);
            s16_buf[i * out_ch + c] = static_cast<int16_t>(std::lrintf(sample * 32767.0f));
          }
        }
      } else if (bits == 32) {
        const auto* s32 = reinterpret_cast<const int32_t*>(data);
        for (UINT32 i = 0; i < frames; ++i) {
          for (int c = 0; c < out_ch; ++c) {
            s16_buf[i * out_ch + c] = static_cast<int16_t>(s32[i * channels + c] >> 16);
          }
        }
      }

      if (on_pcm_) on_pcm_(s16_buf.data(), frames, sample_rate, out_ch);
      capture->ReleaseBuffer(frames);
    }
  }

  client->Stop();
  CloseHandle(ready_event);
  CoUninitialize();
  util::log_write("WASAPI audio stopped");
}

}  // namespace piik::capture
