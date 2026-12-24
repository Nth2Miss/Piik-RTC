#include "wgc_capture.hpp"
#include <windows.h>
#include <dwmapi.h>
#include <d3d11.h>
#include <dxgi.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <algorithm>
#include <cmath>
#include "core/util.hpp"

namespace piik::capture {

namespace {

struct WinRtState {
  winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice d3d_device{nullptr};
  winrt::Windows::Graphics::Capture::GraphicsCaptureItem item{nullptr};
  winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool frame_pool{nullptr};
  winrt::Windows::Graphics::Capture::GraphicsCaptureSession session{nullptr};
  winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool::FrameArrived_revoker frame_revoker{};
  winrt::Windows::Graphics::Capture::GraphicsCaptureItem::Closed_revoker closed_revoker{};
  winrt::Windows::Graphics::SizeInt32 pool_size{};
};

int even_dim(int v) {
  return std::max(2, v - (v % 2));
}

void compute_output_size(int src_w, int src_h, int target_w, int target_h, int& out_w, int& out_h) {
  src_w = std::max(2, src_w);
  src_h = std::max(2, src_h);
  if (target_w <= 0 || target_h <= 0) {
    out_w = even_dim(src_w);
    out_h = even_dim(src_h);
    return;
  }
  double scale = std::min({1.0, static_cast<double>(target_w) / src_w,
                           static_cast<double>(target_h) / src_h});
  out_w = even_dim(static_cast<int>(std::round(src_w * scale)));
  out_h = even_dim(static_cast<int>(std::round(src_h * scale)));
}

// Crops WGC window captures down to the window's client area so off-screen
// Win32 title bars / non-client borders on borderless fullscreen games are excluded.
RECT compute_client_crop(HWND hwnd, int tex_w, int tex_h) {
  RECT full{0, 0, tex_w, tex_h};
  if (!hwnd || !IsWindow(hwnd) || IsIconic(hwnd) || tex_w <= 1 || tex_h <= 1) return full;

  RECT client_rect{};
  if (!GetClientRect(hwnd, &client_rect)) return full;
  if (client_rect.right - client_rect.left <= 1 || client_rect.bottom - client_rect.top <= 1) return full;

  RECT dwm_rect{};
  bool has_dwm = SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &dwm_rect, sizeof(dwm_rect)));
  RECT win_rect{};
  bool has_win = GetWindowRect(hwnd, &win_rect) != FALSE;
  if (!has_dwm && !has_win) return full;

  RECT outer_rect = has_dwm ? dwm_rect : win_rect;
  if (has_dwm && has_win) {
    int dwm_err = std::abs((dwm_rect.right - dwm_rect.left) - tex_w) +
                  std::abs((dwm_rect.bottom - dwm_rect.top) - tex_h);
    int win_err = std::abs((win_rect.right - win_rect.left) - tex_w) +
                  std::abs((win_rect.bottom - win_rect.top) - tex_h);
    if (win_err + 2 < dwm_err) outer_rect = win_rect;
  }

  int ow = outer_rect.right - outer_rect.left;
  int oh = outer_rect.bottom - outer_rect.top;
  if (ow <= 1 || oh <= 1) return full;

  POINT upper_left{client_rect.left, client_rect.top};
  POINT lower_right{client_rect.right, client_rect.bottom};
  if (!ClientToScreen(hwnd, &upper_left) || !ClientToScreen(hwnd, &lower_right)) return full;
  if (lower_right.x <= upper_left.x || lower_right.y <= upper_left.y) return full;

  double sx = (std::abs(tex_w - ow) <= 2) ? 1.0 : static_cast<double>(tex_w) / static_cast<double>(ow);
  double sy = (std::abs(tex_h - oh) <= 2) ? 1.0 : static_cast<double>(tex_h) / static_cast<double>(oh);

  int left = static_cast<int>(std::lround((upper_left.x - outer_rect.left) * sx));
  int top = static_cast<int>(std::lround((upper_left.y - outer_rect.top) * sy));
  int right = static_cast<int>(std::lround((lower_right.x - outer_rect.left) * sx));
  int bottom = static_cast<int>(std::lround((lower_right.y - outer_rect.top) * sy));

  left = std::clamp(left, 0, tex_w - 2);
  top = std::clamp(top, 0, tex_h - 2);
  right = std::clamp(right, left + 2, tex_w);
  bottom = std::clamp(bottom, top + 2, tex_h);

  if (right - left < 16 || bottom - top < 16) return full;
  return RECT{left, top, right, bottom};
}

winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice wrap_d3d_device(ID3D11Device* device) {
  Microsoft::WRL::ComPtr<IDXGIDevice> dxgi;
  if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi)))) return nullptr;
  winrt::com_ptr<IInspectable> inspectable;
  if (FAILED(CreateDirect3D11DeviceFromDXGIDevice(dxgi.Get(), inspectable.put()))) return nullptr;
  return inspectable.as<winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice>();
}

winrt::Windows::Graphics::Capture::GraphicsCaptureItem create_item(const CaptureSelection& sel) {
  auto interop = winrt::get_activation_factory<
      winrt::Windows::Graphics::Capture::GraphicsCaptureItem,
      IGraphicsCaptureItemInterop>();
  winrt::Windows::Graphics::Capture::GraphicsCaptureItem item{nullptr};
  HRESULT hr = E_FAIL;
  if (sel.kind == "screen") {
    int target_idx = sel.screen_index;
    struct FindMon { int target; int idx; HMONITOR found; } fm{target_idx, 0, nullptr};
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR mon, HDC, LPRECT, LPARAM p) -> BOOL {
      auto* f = reinterpret_cast<FindMon*>(p);
      if (f->idx == f->target) { f->found = mon; return FALSE; }
      f->idx++;
      return TRUE;
    }, reinterpret_cast<LPARAM>(&fm));
    if (!fm.found) return nullptr;
    hr = interop->CreateForMonitor(fm.found, winrt::guid_of<ABI::Windows::Graphics::Capture::IGraphicsCaptureItem>(), winrt::put_abi(item));
  } else {
    if (!sel.hwnd || !IsWindow(sel.hwnd)) return nullptr;
    hr = interop->CreateForWindow(sel.hwnd, winrt::guid_of<ABI::Windows::Graphics::Capture::IGraphicsCaptureItem>(), winrt::put_abi(item));
  }
  return SUCCEEDED(hr) ? item : nullptr;
}

Microsoft::WRL::ComPtr<ID3D11Texture2D> surface_to_texture(
    const winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DSurface& surface) {
  auto access = surface.try_as<Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
  if (!access) return nullptr;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
  if (FAILED(access->GetInterface(IID_PPV_ARGS(&tex)))) return nullptr;
  return tex;
}

}  // namespace

WgcCapture::WgcCapture(ID3D11Device* device, ID3D11DeviceContext* context)
    : device_(device), context_(context) {
  if (device_) device_->QueryInterface(IID_PPV_ARGS(&video_device_));
  if (context_) context_->QueryInterface(IID_PPV_ARGS(&video_context_));
}

WgcCapture::~WgcCapture() {
  stop();
}

bool WgcCapture::is_supported() {
  try {
    return winrt::Windows::Graphics::Capture::GraphicsCaptureSession::IsSupported();
  } catch (...) {
    return false;
  }
}

void WgcCapture::prepare_minimized_window(HWND hwnd) {
  if (!hwnd || !IsIconic(hwnd)) return;
  HWND prev = GetForegroundWindow();
  ShowWindow(hwnd, SW_SHOWNOACTIVATE);
  if (prev && prev != hwnd) {
    SetWindowPos(hwnd, prev, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  }
  restored_minimized_ = hwnd;
}

void WgcCapture::restore_minimized_window() {
  if (!restored_minimized_) return;
  HWND hwnd = restored_minimized_;
  restored_minimized_ = nullptr;
  if (IsWindow(hwnd) && !IsIconic(hwnd)) ShowWindow(hwnd, SW_MINIMIZE);
}

bool WgcCapture::ensure_video_processor(int in_w, int in_h, bool output_nv12) {
  if (!video_device_ || !video_context_ || !device_) return false;
  if (vp_ && out_tex_ && out_view_ && vp_in_w_ == in_w && vp_in_h_ == in_h && vp_nv12_ == output_nv12) return true;

  out_view_.Reset();
  out_tex_.Reset();
  vp_input_copy_.Reset();
  vp_.Reset();
  vp_enum_.Reset();

  DXGI_FORMAT out_fmt = output_nv12 ? DXGI_FORMAT_NV12 : DXGI_FORMAT_B8G8R8A8_UNORM;
  D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
  content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
  content.InputFrameRate = {static_cast<UINT>(fps_), 1};
  content.InputWidth = static_cast<UINT>(in_w);
  content.InputHeight = static_cast<UINT>(in_h);
  content.OutputFrameRate = {static_cast<UINT>(fps_), 1};
  content.OutputWidth = static_cast<UINT>(out_w_);
  content.OutputHeight = static_cast<UINT>(out_h_);
  content.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;

  if (FAILED(video_device_->CreateVideoProcessorEnumerator(&content, &vp_enum_))) return false;
  UINT in_sup = 0, out_sup = 0;
  vp_enum_->CheckVideoProcessorFormat(DXGI_FORMAT_B8G8R8A8_UNORM, &in_sup);
  vp_enum_->CheckVideoProcessorFormat(out_fmt, &out_sup);
  if ((in_sup & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT) == 0 ||
      (out_sup & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT) == 0) {
    if (output_nv12) return ensure_video_processor(in_w, in_h, false);
    return false;
  }

  if (FAILED(video_device_->CreateVideoProcessor(vp_enum_.Get(), 0, &vp_))) return false;

  D3D11_TEXTURE2D_DESC td{};
  td.Width = static_cast<UINT>(out_w_);
  td.Height = static_cast<UINT>(out_h_);
  td.MipLevels = 1;
  td.ArraySize = 1;
  td.Format = out_fmt;
  td.SampleDesc = {1, 0};
  td.Usage = D3D11_USAGE_DEFAULT;
  td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  td.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
  if (FAILED(device_->CreateTexture2D(&td, nullptr, &out_tex_))) {
    // Retry without MISC_SHARED for strict drivers (e.g. NV12 shared restriction)
    td.MiscFlags = 0;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &out_tex_))) return false;
  }

  D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd{};
  ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
  ovd.Texture2D.MipSlice = 0;
  if (FAILED(video_device_->CreateVideoProcessorOutputView(out_tex_.Get(), vp_enum_.Get(), &ovd, &out_view_))) return false;

  vp_in_w_ = in_w;
  vp_in_h_ = in_h;
  vp_nv12_ = output_nv12;
  out_is_nv12_ = output_nv12;
  util::log_write("WGC D3D11 video processor ready: " + std::to_string(in_w) + "x" + std::to_string(in_h) +
                  " -> " + std::to_string(out_w_) + "x" + std::to_string(out_h_) +
                  (output_nv12 ? " NV12" : " BGRA"));
  return true;
}

bool WgcCapture::process_texture(ID3D11Texture2D* src, int in_w, int in_h, int64_t ts_us) {
  std::lock_guard<std::mutex> lock(d3d_gate_);
  if (!running_.load()) return false;

  RECT src_rc = target_hwnd_ ? compute_client_crop(target_hwnd_, in_w, in_h) : RECT{0, 0, in_w, in_h};
  int crop_w = src_rc.right - src_rc.left;
  int crop_h = src_rc.bottom - src_rc.top;
  bool cropped = (src_rc.left != 0 || src_rc.top != 0 || src_rc.right != in_w || src_rc.bottom != in_h);

  int new_out_w = out_w_;
  int new_out_h = out_h_;
  compute_output_size(crop_w, crop_h, target_w_, target_h_, new_out_w, new_out_h);
  if (new_out_w != out_w_ || new_out_h != out_h_) {
    int old_w = out_w_;
    int old_h = out_h_;
    out_w_ = new_out_w;
    out_h_ = new_out_h;
    staging_tex_.Reset();
    out_view_.Reset();
    out_tex_.Reset();
    vp_input_copy_.Reset();
    vp_.Reset();
    vp_enum_.Reset();
    vp_in_w_ = vp_in_h_ = 0;
    has_last_tex_.store(false);
    util::log_write("WGC output resized: " + std::to_string(old_w) + "x" + std::to_string(old_h) +
                    " -> " + std::to_string(out_w_) + "x" + std::to_string(out_h_) +
                    " (src=" + std::to_string(crop_w) + "x" + std::to_string(crop_h) + ")");
    if (on_size_changed_) on_size_changed_(out_w_, out_h_);
  }

  ID3D11Texture2D* deliver = src;
  bool is_nv12 = false;

  bool use_nv12 = prefer_nv12_ && !readback_enabled_.load();
  bool need_vp = (cropped || in_w != out_w_ || in_h != out_h_ || use_nv12);
  if (need_vp && ensure_video_processor(in_w, in_h, use_nv12)) {
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd{};
    ivd.FourCC = 0;
    ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorInputView> in_view;
    if (FAILED(video_device_->CreateVideoProcessorInputView(src, vp_enum_.Get(), &ivd, &in_view))) {
      if (!vp_input_copy_) {
        D3D11_TEXTURE2D_DESC id{};
        src->GetDesc(&id);
        id.Usage = D3D11_USAGE_DEFAULT;
        id.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        id.CPUAccessFlags = 0;
        id.MiscFlags = 0;
        device_->CreateTexture2D(&id, nullptr, &vp_input_copy_);
      }
      if (vp_input_copy_) {
        context_->CopyResource(vp_input_copy_.Get(), src);
        video_device_->CreateVideoProcessorInputView(vp_input_copy_.Get(), vp_enum_.Get(), &ivd, &in_view);
      }
    }
    if (in_view) {
      RECT dst_rc{0, 0, out_w_, out_h_};
      video_context_->VideoProcessorSetStreamSourceRect(vp_.Get(), 0, TRUE, &src_rc);
      video_context_->VideoProcessorSetStreamDestRect(vp_.Get(), 0, TRUE, &dst_rc);
      D3D11_VIDEO_PROCESSOR_STREAM stream{};
      stream.Enable = TRUE;
      stream.pInputSurface = in_view.Get();
      if (SUCCEEDED(video_context_->VideoProcessorBlt(vp_.Get(), out_view_.Get(), 0, 1, &stream))) {
        deliver = out_tex_.Get();
        is_nv12 = out_is_nv12_;
      }
    }
  } else if (crop_w == out_w_ && crop_h == out_h_) {
    // Copy into our own reusable GPU texture so WGC frame pool can be released immediately
    if (!out_tex_) {
      D3D11_TEXTURE2D_DESC td{};
      td.Width = static_cast<UINT>(out_w_);
      td.Height = static_cast<UINT>(out_h_);
      td.MipLevels = 1;
      td.ArraySize = 1;
      td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      td.SampleDesc = {1, 0};
      td.Usage = D3D11_USAGE_DEFAULT;
      td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
      device_->CreateTexture2D(&td, nullptr, &out_tex_);
      out_is_nv12_ = false;
    }
    if (out_tex_) {
      if (cropped) {
        D3D11_BOX box{};
        box.left = static_cast<UINT>(src_rc.left);
        box.top = static_cast<UINT>(src_rc.top);
        box.right = static_cast<UINT>(src_rc.right);
        box.bottom = static_cast<UINT>(src_rc.bottom);
        box.front = 0;
        box.back = 1;
        context_->CopySubresourceRegion(out_tex_.Get(), 0, 0, 0, 0, src, 0, &box);
      } else {
        context_->CopyResource(out_tex_.Get(), src);
      }
      deliver = out_tex_.Get();
      is_nv12 = false;
    }
  }

  has_last_tex_.store(deliver == out_tex_.Get() && out_tex_ != nullptr);
  last_frame_us_.store(ts_us);

  if (on_texture_) on_texture_(deliver, out_w_, out_h_, ts_us, is_nv12);
  if (readback_enabled_.load() && on_bgra_ && !is_nv12) {
    emit_bgra_readback(deliver, out_w_, out_h_, ts_us);
  }
  return true;
}

void WgcCapture::emit_bgra_readback(ID3D11Texture2D* src, int w, int h, int64_t ts_us) {
  D3D11_TEXTURE2D_DESC desc{};
  src->GetDesc(&desc);
  if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM && desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) return;

  if (!staging_tex_) {
    D3D11_TEXTURE2D_DESC sd{};
    sd.Width = desc.Width;
    sd.Height = desc.Height;
    sd.MipLevels = 1;
    sd.ArraySize = 1;
    sd.Format = desc.Format;
    sd.SampleDesc = {1, 0};
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(device_->CreateTexture2D(&sd, nullptr, &staging_tex_))) return;
  } else {
    D3D11_TEXTURE2D_DESC sd{};
    staging_tex_->GetDesc(&sd);
    if (sd.Width != desc.Width || sd.Height != desc.Height) {
      staging_tex_.Reset();
      return;
    }
  }

  context_->CopyResource(staging_tex_.Get(), src);
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (FAILED(context_->Map(staging_tex_.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return;

  int stride = w * 4;
  size_t len = static_cast<size_t>(stride) * h;
  if (readback_buf_.size() != len) readback_buf_.resize(len);
  const auto* s = static_cast<const uint8_t*>(mapped.pData);
  if (static_cast<int>(mapped.RowPitch) == stride) {
    std::memcpy(readback_buf_.data(), s, len);
  } else {
    for (int y = 0; y < h; ++y) {
      std::memcpy(readback_buf_.data() + static_cast<size_t>(y) * stride, s + static_cast<size_t>(y) * mapped.RowPitch, static_cast<size_t>(stride));
    }
  }
  context_->Unmap(staging_tex_.Get(), 0);
  on_bgra_(readback_buf_.data(), stride, w, h, ts_us);
}

void WgcCapture::idle_loop() {
  while (running_.load()) {
    Sleep(250);
    if (!running_.load()) break;
    if (target_hwnd_ && (!IsWindow(target_hwnd_) || IsIconic(target_hwnd_))) {
      if (on_ended_) on_ended_(t("capture.wgc.windowClosed"));
      break;
    }
    int64_t now = util::monotonic_us();
    int64_t last = last_frame_us_.load();
    if (has_last_tex_.load() && last > 0 && now - last >= 550'000) {
      std::lock_guard<std::mutex> lock(d3d_gate_);
      if (!running_.load() || !out_tex_) continue;
      last_frame_us_.store(now);
      if (on_texture_) on_texture_(out_tex_.Get(), out_w_, out_h_, now, out_is_nv12_);
      if (readback_enabled_.load() && on_bgra_ && !out_is_nv12_) {
        emit_bgra_readback(out_tex_.Get(), out_w_, out_h_, now);
      }
    }
  }
}

bool WgcCapture::start(const CaptureSelection& selection,
                       int target_w,
                       int target_h,
                       int fps,
                       bool prefer_nv12,
                       TextureCallback on_texture,
                       BgraCallback on_bgra,
                       EndedCallback on_ended,
                       std::string& error) {
  stop();
  if (!device_ || !context_) { error = t("capture.wgc.noD3d11"); return false; }
  if (!is_supported()) { error = t("capture.wgc.unsupported"); return false; }

  fps_ = std::clamp(fps, 1, 60);
  prefer_nv12_ = prefer_nv12;
  on_texture_ = std::move(on_texture);
  on_bgra_ = std::move(on_bgra);
  on_ended_ = std::move(on_ended);
  target_hwnd_ = selection.kind == "window" ? selection.hwnd : nullptr;
  if (target_hwnd_) prepare_minimized_window(target_hwnd_);

  try {
    auto* state = new WinRtState();
    state->d3d_device = wrap_d3d_device(device_);
    if (!state->d3d_device) {
      delete state;
      restore_minimized_window();
      error = t("capture.wgc.winrtDeviceFailed");
      return false;
    }
    state->item = create_item(selection);
    if (!state->item) {
      delete state;
      restore_minimized_window();
      error = t("capture.wgc.sourceUnavailable");
      return false;
    }
    state->pool_size = state->item.Size();
    if (state->pool_size.Width <= 1 || state->pool_size.Height <= 1) {
      delete state;
      restore_minimized_window();
      error = t("capture.wgc.invalidSize");
      return false;
    }

    RECT init_crop = target_hwnd_ ? compute_client_crop(target_hwnd_, state->pool_size.Width, state->pool_size.Height)
                                  : RECT{0, 0, state->pool_size.Width, state->pool_size.Height};
    int src_w = std::max(2L, init_crop.right - init_crop.left);
    int src_h = std::max(2L, init_crop.bottom - init_crop.top);

    target_w_ = target_w;
    target_h_ = target_h;
    compute_output_size(src_w, src_h, target_w_, target_h_, out_w_, out_h_);

    state->frame_pool = winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool::CreateFreeThreaded(
        state->d3d_device,
        winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized,
        3,
        state->pool_size);

    state->session = state->frame_pool.CreateCaptureSession(state->item);
    state->session.IsCursorCaptureEnabled(true);
    try { state->session.IsBorderRequired(false); } catch (...) {}

    interop_state_ = state;
    running_.store(true);
    last_frame_us_.store(util::monotonic_us());
    last_pace_us_.store(0);
    has_last_tex_.store(false);

    state->closed_revoker = state->item.Closed(winrt::auto_revoke, [this](auto&&, auto&&) {
      if (running_.load() && on_ended_) on_ended_(t("capture.wgc.sourceClosed"));
    });

    state->frame_revoker = state->frame_pool.FrameArrived(winrt::auto_revoke,
        [this, state](auto&& sender, auto&&) {
          if (!running_.load()) return;
          auto frame = sender.TryGetNextFrame();
          if (!frame) return;
          auto size = frame.ContentSize();
          if (size.Width <= 1 || size.Height <= 1) return;
          if (size.Width != state->pool_size.Width || size.Height != state->pool_size.Height) {
            state->pool_size = size;
            sender.Recreate(state->d3d_device,
                            winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized,
                            3, size);
            return;
          }
          int64_t now = util::monotonic_us();
          int64_t min_interval = static_cast<int64_t>(1'000'000.0 / fps_ * 0.8);
          int64_t prev = last_pace_us_.load();
          if (prev > 0 && now - prev < min_interval) return;
          last_pace_us_.store(now);

          auto tex = surface_to_texture(frame.Surface());
          if (!tex) return;
          D3D11_TEXTURE2D_DESC desc{};
          tex->GetDesc(&desc);
          process_texture(tex.Get(), static_cast<int>(desc.Width), static_cast<int>(desc.Height), now);
        });

    state->session.StartCapture();
    idle_thread_ = std::thread(&WgcCapture::idle_loop, this);
    util::log_write("WGC started: pool=" + std::to_string(state->pool_size.Width) + "x" + std::to_string(state->pool_size.Height) +
                    " crop=" + std::to_string(init_crop.left) + "," + std::to_string(init_crop.top) + "," +
                    std::to_string(init_crop.right) + "," + std::to_string(init_crop.bottom) +
                    " out=" + std::to_string(out_w_) + "x" + std::to_string(out_h_) +
                    " fps=" + std::to_string(fps_) + (prefer_nv12_ ? " prefer=NV12" : " prefer=BGRA"));
    return true;
  } catch (const winrt::hresult_error& e) {
    error = t("capture.wgc.startFailedDetail", {{"detail", util::to_utf8(e.message().c_str())}});
    stop();
    return false;
  } catch (...) {
    error = t("capture.wgc.startFailed");
    stop();
    return false;
  }
}

void WgcCapture::stop() {
  bool was = running_.exchange(false);
  if (idle_thread_.joinable()) idle_thread_.join();
  if (interop_state_) {
    auto* state = static_cast<WinRtState*>(interop_state_);
    interop_state_ = nullptr;
    try { state->frame_revoker.revoke(); } catch (...) {}
    try { state->closed_revoker.revoke(); } catch (...) {}
    try { if (state->session) state->session.Close(); } catch (...) {}
    try { if (state->frame_pool) state->frame_pool.Close(); } catch (...) {}
    delete state;
  }
  {
    std::lock_guard<std::mutex> lock(d3d_gate_);
    staging_tex_.Reset();
    out_view_.Reset();
    out_tex_.Reset();
    vp_input_copy_.Reset();
    vp_.Reset();
    vp_enum_.Reset();
    vp_in_w_ = vp_in_h_ = 0;
    has_last_tex_.store(false);
  }
  readback_buf_.clear();
  readback_buf_.shrink_to_fit();
  restore_minimized_window();
  target_hwnd_ = nullptr;
  if (was) util::log_write("WGC stopped");
}

}  // namespace piik::capture
