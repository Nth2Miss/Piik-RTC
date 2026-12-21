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
#include <vector>
#include "core/util.hpp"

namespace piik::capture {

namespace {

class ActivationHandler final
    : public Microsoft::WRL::RuntimeClass<
          Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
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
    error = "无法初始化音频设备枚举器。";
    return nullptr;
  }
  Microsoft::WRL::ComPtr<IMMDevice> device;
  if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device))) {
    error = "未找到可用的播放设备。";
    return nullptr;
  }
  Microsoft::WRL::ComPtr<IAudioClient> client;
  if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.GetAddressOf())))) {
    error = "无法打开默认播放设备。";
    return nullptr;
  }
  return client;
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
    error = "启动程序音频采集失败。";
    return nullptr;
  }
  if (WaitForSingleObject(handler->done, 15000) != WAIT_OBJECT_0) {
    error = "启动程序音频采集超时。";
    return nullptr;
  }
  if (FAILED(handler->hr) || !handler->client) {
    error = "无法初始化程序级音频环回。";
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
      error = "当前 Windows 版本不支持程序声音或语音过滤（需 Win10 2004+）。";
      return false;
    }
    if (pid == 0) {
      error = "缺少目标程序 PID。";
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

  std::string err;
  Microsoft::WRL::ComPtr<IAudioClient> client =
      mode == AudioMode::System
          ? create_system_client(err)
          : create_process_client(pid, mode == AudioMode::Include, err);

  if (!client) {
    running_.store(false);
    if (on_error_) on_error_(err.empty() ? "音频采集初始化失败。" : err);
    CoUninitialize();
    return;
  }

  WAVEFORMATEX pcm48{};
  pcm48.wFormatTag = WAVE_FORMAT_PCM;
  pcm48.nChannels = 2;
  pcm48.nSamplesPerSec = 48000;
  pcm48.wBitsPerSample = 16;
  pcm48.nBlockAlign = 4;
  pcm48.nAvgBytesPerSec = 48000 * 4;

  DWORD flags = AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
  if (mode == AudioMode::System) {
    flags |= AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
  }

  int sample_rate = 48000;
  int channels = 2;
  int bits = 16;
  bool is_float = false;

  HRESULT hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 200000, 0, &pcm48, nullptr);
  if (FAILED(hr) && mode == AudioMode::System) {
    WAVEFORMATEX* mix = nullptr;
    if (SUCCEEDED(client->GetMixFormat(&mix)) && mix) {
      hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                              AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                              200000, 0, mix, nullptr);
      if (SUCCEEDED(hr)) {
        sample_rate = static_cast<int>(mix->nSamplesPerSec);
        channels = static_cast<int>(mix->nChannels);
        bits = static_cast<int>(mix->wBitsPerSample);
        is_float = is_float_format(mix);
      }
      CoTaskMemFree(mix);
    }
  } else if (FAILED(hr)) {
    pcm48.nSamplesPerSec = 44100;
    pcm48.nAvgBytesPerSec = 44100 * 4;
    hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 200000, 0, &pcm48, nullptr);
    if (SUCCEEDED(hr)) sample_rate = 44100;
  }

  HANDLE ready_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  Microsoft::WRL::ComPtr<IAudioCaptureClient> capture;
  if (FAILED(hr) || !ready_event || FAILED(client->SetEventHandle(ready_event)) ||
      FAILED(client->GetService(IID_PPV_ARGS(&capture))) || FAILED(client->Start())) {
    if (ready_event) CloseHandle(ready_event);
    running_.store(false);
    if (on_error_) on_error_("无法启动 WASAPI 音频采集。");
    CoUninitialize();
    return;
  }

  util::log_write("WASAPI audio started: " + std::to_string(sample_rate) + "Hz " + std::to_string(channels) + "ch");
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
        if (on_error_) on_error_("音频设备已断开。");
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
