#include "renderer.hpp"
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <wincodec.h>
#include <algorithm>
#include <cmath>
#include <vector>
#include "core/util.hpp"

namespace piik::ui {

namespace {

constexpr const char* kVideoVS = R"(
struct VSOut {
  float4 pos : SV_POSITION;
  float2 uv  : TEXCOORD0;
};
VSOut main(uint id : SV_VertexID) {
  float2 pos[4] = {
    float2(-1.0,  1.0),
    float2( 1.0,  1.0),
    float2(-1.0, -1.0),
    float2( 1.0, -1.0)
  };
  float2 uv[4] = {
    float2(0.0, 0.0),
    float2(1.0, 0.0),
    float2(0.0, 1.0),
    float2(1.0, 1.0)
  };
  VSOut o;
  o.pos = float4(pos[id], 0.0, 1.0);
  o.uv = uv[id];
  return o;
}
)";

constexpr const char* kI420PS = R"(
Texture2D texY : register(t0);
Texture2D texU : register(t1);
Texture2D texV : register(t2);
SamplerState samp : register(s0);
float4 main(float4 pos : SV_POSITION, float2 uv : TEXCOORD0) : SV_Target {
  float y = texY.Sample(samp, uv).r;
  float u = texU.Sample(samp, uv).r - 0.5;
  float v = texV.Sample(samp, uv).r - 0.5;
  float3 rgb;
  rgb.r = y + 1.402 * v;
  rgb.g = y - 0.344136 * u - 0.714136 * v;
  rgb.b = y + 1.772 * u;
  return float4(saturate(rgb), 1.0);
}
)";

constexpr const char* kNv12PS = R"(
Texture2D texY : register(t0);
Texture2D texUV : register(t1);
SamplerState samp : register(s0);
float4 main(float4 pos : SV_POSITION, float2 uv : TEXCOORD0) : SV_Target {
  float y = texY.Sample(samp, uv).r;
  float2 uvSample = texUV.Sample(samp, uv).rg - float2(0.5, 0.5);
  float u = uvSample.x;
  float v = uvSample.y;
  float3 rgb;
  rgb.r = y + 1.402 * v;
  rgb.g = y - 0.344136 * u - 0.714136 * v;
  rgb.b = y + 1.772 * u;
  return float4(saturate(rgb), 1.0);
}
)";

constexpr const char* kBgraPS = R"(
Texture2D tex : register(t0);
SamplerState samp : register(s0);
float4 main(float4 pos : SV_POSITION, float2 uv : TEXCOORD0) : SV_Target {
  float4 c = tex.Sample(samp, uv);
  return float4(c.rgb, 1.0);
}
)";

}  // namespace

Renderer::~Renderer() {
  if (d2d_drawing_ && d2d_ctx_) d2d_ctx_->EndDraw();
  dcomp_visual_.Reset();
  dcomp_target_.Reset();
  dcomp_device_.Reset();
  if (dcomp_dll_) {
    FreeLibrary(dcomp_dll_);
    dcomp_dll_ = nullptr;
  }
}

bool Renderer::init(HWND hwnd, int width, int height) {
  hwnd_ = hwnd;
  width_px_ = std::max(1, width);
  height_px_ = std::max(1, height);
  UINT dpi = GetDpiForWindow(hwnd);
  dpi_scale_ = std::max(1.0f, static_cast<float>(dpi) / 96.0f);
  width_dip_ = static_cast<float>(width_px_) / dpi_scale_;
  height_dip_ = static_cast<float>(height_px_) / dpi_scale_;

  UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
  D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1};
  D3D_FEATURE_LEVEL got{};
  HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels, 3,
                                 D3D11_SDK_VERSION, &d3d_device_, &got, &d3d_context_);
  if (FAILED(hr)) {
    flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels, 3,
                           D3D11_SDK_VERSION, &d3d_device_, &got, &d3d_context_);
  }
  if (FAILED(hr)) {
    hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                           levels, 3, D3D11_SDK_VERSION, &d3d_device_, &got, &d3d_context_);
  }
  if (FAILED(hr)) return false;

  Microsoft::WRL::ComPtr<ID3D11Multithread> mt;
  if (SUCCEEDED(d3d_context_.As(&mt)) && mt) {
    mt->SetMultithreadProtected(TRUE);
  }

  Microsoft::WRL::ComPtr<IDXGIDevice1> dxgi_dev;
  if (FAILED(d3d_device_.As(&dxgi_dev))) return false;
  Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
  if (FAILED(dxgi_dev->GetAdapter(&adapter))) return false;
  Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
  if (FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) return false;

  DXGI_SWAP_CHAIN_DESC1 sd{};
  sd.Width = static_cast<UINT>(width_px_);
  sd.Height = static_cast<UINT>(height_px_);
  sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  sd.SampleDesc = {1, 0};
  sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  sd.BufferCount = 2;
  sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  sd.Scaling = DXGI_SCALING_STRETCH;
  sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;

  // Bind the swap chain behind WS_CHILD controls via DirectComposition so native
  // child EDIT windows composite cleanly without an owned popup window.
  using PFN_DCompositionCreateDevice = HRESULT(WINAPI*)(IDXGIDevice*, REFIID, void**);
  dcomp_dll_ = LoadLibraryW(L"dcomp.dll");
  auto create_dcomp = dcomp_dll_
      ? reinterpret_cast<PFN_DCompositionCreateDevice>(GetProcAddress(dcomp_dll_, "DCompositionCreateDevice"))
      : nullptr;
  if (create_dcomp &&
      SUCCEEDED(factory->CreateSwapChainForComposition(d3d_device_.Get(), &sd, nullptr, &swap_chain_)) &&
      SUCCEEDED(create_dcomp(dxgi_dev.Get(), __uuidof(IDCompositionDevice), reinterpret_cast<void**>(dcomp_device_.GetAddressOf()))) &&
      SUCCEEDED(dcomp_device_->CreateTargetForHwnd(hwnd, FALSE, &dcomp_target_)) &&
      SUCCEEDED(dcomp_device_->CreateVisual(&dcomp_visual_)) &&
      SUCCEEDED(dcomp_visual_->SetContent(swap_chain_.Get())) &&
      SUCCEEDED(dcomp_target_->SetRoot(dcomp_visual_.Get())) &&
      SUCCEEDED(dcomp_device_->Commit())) {
    dcomp_active_ = true;
  } else {
    dcomp_visual_.Reset();
    dcomp_target_.Reset();
    dcomp_device_.Reset();
    swap_chain_.Reset();
    if (dcomp_dll_) {
      FreeLibrary(dcomp_dll_);
      dcomp_dll_ = nullptr;
    }
    dcomp_active_ = false;
    sd.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;
    hr = factory->CreateSwapChainForHwnd(d3d_device_.Get(), hwnd, &sd, nullptr, nullptr, &swap_chain_);
    if (FAILED(hr)) return false;
  }

  if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1),
                               reinterpret_cast<void**>(d2d_factory_.GetAddressOf())))) return false;
  if (FAILED(d2d_factory_->CreateDevice(dxgi_dev.Get(), &d2d_device_))) return false;
  if (FAILED(d2d_device_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &d2d_ctx_))) return false;
  if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                 reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf())))) return false;

  d2d_ctx_->SetDpi(static_cast<float>(dpi), static_cast<float>(dpi));
  d2d_ctx_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
  d2d_ctx_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &brush_);

  if (!create_d2d_target()) return false;
  create_video_pipeline();
  return true;
}

bool Renderer::create_d2d_target() {
  d2d_ctx_->SetTarget(nullptr);
  d2d_target_.Reset();
  rtv_.Reset();

  Microsoft::WRL::ComPtr<ID3D11Texture2D> back;
  if (FAILED(swap_chain_->GetBuffer(0, IID_PPV_ARGS(&back)))) return false;
  if (FAILED(d3d_device_->CreateRenderTargetView(back.Get(), nullptr, &rtv_))) return false;

  Microsoft::WRL::ComPtr<IDXGISurface> surface;
  if (FAILED(back.As(&surface))) return false;
  float dpi = dpi_scale_ * 96.0f;
  D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
      D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
      dpi, dpi);
  return SUCCEEDED(d2d_ctx_->CreateBitmapFromDxgiSurface(surface.Get(), &props, &d2d_target_));
}

bool Renderer::create_video_pipeline() {
  Microsoft::WRL::ComPtr<ID3DBlob> vsb, ps_i, ps_n, ps_b, err;
  if (FAILED(D3DCompile(kVideoVS, strlen(kVideoVS), nullptr, nullptr, nullptr, "main", "vs_5_0", 0, 0, &vsb, &err))) return false;
  if (FAILED(D3DCompile(kI420PS, strlen(kI420PS), nullptr, nullptr, nullptr, "main", "ps_5_0", 0, 0, &ps_i, &err))) return false;
  if (FAILED(D3DCompile(kNv12PS, strlen(kNv12PS), nullptr, nullptr, nullptr, "main", "ps_5_0", 0, 0, &ps_n, &err))) return false;
  if (FAILED(D3DCompile(kBgraPS, strlen(kBgraPS), nullptr, nullptr, nullptr, "main", "ps_5_0", 0, 0, &ps_b, &err))) return false;

  d3d_device_->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs_);
  d3d_device_->CreatePixelShader(ps_i->GetBufferPointer(), ps_i->GetBufferSize(), nullptr, &ps_i420_);
  d3d_device_->CreatePixelShader(ps_n->GetBufferPointer(), ps_n->GetBufferSize(), nullptr, &ps_nv12_);
  d3d_device_->CreatePixelShader(ps_b->GetBufferPointer(), ps_b->GetBufferSize(), nullptr, &ps_bgra_);

  D3D11_SAMPLER_DESC s{};
  s.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  d3d_device_->CreateSamplerState(&s, &sampler_);

  D3D11_BLEND_DESC b{};
  b.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
  d3d_device_->CreateBlendState(&b, &blend_);
  return true;
}

void Renderer::set_dpi(UINT dpi) {
  dpi_scale_ = std::max(1.0f, static_cast<float>(dpi) / 96.0f);
  width_dip_ = static_cast<float>(width_px_) / dpi_scale_;
  height_dip_ = static_cast<float>(height_px_) / dpi_scale_;
  if (d2d_ctx_) d2d_ctx_->SetDpi(static_cast<float>(dpi), static_cast<float>(dpi));
  resize(width_px_, height_px_);
}

void Renderer::resize(int width, int height) {
  if (!swap_chain_ || width <= 0 || height <= 0) return;
  width_px_ = width;
  height_px_ = height;
  width_dip_ = static_cast<float>(width_px_) / dpi_scale_;
  height_dip_ = static_cast<float>(height_px_) / dpi_scale_;
  if (d2d_drawing_) { d2d_ctx_->EndDraw(); d2d_drawing_ = false; }
  d2d_ctx_->SetTarget(nullptr);
  d2d_target_.Reset();
  rtv_.Reset();
  swap_chain_->ResizeBuffers(0, static_cast<UINT>(width_px_), static_cast<UINT>(height_px_), DXGI_FORMAT_UNKNOWN, 0);
  create_d2d_target();
  if (dcomp_active_ && dcomp_device_) dcomp_device_->Commit();
}

void Renderer::flush_d2d() {
  if (d2d_drawing_) {
    d2d_ctx_->EndDraw();
    d2d_drawing_ = false;
  }
}

void Renderer::resume_d2d() {
  if (!d2d_drawing_) {
    d2d_ctx_->SetTarget(d2d_target_.Get());
    d2d_ctx_->BeginDraw();
    d2d_drawing_ = true;
  }
}

void Renderer::begin_frame(const Theme& theme, bool soft_glow_bg) {
  d2d_ctx_->SetTarget(d2d_target_.Get());
  d2d_ctx_->BeginDraw();
  d2d_drawing_ = true;
  d2d_ctx_->Clear(theme.wall);

  if (soft_glow_bg) {
    // Matches setup.html subtle blue top-left & warm orange bottom-right radial glows
    D2D1_GRADIENT_STOP s1[2] = {
        {0.0f, hex(0x3478E5, theme.dark ? 0.16f : 0.11f)},
        {1.0f, hex(0x3478E5, 0.0f)},
    };
    Microsoft::WRL::ComPtr<ID2D1GradientStopCollection> c1;
    if (SUCCEEDED(d2d_ctx_->CreateGradientStopCollection(s1, 2, &c1))) {
      Microsoft::WRL::ComPtr<ID2D1RadialGradientBrush> b1;
      auto props = D2D1::RadialGradientBrushProperties(
          D2D1::Point2F(width_dip_ * 0.08f, -height_dip_ * 0.08f), D2D1::Point2F(0, 0),
          width_dip_ * 0.72f, height_dip_ * 0.68f);
      if (SUCCEEDED(d2d_ctx_->CreateRadialGradientBrush(props, c1.Get(), &b1))) {
        d2d_ctx_->FillRectangle(D2D1::RectF(0, 0, width_dip_, height_dip_), b1.Get());
      }
    }
    D2D1_GRADIENT_STOP s2[2] = {
        {0.0f, hex(0xE77D38, theme.dark ? 0.13f : 0.09f)},
        {1.0f, hex(0xE77D38, 0.0f)},
    };
    Microsoft::WRL::ComPtr<ID2D1GradientStopCollection> c2;
    if (SUCCEEDED(d2d_ctx_->CreateGradientStopCollection(s2, 2, &c2))) {
      Microsoft::WRL::ComPtr<ID2D1RadialGradientBrush> b2;
      auto props = D2D1::RadialGradientBrushProperties(
          D2D1::Point2F(width_dip_ * 1.02f, height_dip_ * 1.08f), D2D1::Point2F(0, 0),
          width_dip_ * 0.68f, height_dip_ * 0.62f);
      if (SUCCEEDED(d2d_ctx_->CreateRadialGradientBrush(props, c2.Get(), &b2))) {
        d2d_ctx_->FillRectangle(D2D1::RectF(0, 0, width_dip_, height_dip_), b2.Get());
      }
    }
  }
}

void Renderer::end_frame() {
  flush_d2d();
  swap_chain_->Present(1, 0);
}

void Renderer::upload_remote_i420(const RawFrameI420& frame) {
  std::lock_guard<std::mutex> lock(video_gate_);
  pending_i420_ = frame;
  has_pending_i420_ = true;
  video_mode_ = 1;
  video_w_ = frame.width;
  video_h_ = frame.height;
  has_video_.store(frame.width > 0 && frame.height > 0, std::memory_order_release);
}

void Renderer::upload_local_bgra(const uint8_t* data, int stride, int width, int height) {
  if (!data || width <= 0 || height <= 0) return;
  std::lock_guard<std::mutex> lock(video_gate_);
  if (!tex_bgra_ || video_w_ != width || video_h_ != height) {
    tex_bgra_.Reset();
    srv_bgra_.Reset();
    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(width);
    td.Height = static_cast<UINT>(height);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc = {1, 0};
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(d3d_device_->CreateTexture2D(&td, nullptr, &tex_bgra_))) return;
    d3d_device_->CreateShaderResourceView(tex_bgra_.Get(), nullptr, &srv_bgra_);
  }
  d3d_context_->UpdateSubresource(tex_bgra_.Get(), 0, nullptr, data, static_cast<UINT>(stride), 0);
  video_mode_ = 0;
  video_w_ = width;
  video_h_ = height;
  has_video_.store(true, std::memory_order_release);
}

void Renderer::update_local_texture(ID3D11Texture2D* tex, int width, int height, bool is_nv12) {
  if (!tex || width <= 0 || height <= 0) return;
  D3D11_TEXTURE2D_DESC src_desc{};
  tex->GetDesc(&src_desc);
  std::lock_guard<std::mutex> lock(video_gate_);
  if (is_nv12 && src_desc.Format == DXGI_FORMAT_NV12) {
    bool recreate = !tex_nv12_;
    if (tex_nv12_) {
      D3D11_TEXTURE2D_DESC td{};
      tex_nv12_->GetDesc(&td);
      recreate = (td.Width != src_desc.Width || td.Height != src_desc.Height);
    }
    if (recreate) {
      tex_nv12_.Reset();
      srv_nv12_y_.Reset();
      srv_nv12_uv_.Reset();
      D3D11_TEXTURE2D_DESC td{};
      td.Width = src_desc.Width;
      td.Height = src_desc.Height;
      td.MipLevels = 1;
      td.ArraySize = 1;
      td.Format = DXGI_FORMAT_NV12;
      td.SampleDesc = {1, 0};
      td.Usage = D3D11_USAGE_DEFAULT;
      td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      if (FAILED(d3d_device_->CreateTexture2D(&td, nullptr, &tex_nv12_))) return;
      D3D11_SHADER_RESOURCE_VIEW_DESC ydesc{};
      ydesc.Format = DXGI_FORMAT_R8_UNORM;
      ydesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
      ydesc.Texture2D.MipLevels = 1;
      if (FAILED(d3d_device_->CreateShaderResourceView(tex_nv12_.Get(), &ydesc, &srv_nv12_y_))) return;
      D3D11_SHADER_RESOURCE_VIEW_DESC uvdesc{};
      uvdesc.Format = DXGI_FORMAT_R8G8_UNORM;
      uvdesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
      uvdesc.Texture2D.MipLevels = 1;
      if (FAILED(d3d_device_->CreateShaderResourceView(tex_nv12_.Get(), &uvdesc, &srv_nv12_uv_))) return;
    }
    d3d_context_->CopyResource(tex_nv12_.Get(), tex);
    video_mode_ = 2;
    video_w_ = width;
    video_h_ = height;
    has_video_.store(true, std::memory_order_release);
    return;
  }
  if (src_desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM && src_desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) return;
  if (!tex_bgra_ || video_w_ != width || video_h_ != height) {
    tex_bgra_.Reset();
    srv_bgra_.Reset();
    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(width);
    td.Height = static_cast<UINT>(height);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = src_desc.Format;
    td.SampleDesc = {1, 0};
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(d3d_device_->CreateTexture2D(&td, nullptr, &tex_bgra_))) return;
    d3d_device_->CreateShaderResourceView(tex_bgra_.Get(), nullptr, &srv_bgra_);
  }
  d3d_context_->CopyResource(tex_bgra_.Get(), tex);
  video_mode_ = 0;
  video_w_ = width;
  video_h_ = height;
  has_video_.store(true, std::memory_order_release);
}

void Renderer::clear_video() {
  std::lock_guard<std::mutex> lock(video_gate_);
  has_video_.store(false, std::memory_order_release);
  has_pending_i420_ = false;
  video_w_ = video_h_ = 0;
}

void Renderer::draw_video(const D2D1_RECT_F& rect, const std::string& fit, float radius) {
  std::lock_guard<std::mutex> lock(video_gate_);
  if (!has_video_.load(std::memory_order_relaxed) || !vs_ || !rtv_) return;

  if (has_pending_i420_) {
    has_pending_i420_ = false;
    int w = pending_i420_.width, h = pending_i420_.height;
    int cw = (w + 1) / 2, ch = (h + 1) / 2;
    D3D11_TEXTURE2D_DESC td{};
    bool recreate = !tex_y_;
    if (tex_y_) {
      tex_y_->GetDesc(&td);
      recreate = (static_cast<int>(td.Width) != w || static_cast<int>(td.Height) != h);
    }
    if (recreate) {
      tex_y_.Reset(); tex_u_.Reset(); tex_v_.Reset();
      srv_y_.Reset(); srv_u_.Reset(); srv_v_.Reset();
      D3D11_TEXTURE2D_DESC d{};
      d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_R8_UNORM;
      d.SampleDesc = {1, 0}; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      d.Width = static_cast<UINT>(w); d.Height = static_cast<UINT>(h);
      d3d_device_->CreateTexture2D(&d, nullptr, &tex_y_);
      d.Width = static_cast<UINT>(cw); d.Height = static_cast<UINT>(ch);
      d3d_device_->CreateTexture2D(&d, nullptr, &tex_u_);
      d3d_device_->CreateTexture2D(&d, nullptr, &tex_v_);
      if (tex_y_) d3d_device_->CreateShaderResourceView(tex_y_.Get(), nullptr, &srv_y_);
      if (tex_u_) d3d_device_->CreateShaderResourceView(tex_u_.Get(), nullptr, &srv_u_);
      if (tex_v_) d3d_device_->CreateShaderResourceView(tex_v_.Get(), nullptr, &srv_v_);
    }
    if (tex_y_ && tex_u_ && tex_v_) {
      d3d_context_->UpdateSubresource(tex_y_.Get(), 0, nullptr, pending_i420_.y.data(), static_cast<UINT>(pending_i420_.y_stride), 0);
      d3d_context_->UpdateSubresource(tex_u_.Get(), 0, nullptr, pending_i420_.u.data(), static_cast<UINT>(pending_i420_.uv_stride), 0);
      d3d_context_->UpdateSubresource(tex_v_.Get(), 0, nullptr, pending_i420_.v.data(), static_cast<UINT>(pending_i420_.uv_stride), 0);
    }
  }

  float rw = rect.right - rect.left;
  float rh = rect.bottom - rect.top;
  if (rw <= 1.0f || rh <= 1.0f || video_w_ <= 0 || video_h_ <= 0) return;

  float vx = rect.left, vy = rect.top, vw = rw, vh = rh;
  if (fit != "fill") {
    float sa = static_cast<float>(video_w_) / static_cast<float>(video_h_);
    float da = rw / rh;
    if (fit == "cover") {
      if (sa > da) { vw = rh * sa; vx = rect.left + (rw - vw) * 0.5f; }
      else { vh = rw / sa; vy = rect.top + (rh - vh) * 0.5f; }
    } else {
      if (sa > da) { vh = rw / sa; vy = rect.top + (rh - vh) * 0.5f; }
      else { vw = rh * sa; vx = rect.left + (rw - vw) * 0.5f; }
    }
  }

  (void)radius;
  flush_d2d();
  d3d_context_->OMSetRenderTargets(1, rtv_.GetAddressOf(), nullptr);
  float bf[4] = {0, 0, 0, 0};
  d3d_context_->OMSetBlendState(blend_.Get(), bf, 0xFFFFFFFF);
  D3D11_VIEWPORT vp{};
  vp.TopLeftX = vx * dpi_scale_;
  vp.TopLeftY = vy * dpi_scale_;
  vp.Width = vw * dpi_scale_;
  vp.Height = vh * dpi_scale_;
  vp.MinDepth = 0.0f;
  vp.MaxDepth = 1.0f;
  d3d_context_->RSSetViewports(1, &vp);

  D3D11_RECT scissor{
      static_cast<LONG>(rect.left * dpi_scale_),
      static_cast<LONG>(rect.top * dpi_scale_),
      static_cast<LONG>(rect.right * dpi_scale_),
      static_cast<LONG>(rect.bottom * dpi_scale_),
  };
  D3D11_RASTERIZER_DESC rs{};
  rs.FillMode = D3D11_FILL_SOLID;
  rs.CullMode = D3D11_CULL_NONE;
  rs.ScissorEnable = TRUE;
  Microsoft::WRL::ComPtr<ID3D11RasterizerState> rstate;
  d3d_device_->CreateRasterizerState(&rs, &rstate);
  d3d_context_->RSSetState(rstate.Get());
  d3d_context_->RSSetScissorRects(1, &scissor);

  d3d_context_->IASetInputLayout(nullptr);
  d3d_context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
  d3d_context_->VSSetShader(vs_.Get(), nullptr, 0);
  d3d_context_->PSSetSamplers(0, 1, sampler_.GetAddressOf());

  if (video_mode_ == 1 && srv_y_ && srv_u_ && srv_v_) {
    ID3D11ShaderResourceView* srvs[3] = {srv_y_.Get(), srv_u_.Get(), srv_v_.Get()};
    d3d_context_->PSSetShader(ps_i420_.Get(), nullptr, 0);
    d3d_context_->PSSetShaderResources(0, 3, srvs);
    d3d_context_->Draw(4, 0);
  } else if (video_mode_ == 2 && srv_nv12_y_ && srv_nv12_uv_) {
    ID3D11ShaderResourceView* srvs[2] = {srv_nv12_y_.Get(), srv_nv12_uv_.Get()};
    d3d_context_->PSSetShader(ps_nv12_.Get(), nullptr, 0);
    d3d_context_->PSSetShaderResources(0, 2, srvs);
    d3d_context_->Draw(4, 0);
  } else if (video_mode_ == 0 && srv_bgra_) {
    d3d_context_->PSSetShader(ps_bgra_.Get(), nullptr, 0);
    d3d_context_->PSSetShaderResources(0, 1, srv_bgra_.GetAddressOf());
    d3d_context_->Draw(4, 0);
  }
  d3d_context_->RSSetState(nullptr);
  resume_d2d();
}

ID2D1Bitmap* Renderer::get_bitmap(const std::string& key, const uint8_t* bgra, int w, int h) {
  auto it = bitmaps_.find(key);
  if (it != bitmaps_.end()) return it->second.Get();
  if (!bgra || w <= 0 || h <= 0) return nullptr;
  D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
  Microsoft::WRL::ComPtr<ID2D1Bitmap> bmp;
  if (FAILED(d2d_ctx_->CreateBitmap(D2D1::SizeU(static_cast<UINT32>(w), static_cast<UINT32>(h)), bgra, static_cast<UINT32>(w * 4), props, &bmp))) {
    return nullptr;
  }
  auto* raw = bmp.Get();
  bitmaps_[key] = std::move(bmp);
  return raw;
}

void Renderer::clear_bitmap_cache() {
  bitmaps_.clear();
}

void Renderer::set_clip(const D2D1_RECT_F& rect) { d2d_ctx_->PushAxisAlignedClip(rect, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE); }
void Renderer::pop_clip() { d2d_ctx_->PopAxisAlignedClip(); }

void Renderer::fill_rect(const D2D1_RECT_F& r, const D2D1_COLOR_F& c) {
  brush_->SetColor(c);
  d2d_ctx_->FillRectangle(r, brush_.Get());
}

void Renderer::fill_round(const D2D1_RECT_F& r, float radius, const D2D1_COLOR_F& c) {
  brush_->SetColor(c);
  d2d_ctx_->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush_.Get());
}

void Renderer::stroke_round(const D2D1_RECT_F& r, float radius, const D2D1_COLOR_F& c, float width) {
  brush_->SetColor(c);
  d2d_ctx_->DrawRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush_.Get(), width);
}

void Renderer::draw_shadow_round(const D2D1_RECT_F& r, float radius, float alpha) {
  // Multi-layer soft shadow matching CSS panel-shadow
  for (int i = 3; i >= 1; --i) {
    float spread = static_cast<float>(i) * 4.0f;
    float dy = static_cast<float>(i) * 3.0f;
    D2D1_RECT_F sr{r.left - spread * 0.4f, r.top + dy * 0.45f, r.right + spread * 0.4f, r.bottom + dy + spread * 0.35f};
    fill_round(sr, radius + spread * 0.25f, D2D1::ColorF(0.08f, 0.13f, 0.22f, alpha / (static_cast<float>(i) * 1.4f)));
  }
  fill_round(D2D1::RectF(r.left, r.top + 3.0f, r.right, r.bottom + 3.0f), radius, D2D1::ColorF(0.10f, 0.16f, 0.25f, alpha * 0.9f));
}

void Renderer::draw_panel(const D2D1_RECT_F& r, float radius, const Theme& t, bool shadow) {
  if (shadow) draw_shadow_round(r, radius, t.dark ? 0.34f : 0.13f);
  fill_round(r, radius, t.paper);
  // Subtle surface glaze
  D2D1_GRADIENT_STOP gs[2] = {
      {0.0f, t.dark ? hex(0xE0EDFF, 0.06f) : hex(0xFFFFFF, 0.55f)},
      {0.65f, D2D1::ColorF(1, 1, 1, 0.0f)},
  };
  Microsoft::WRL::ComPtr<ID2D1GradientStopCollection> col;
  if (SUCCEEDED(d2d_ctx_->CreateGradientStopCollection(gs, 2, &col))) {
    Microsoft::WRL::ComPtr<ID2D1LinearGradientBrush> lg;
    if (SUCCEEDED(d2d_ctx_->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(D2D1::Point2F(r.left, r.top), D2D1::Point2F(r.right, r.bottom)),
            col.Get(), &lg))) {
      d2d_ctx_->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), lg.Get());
    }
  }
  stroke_round(r, radius, t.line, 1.0f);
  // Top inner rim highlight
  draw_line(r.left + radius * 0.8f, r.top + 1.0f, r.right - radius * 0.8f, r.top + 1.0f, t.surface_rim, 1.0f);
}

void Renderer::draw_circle(float cx, float cy, float r, const D2D1_COLOR_F& c) {
  brush_->SetColor(c);
  d2d_ctx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), brush_.Get());
}

void Renderer::stroke_circle(float cx, float cy, float r, const D2D1_COLOR_F& c, float width) {
  brush_->SetColor(c);
  d2d_ctx_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), brush_.Get(), width);
}

void Renderer::draw_line(float x1, float y1, float x2, float y2, const D2D1_COLOR_F& c, float width) {
  brush_->SetColor(c);
  d2d_ctx_->DrawLine(D2D1::Point2F(x1, y1), D2D1::Point2F(x2, y2), brush_.Get(), width);
}

IDWriteTextFormat* Renderer::get_format(float size, DWRITE_FONT_WEIGHT weight, TextAlign align, bool wrap, bool mono, bool top_align) {
  uint64_t key = (static_cast<uint64_t>(std::lround(size * 10.0f)) << 32) ^
                 (static_cast<uint64_t>(weight) << 16) ^
                 (static_cast<uint64_t>(align) << 4) ^
                 (top_align ? 4ULL : 0ULL) ^
                 (wrap ? 2ULL : 0ULL) ^
                 (mono ? 1ULL : 0ULL);
  auto it = formats_.find(key);
  if (it != formats_.end()) return it->second.Get();

  Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt;
  const wchar_t* family = mono ? L"Consolas" : L"Microsoft YaHei UI";
  dwrite_->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                            size, L"zh-CN", &fmt);
  if (fmt) {
    fmt->SetTextAlignment(align == TextAlign::Center ? DWRITE_TEXT_ALIGNMENT_CENTER
                          : align == TextAlign::Right ? DWRITE_TEXT_ALIGNMENT_TRAILING
                                                      : DWRITE_TEXT_ALIGNMENT_LEADING);
    fmt->SetParagraphAlignment(top_align ? DWRITE_PARAGRAPH_ALIGNMENT_NEAR : DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    fmt->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
  }
  auto* raw = fmt.Get();
  formats_[key] = std::move(fmt);
  return raw;
}

void Renderer::draw_text(const std::string& utf8,
                         const D2D1_RECT_F& rect,
                         const D2D1_COLOR_F& color,
                         float size,
                         DWRITE_FONT_WEIGHT weight,
                         TextAlign align,
                         bool single_line,
                         bool ellipsis,
                         bool mono,
                         bool top_align) {
  if (utf8.empty()) return;
  auto* fmt = get_format(size, weight, align, !single_line, mono, top_align);
  if (!fmt) return;
  std::wstring w = util::to_wide(utf8);
  brush_->SetColor(color);
  if (single_line && ellipsis) {
    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
    if (SUCCEEDED(dwrite_->CreateTextLayout(w.c_str(), static_cast<UINT32>(w.size()), fmt,
                                            std::max(1.0f, rect.right - rect.left),
                                            std::max(1.0f, rect.bottom - rect.top), &layout))) {
      Microsoft::WRL::ComPtr<IDWriteInlineObject> trim;
      DWRITE_TRIMMING tr{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
      dwrite_->CreateEllipsisTrimmingSign(fmt, &trim);
      layout->SetTrimming(&tr, trim.Get());
      d2d_ctx_->DrawTextLayout(D2D1::Point2F(rect.left, rect.top), layout.Get(), brush_.Get());
      return;
    }
  }
  d2d_ctx_->DrawText(w.c_str(), static_cast<UINT32>(w.size()), fmt, rect, brush_.Get());
}

float Renderer::measure_text_width(const std::string& utf8, float size, DWRITE_FONT_WEIGHT weight) {
  if (utf8.empty()) return 0.0f;
  auto* fmt = get_format(size, weight, TextAlign::Left, false, false);
  if (!fmt) return 0.0f;
  std::wstring w = util::to_wide(utf8);
  Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
  if (FAILED(dwrite_->CreateTextLayout(w.c_str(), static_cast<UINT32>(w.size()), fmt, 4000.0f, 100.0f, &layout))) return 0.0f;
  DWRITE_TEXT_METRICS m{};
  layout->GetMetrics(&m);
  return m.widthIncludingTrailingWhitespace;
}

void Renderer::push_transform(const D2D1::Matrix3x2F& m) {
  d2d_ctx_->SetTransform(m);
}

void Renderer::pop_transform() {
  d2d_ctx_->SetTransform(D2D1::Matrix3x2F::Identity());
}

void Renderer::draw_brand_mark(float cx, float cy, float size, const D2D1_COLOR_F& ink, float anim_sec, bool dark) {
  // Exact vector translation of BrandMark (viewBox 0 0 32 32) + brand-motion.css wiggle, wink & golden sparkles
  float s = size / 32.0f;
  float ox = cx - size * 0.5f;
  float oy = cy - size * 0.5f;
  auto pt = [&](float x, float y) { return D2D1::Point2F(ox + x * s, oy + y * s); };
  float sw = std::max(1.6f, 2.4f * s);
  brush_->SetColor(ink);

  Microsoft::WRL::ComPtr<ID2D1StrokeStyle> style;
  D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(
      D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
  d2d_factory_->CreateStrokeStyle(&sp, nullptr, 0, &style);

  // Compute animation progress p in [0, 1] over 1.6s (if anim_sec >= 0)
  float p = (anim_sec >= 0.0f && anim_sec < 1.6f) ? (anim_sec / 1.6f) : 1.0f;

  // Body rect x=4 y=8 w=24 h=18 rx=4
  d2d_ctx_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(ox + 4 * s, oy + 8 * s, ox + 28 * s, oy + 26 * s), 4 * s, 4 * s), brush_.Get(), sw, style.Get());

  // Antenna m11 4 l5 4 l5 -4 with wiggle rotation around (16, 8)
  float ant_deg = 0.0f;
  if (p >= 0.08f && p <= 0.30f) {
    float t = (p - 0.08f) / 0.22f;
    ant_deg = -10.0f * std::sin(t * 3.14159265f * 2.5f) * (1.0f - t * 0.35f);
  }
  D2D1_MATRIX_3X2_F saved_xf;
  d2d_ctx_->GetTransform(&saved_xf);
  if (std::fabs(ant_deg) > 0.05f) {
    d2d_ctx_->SetTransform(D2D1::Matrix3x2F::Rotation(ant_deg, pt(16, 8)) * saved_xf);
  }
  d2d_ctx_->DrawLine(pt(11, 4), pt(16, 8), brush_.Get(), sw, style.Get());
  d2d_ctx_->DrawLine(pt(16, 8), pt(21, 4), brush_.Get(), sw, style.Get());
  if (std::fabs(ant_deg) > 0.05f) {
    d2d_ctx_->SetTransform(saved_xf);
  }

  // Legs M10 29 l2 -3 m10 3 l-2 -3
  d2d_ctx_->DrawLine(pt(10, 29), pt(12, 26), brush_.Get(), sw, style.Get());
  d2d_ctx_->DrawLine(pt(22, 29), pt(20, 26), brush_.Get(), sw, style.Get());
  // Left eye dot
  d2d_ctx_->FillEllipse(D2D1::Ellipse(pt(11.5f, 16.5f), 1.35f * s, 1.35f * s), brush_.Get());

  // Right eye: open dot (0..0.38) -> cute wink arc (0.38..1.0)
  if (p < 0.38f) {
    float sy = p < 0.34f ? 1.0f : (1.0f - 0.85f * ((p - 0.34f) / 0.04f));
    d2d_ctx_->FillEllipse(D2D1::Ellipse(pt(21.3f, 16.5f), 1.35f * s, 1.35f * s * sy), brush_.Get());
  } else {
    float wprog = std::clamp((p - 0.38f) / 0.08f, 0.0f, 1.0f);
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> geo;
    if (SUCCEEDED(d2d_factory_->CreatePathGeometry(&geo))) {
      Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
      if (SUCCEEDED(geo->Open(&sink))) {
        float x0 = 19.0f, x1 = 19.0f + (23.7f - 19.0f) * wprog;
        float mx = (x0 + x1) * 0.5f;
        sink->BeginFigure(pt(x0, 17.0f), D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(pt(mx, 17.0f - 2.2f * wprog), pt(x1, 17.0f)));
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
        sink->Close();
        d2d_ctx_->DrawGeometry(geo.Get(), brush_.Get(), sw, style.Get());
      }
    }
  }

  // Golden sparkles popping out from the wink (0.42..0.82)
  if (p >= 0.42f && p <= 0.84f) {
    auto draw_sparkle = [&](float tp, float dx_max, float dy_max, float base_x, float base_y, float max_sz) {
      if (tp <= 0.0f || tp >= 1.0f) return;
      float alpha = tp < 0.16f ? (tp / 0.16f) : (1.0f - (tp - 0.16f) / 0.84f);
      float sc = tp < 0.35f ? (0.2f + 0.8f * (tp / 0.35f)) : (1.0f - 0.7f * ((tp - 0.35f) / 0.65f));
      float sx = base_x + dx_max * tp;
      float sy = base_y + dy_max * tp;
      float r = max_sz * sc * s;
      D2D1_COLOR_F sc_col = dark ? hex(0xF4C14D, alpha) : hex(0xD08A22, alpha);
      brush_->SetColor(sc_col);
      D2D1_POINT_2F c = pt(sx, sy);
      d2d_ctx_->DrawLine(D2D1::Point2F(c.x - r, c.y), D2D1::Point2F(c.x + r, c.y), brush_.Get(), std::max(1.2f, 1.5f * s), style.Get());
      d2d_ctx_->DrawLine(D2D1::Point2F(c.x, c.y - r), D2D1::Point2F(c.x, c.y + r), brush_.Get(), std::max(1.2f, 1.5f * s), style.Get());
    };
    draw_sparkle((p - 0.42f) / 0.40f, 7.5f, -7.5f, 27.5f, 9.0f, 3.0f);
    draw_sparkle((p - 0.45f) / 0.38f, 6.0f, 5.5f, 28.0f, 18.0f, 2.4f);
  }
}

void Renderer::fill_vertical_gradient(const D2D1_RECT_F& r, const D2D1_COLOR_F& top, const D2D1_COLOR_F& bottom, float radius) {
  D2D1_GRADIENT_STOP gs[2] = {{0.0f, top}, {1.0f, bottom}};
  Microsoft::WRL::ComPtr<ID2D1GradientStopCollection> col;
  if (FAILED(d2d_ctx_->CreateGradientStopCollection(gs, 2, &col))) return;
  Microsoft::WRL::ComPtr<ID2D1LinearGradientBrush> lg;
  if (FAILED(d2d_ctx_->CreateLinearGradientBrush(
          D2D1::LinearGradientBrushProperties(D2D1::Point2F(r.left, r.top), D2D1::Point2F(r.left, r.bottom)),
          col.Get(), &lg))) return;
  if (radius > 0.0f) d2d_ctx_->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), lg.Get());
  else d2d_ctx_->FillRectangle(r, lg.Get());
}

void Renderer::fill_diagonal_gradient(const D2D1_RECT_F& r, const D2D1_COLOR_F& c0, const D2D1_COLOR_F& c1, float radius) {
  D2D1_GRADIENT_STOP gs[2] = {{0.0f, c0}, {1.0f, c1}};
  Microsoft::WRL::ComPtr<ID2D1GradientStopCollection> col;
  if (FAILED(d2d_ctx_->CreateGradientStopCollection(gs, 2, &col))) return;
  Microsoft::WRL::ComPtr<ID2D1LinearGradientBrush> lg;
  if (FAILED(d2d_ctx_->CreateLinearGradientBrush(
          D2D1::LinearGradientBrushProperties(D2D1::Point2F(r.left, r.top), D2D1::Point2F(r.right, r.bottom)),
          col.Get(), &lg))) return;
  if (radius > 0.0f) d2d_ctx_->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), lg.Get());
  else d2d_ctx_->FillRectangle(r, lg.Get());
}

void Renderer::stroke_dashed_round(const D2D1_RECT_F& r, float radius, const D2D1_COLOR_F& c, float width) {
  Microsoft::WRL::ComPtr<ID2D1StrokeStyle> ds;
  float dashes[] = {3.0f, 2.5f};
  D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(
      D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND,
      10.0f, D2D1_DASH_STYLE_CUSTOM, 0.0f);
  d2d_factory_->CreateStrokeStyle(&sp, dashes, 2, &ds);
  brush_->SetColor(c);
  d2d_ctx_->DrawRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush_.Get(), width, ds.Get());
}

void Renderer::draw_stage_comic(float cx, float cy, float max_w, bool connecting, float anim_time) {
  // Exact Direct2D vector translation of Comic.tsx:
  // "waiting-for-host" (SceneWaiting) and "signal-connecting" (SceneSignal), viewBox 320x96.
  float w = std::clamp(max_w, 160.0f, 320.0f);
  float s = w / 320.0f;
  float h = 96.0f * s;
  float ox = cx - w * 0.5f;
  float oy = cy - h * 0.5f;
  auto pt = [&](float x, float y) { return D2D1::Point2F(ox + x * s, oy + y * s); };
  auto rc = [&](float x, float y, float rw, float rh) {
    return D2D1::RectF(ox + x * s, oy + y * s, ox + (x + rw) * s, oy + (y + rh) * s);
  };

  Microsoft::WRL::ComPtr<ID2D1StrokeStyle> round_st;
  D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(
      D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
  d2d_factory_->CreateStrokeStyle(&sp, nullptr, 0, &round_st);

  // Outer panel frame: x=4 y=4 w=312 h=88 rx=14, fill #0d1526, stroke #48597a (2.5)
  D2D1_COLOR_F border_col = connecting ? hex(0x3478E5) : hex(0x48597A);
  fill_round(rc(4, 4, 312, 88), 14.0f * s, hex(0x0D1526));
  stroke_round(rc(4, 4, 312, 88), 14.0f * s, border_col, std::max(1.5f, 2.5f * s));

  if (!connecting) {
    // SceneWaiting ("waiting-for-host")
    // Floor line x=24..296 y=76
    brush_->SetColor(hex(0x48597A));
    d2d_ctx_->DrawLine(pt(24, 76), pt(296, 76), brush_.Get(), 2.5f * s, round_st.Get());

    // Mini green Pawn at x=69 yb=76 s=11 (scale = 11/16 = 0.6875) gazing right (+2)
    float ps = (11.0f / 16.0f) * s;
    float px = ox + 69.0f * s - 24.0f * ps;
    float py = oy + 76.0f * s - 50.0f * ps;
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> body;
    if (SUCCEEDED(d2d_factory_->CreatePathGeometry(&body))) {
      Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
      if (SUCCEEDED(body->Open(&sink))) {
        sink->BeginFigure(D2D1::Point2F(px + 10.0f * ps, py + 47.0f * ps), D2D1_FIGURE_BEGIN_FILLED);
        sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(px + 10.0f * ps, py + 34.0f * ps),
                                            D2D1::Point2F(px + 15.0f * ps, py + 27.0f * ps),
                                            D2D1::Point2F(px + 24.0f * ps, py + 27.0f * ps)));
        sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(px + 33.0f * ps, py + 27.0f * ps),
                                            D2D1::Point2F(px + 38.0f * ps, py + 34.0f * ps),
                                            D2D1::Point2F(px + 38.0f * ps, py + 47.0f * ps)));
        sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(D2D1::Point2F(px + 38.0f * ps, py + 50.0f * ps), D2D1::Point2F(px + 35.0f * ps, py + 50.0f * ps)));
        sink->AddLine(D2D1::Point2F(px + 13.0f * ps, py + 50.0f * ps));
        sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(D2D1::Point2F(px + 10.0f * ps, py + 50.0f * ps), D2D1::Point2F(px + 10.0f * ps, py + 47.0f * ps)));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        sink->Close();
        brush_->SetColor(hex(0x2FA66A));
        d2d_ctx_->FillGeometry(body.Get(), brush_.Get());
      }
    }
    draw_circle(px + 24.0f * ps, py + 14.0f * ps, 8.0f * ps, hex(0x2FA66A));
    // Occasional gentle blink
    float bp = std::fmod(anim_time, 3.8f) / 3.8f;
    float esy = (bp > 0.52f && bp < 0.56f) ? (1.0f - 0.82f * std::sin((bp - 0.52f) / 0.04f * 3.14159265f)) : 1.0f;
    brush_->SetColor(hex(0x263B43));
    d2d_ctx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(px + 23.2f * ps, py + 14.1f * ps), 1.15f * ps, 1.55f * ps * esy), brush_.Get());
    d2d_ctx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(px + 28.8f * ps, py + 14.1f * ps), 1.15f * ps, 1.55f * ps * esy), brush_.Get());

    // MiniTv at x=206 y=28 w=64 h=42
    brush_->SetColor(hex(0x57697F));
    d2d_ctx_->DrawLine(pt(230.3f, 23.0f), pt(238.0f, 28.0f), brush_.Get(), 2.0f * s, round_st.Get());
    d2d_ctx_->DrawLine(pt(238.0f, 28.0f), pt(245.7f, 23.0f), brush_.Get(), 2.0f * s, round_st.Get());
    d2d_ctx_->DrawLine(pt(222.0f, 70.0f), pt(218.0f, 74.0f), brush_.Get(), 2.0f * s, round_st.Get());
    d2d_ctx_->DrawLine(pt(254.0f, 70.0f), pt(258.0f, 74.0f), brush_.Get(), 2.0f * s, round_st.Get());
    fill_round(rc(206, 28, 64, 42), 8.0f * s, hex(0x22303E));
    stroke_round(rc(206, 28, 64, 42), 8.0f * s, hex(0x57697F), 2.0f * s);
    fill_round(rc(210.5f, 32.6f, 55.0f, 27.7f), 4.0f * s, hex(0x16233C));

    // Crescent moon at (229, 48), rx=8.5 outer -> rx=6.2 inner, fill #f2e9c9 (matching SVG Moon)
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> moon;
    if (SUCCEEDED(d2d_factory_->CreatePathGeometry(&moon))) {
      Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
      if (SUCCEEDED(moon->Open(&sink))) {
        sink->BeginFigure(pt(229.0f, 39.5f), D2D1_FIGURE_BEGIN_FILLED);
        sink->AddArc(D2D1::ArcSegment(pt(229.0f, 56.5f), D2D1::SizeF(8.5f * s, 8.5f * s), 0.0f, D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        sink->AddArc(D2D1::ArcSegment(pt(229.0f, 39.5f), D2D1::SizeF(6.2f * s, 8.5f * s), 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        sink->Close();
        brush_->SetColor(hex(0xF2E9C9));
        d2d_ctx_->FillGeometry(moon.Get(), brush_.Get());
      }
    }

    // Animated floating Z's (3.2s cycle matching vlsWfZNear & vlsWfZFar)
    float zp = std::fmod(anim_time, 3.2f) / 3.2f;
    auto draw_z = [&](float x, float y, float zw, float zh, float alpha) {
      if (alpha <= 0.02f) return;
      brush_->SetColor(hex(0x8EA3B8, alpha));
      d2d_ctx_->DrawLine(pt(x, y), pt(x + zw, y), brush_.Get(), 2.3f * s, round_st.Get());
      d2d_ctx_->DrawLine(pt(x + zw, y), pt(x, y + zh), brush_.Get(), 2.3f * s, round_st.Get());
      d2d_ctx_->DrawLine(pt(x, y + zh), pt(x + zw, y + zh), brush_.Get(), 2.3f * s, round_st.Get());
    };
    float near_t = zp < 0.52f ? std::sin(zp / 0.52f * 3.14159265f) : 0.0f;
    draw_z(246.0f + 2.0f * near_t, 40.0f - 4.0f * near_t, 8.0f, 6.0f, 0.65f + 0.20f * near_t);
    float far_a = zp < 0.06f ? 0.0f : (zp < 0.18f ? (zp - 0.06f) / 0.12f * 0.75f : (zp < 0.48f ? 0.75f - (zp - 0.18f) / 0.30f * 0.20f : (zp < 0.76f ? 0.55f * (1.0f - (zp - 0.48f) / 0.28f) : 0.0f)));
    float far_dx = zp < 0.48f ? (-10.0f * (1.0f - std::clamp((zp - 0.06f) / 0.42f, 0.0f, 1.0f))) : (6.0f * std::clamp((zp - 0.48f) / 0.28f, 0.0f, 1.0f));
    float far_dy = zp < 0.48f ? (12.0f * (1.0f - std::clamp((zp - 0.06f) / 0.42f, 0.0f, 1.0f))) : (-8.0f * std::clamp((zp - 0.48f) / 0.28f, 0.0f, 1.0f));
    draw_z(258.0f + far_dx, 28.0f + far_dy, 9.0f, 7.0f, far_a);
    draw_z(273.0f + far_dx, 14.0f + far_dy, 10.0f, 8.0f, far_a);

    // Amber standby LED dot
    draw_circle(ox + 238.0f * s, oy + 76.0f * s, 3.5f * s, hex(0xD98E04));
  } else {
    // SceneSignal ("signal-connecting")
    // BrowserWindow x=24 y=23 w=96 h=50
    fill_round(rc(24, 23, 96, 50), 4.0f * s, hex(0x16233C));
    stroke_round(rc(24, 23, 96, 50), 4.0f * s, hex(0x8EA3B8), 2.0f * s);
    draw_line(ox + 24.0f * s, oy + 32.0f * s, ox + 120.0f * s, oy + 32.0f * s, hex(0x8EA3B8), 1.5f * s);
    draw_circle(ox + 37.0f * s, oy + 43.0f * s, 3.0f * s, hex(0x3478E5));
    brush_->SetColor(hex(0x8EA3B8));
    d2d_ctx_->DrawLine(pt(47, 43), pt(103, 43), brush_.Get(), 2.0f * s, round_st.Get());
    d2d_ctx_->DrawLine(pt(34, 55), pt(70, 55), brush_.Get(), 2.0f * s, round_st.Get());
    d2d_ctx_->DrawLine(pt(77, 55), pt(103, 55), brush_.Get(), 2.0f * s, round_st.Get());
    d2d_ctx_->DrawLine(pt(34, 64), pt(103, 64), brush_.Get(), 2.0f * s, round_st.Get());

    // ServerBox x=254 y=25 w=42 h=46
    fill_round(rc(254, 25, 42, 46), 3.0f * s, hex(0x0D1526));
    stroke_round(rc(254, 25, 42, 46), 3.0f * s, hex(0x8EA3B8), 2.0f * s);
    brush_->SetColor(hex(0x2FA66A));
    d2d_ctx_->DrawLine(pt(261, 39), pt(289, 39), brush_.Get(), 2.2f * s, round_st.Get());
    d2d_ctx_->DrawLine(pt(261, 54), pt(289, 54), brush_.Get(), 2.2f * s, round_st.Get());

    // Dashed signal line + end chevrons
    Microsoft::WRL::ComPtr<ID2D1StrokeStyle> dash_st;
    float dashes[] = {2.0f, 2.5f};
    D2D1_STROKE_STYLE_PROPERTIES dsp = D2D1::StrokeStyleProperties(
        D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND,
        10.0f, D2D1_DASH_STYLE_CUSTOM, 0.0f);
    d2d_factory_->CreateStrokeStyle(&dsp, dashes, 2, &dash_st);
    brush_->SetColor(hex(0x3478E5));
    d2d_ctx_->DrawLine(pt(130, 48), pt(244, 48), brush_.Get(), 2.2f * s, dash_st.Get());
    d2d_ctx_->DrawLine(pt(140, 42), pt(134, 48), brush_.Get(), 2.2f * s, round_st.Get());
    d2d_ctx_->DrawLine(pt(134, 48), pt(140, 54), brush_.Get(), 2.2f * s, round_st.Get());
    d2d_ctx_->DrawLine(pt(234, 42), pt(240, 48), brush_.Get(), 2.2f * s, round_st.Get());
    d2d_ctx_->DrawLine(pt(240, 48), pt(234, 54), brush_.Get(), 2.2f * s, round_st.Get());

    // Gliding envelope message
    float mp = std::fmod(anim_time, 2.4f) / 2.4f;
    float ma = mp < 0.1f ? (mp / 0.1f) : (mp < 0.72f ? 1.0f : std::max(0.0f, 1.0f - (mp - 0.72f) / 0.2f));
    float mx = 136.0f + 86.0f * std::clamp(mp / 0.75f, 0.0f, 1.0f);
    if (ma > 0.02f) {
      fill_round(rc(mx, 40, 16, 13), 2.0f * s, hex(0x0D1526, ma));
      stroke_round(rc(mx, 40, 16, 13), 2.0f * s, hex(0x82B1FF, ma), 1.8f * s);
      brush_->SetColor(hex(0x82B1FF, ma));
      d2d_ctx_->DrawLine(pt(mx + 1, 42), pt(mx + 8, 47), brush_.Get(), 1.5f * s, round_st.Get());
      d2d_ctx_->DrawLine(pt(mx + 8, 47), pt(mx + 15, 42), brush_.Get(), 1.5f * s, round_st.Get());
    }
  }
}

void Renderer::draw_tooltip(const D2D1_RECT_F& anchor, const std::string& text, float alpha, bool below, const Theme& t) {
  if (text.empty() || alpha <= 0.02f) return;
  float pad_x = 12.0f, pad_y = 7.0f;
  float tw = std::min(260.0f, measure_text_width(text, 12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD));
  float box_w = tw + pad_x * 2.0f;
  float box_h = 20.0f + pad_y * 2.0f;
  float acx = (anchor.left + anchor.right) * 0.5f;
  float bx = std::clamp(acx - box_w * 0.5f, 10.0f, std::max(10.0f, width_dip_ - box_w - 10.0f));
  float slide = (1.0f - alpha) * (below ? -4.0f : 4.0f);
  float by = below ? (anchor.bottom + 9.0f + slide) : (anchor.top - box_h - 9.0f + slide);
  if (!below && by < 8.0f) {
    below = true;
    by = anchor.bottom + 9.0f - slide;
  }
  D2D1_RECT_F box{bx, by, bx + box_w, by + box_h};
  D2D1_COLOR_F bg{t.paper.r, t.paper.g, t.paper.b, alpha};
  D2D1_COLOR_F edge{t.ink.r, t.ink.g, t.ink.b, alpha};
  D2D1_COLOR_F fg{t.ink.r, t.ink.g, t.ink.b, alpha};

  draw_shadow_round(box, 12.0f, 0.16f * alpha);
  fill_round(box, 12.0f, bg);
  stroke_round(box, 12.0f, edge, 2.2f);

  // Rotated diamond caret pointing toward anchor center
  float caret_x = std::clamp(acx, box.left + 16.0f, box.right - 16.0f);
  float caret_y = below ? box.top : box.bottom;
  float cs = 5.5f;
  Microsoft::WRL::ComPtr<ID2D1PathGeometry> tri;
  if (SUCCEEDED(d2d_factory_->CreatePathGeometry(&tri))) {
    Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
    if (SUCCEEDED(tri->Open(&sink))) {
      if (below) {
        sink->BeginFigure(D2D1::Point2F(caret_x - cs, caret_y + 1.0f), D2D1_FIGURE_BEGIN_FILLED);
        sink->AddLine(D2D1::Point2F(caret_x, caret_y - cs));
        sink->AddLine(D2D1::Point2F(caret_x + cs, caret_y + 1.0f));
      } else {
        sink->BeginFigure(D2D1::Point2F(caret_x - cs, caret_y - 1.0f), D2D1_FIGURE_BEGIN_FILLED);
        sink->AddLine(D2D1::Point2F(caret_x, caret_y + cs));
        sink->AddLine(D2D1::Point2F(caret_x + cs, caret_y - 1.0f));
      }
      sink->EndFigure(D2D1_FIGURE_END_CLOSED);
      sink->Close();
      brush_->SetColor(bg);
      d2d_ctx_->FillGeometry(tri.Get(), brush_.Get());
    }
  }
  if (below) {
    draw_line(caret_x - cs, caret_y, caret_x, caret_y - cs, edge, 2.2f);
    draw_line(caret_x, caret_y - cs, caret_x + cs, caret_y, edge, 2.2f);
  } else {
    draw_line(caret_x - cs, caret_y, caret_x, caret_y + cs, edge, 2.2f);
    draw_line(caret_x, caret_y + cs, caret_x + cs, caret_y, edge, 2.2f);
  }

  draw_text(text, D2D1::RectF(box.left + pad_x, box.top, box.right - pad_x, box.bottom), fg, 12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Center);
}

void Renderer::draw_tv_bezel(const D2D1_RECT_F& outer, const D2D1_RECT_F& screen, const Theme& t, bool live, bool connecting, float anim_time) {
  // Exact match to .lr-tv in styles.css:
  // border: 3px solid var(--frame); border-radius: 26px 26px 20px 20px;
  // background: linear-gradient(155deg, #3e4b5b, var(--frame) 75%);
  D2D1_COLOR_F frame = t.dark ? hex(0x1D2633) : hex(0x283445);
  D2D1_COLOR_F highlight = hex(0x3E4B5B);
  draw_shadow_round(outer, 24.0f, t.dark ? 0.48f : 0.24f);
  fill_round(D2D1::RectF(outer.left, outer.top + 2.0f, outer.right, outer.bottom + 2.0f), 24.0f, t.surface_shade);

  D2D1_GRADIENT_STOP gs[2] = {{0.0f, highlight}, {0.75f, frame}};
  Microsoft::WRL::ComPtr<ID2D1GradientStopCollection> col;
  if (SUCCEEDED(d2d_ctx_->CreateGradientStopCollection(gs, 2, &col))) {
    Microsoft::WRL::ComPtr<ID2D1LinearGradientBrush> lg;
    if (SUCCEEDED(d2d_ctx_->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(D2D1::Point2F(outer.left, outer.top), D2D1::Point2F(outer.right, outer.bottom)),
            col.Get(), &lg))) {
      d2d_ctx_->FillRoundedRectangle(D2D1::RoundedRect(outer, 24.0f, 24.0f), lg.Get());
    }
  } else {
    fill_round(outer, 24.0f, frame);
  }
  stroke_round(outer, 24.0f, frame, 3.0f);
  // Subtle inner top rim highlight: inset 0 1px 0 rgb(255 255 255 / .16)
  draw_line(outer.left + 26.0f, outer.top + 1.5f, outer.right - 26.0f, outer.top + 1.5f, hex(0xFFFFFF, 0.16f), 1.0f);

  // Screen recess
  fill_round(screen, 12.0f, t.stage);

  // Chin status LED lamp (.sw-tv-lamp) with soft breathing halo when live
  float lx = (outer.left + outer.right) * 0.5f;
  float ly = (screen.bottom + outer.bottom) * 0.5f;
  D2D1_COLOR_F lamp = live ? t.live : (connecting ? t.warn : t.warn);
  if (live) {
    float pulse = 0.20f + 0.12f * std::sin(anim_time * 2.2f);
    draw_circle(lx, ly, 7.5f, D2D1::ColorF(lamp.r, lamp.g, lamp.b, pulse));
  } else if (connecting) {
    float beat = 0.55f + 0.45f * std::sin(anim_time * 5.6f);
    lamp.a *= beat;
  }
  draw_circle(lx, ly, 3.5f, lamp);
}

bool Renderer::save_backbuffer_png(const std::wstring& path) {
  if (!swap_chain_ || !d3d_device_ || !d3d_context_) return false;
  flush_d2d();
  Microsoft::WRL::ComPtr<ID3D11Texture2D> back;
  if (FAILED(swap_chain_->GetBuffer(0, IID_PPV_ARGS(&back)))) return false;
  D3D11_TEXTURE2D_DESC desc{};
  back->GetDesc(&desc);
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  desc.MiscFlags = 0;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
  if (FAILED(d3d_device_->CreateTexture2D(&desc, nullptr, &staging))) return false;
  d3d_context_->CopyResource(staging.Get(), back.Get());
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (FAILED(d3d_context_->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;

  std::vector<uint8_t> pixels(static_cast<size_t>(desc.Width) * desc.Height * 4);
  for (UINT y = 0; y < desc.Height; ++y) {
    std::memcpy(pixels.data() + static_cast<size_t>(y) * desc.Width * 4,
                static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch,
                static_cast<size_t>(desc.Width) * 4);
  }
  d3d_context_->Unmap(staging.Get(), 0);

  Microsoft::WRL::ComPtr<IWICImagingFactory> wic;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;
  Microsoft::WRL::ComPtr<IWICStream> stream;
  if (FAILED(wic->CreateStream(&stream))) return false;
  if (FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) return false;
  Microsoft::WRL::ComPtr<IWICBitmapEncoder> enc;
  if (FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc))) return false;
  if (FAILED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache))) return false;
  Microsoft::WRL::ComPtr<IWICBitmapFrameEncode> frame;
  if (FAILED(enc->CreateNewFrame(&frame, nullptr))) return false;
  if (FAILED(frame->Initialize(nullptr))) return false;
  if (FAILED(frame->SetSize(desc.Width, desc.Height))) return false;
  WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
  if (FAILED(frame->SetPixelFormat(&fmt))) return false;
  if (FAILED(frame->WritePixels(desc.Height, desc.Width * 4, static_cast<UINT>(pixels.size()), pixels.data()))) return false;
  if (FAILED(frame->Commit())) return false;
  if (FAILED(enc->Commit())) return false;
  return true;
}

void Renderer::draw_couch_bench(float x, float y, float w, float h, bool dark) {
  // Warm living-room couch translated directly from Couch.tsx SVG paths
  float s = h / 108.0f;
  D2D1_COLOR_F couch = hex(0xE9AD63);
  D2D1_COLOR_F couch_dark = hex(0xCD8845);
  D2D1_COLOR_F leg = dark ? hex(0x1D2633) : hex(0x283445);
  // Legs
  draw_line(x + 38.0f * s, y + 96.0f * s, x + 38.0f * s, y + 105.0f * s, leg, 6.0f * s);
  draw_line(x + w - 38.0f * s, y + 96.0f * s, x + w - 38.0f * s, y + 105.0f * s, leg, 6.0f * s);
  // Back frame
  fill_round(D2D1::RectF(x + 18.0f * s, y + 32.0f * s, x + w - 18.0f * s, y + 97.0f * s), 22.0f * s, couch_dark);
  // Back cushion
  fill_round(D2D1::RectF(x + 28.0f * s, y + 24.0f * s, x + w - 28.0f * s, y + 84.0f * s), 21.0f * s, couch);
  // Seat cushion
  fill_round(D2D1::RectF(x + 28.0f * s, y + 74.0f * s, x + w - 28.0f * s, y + 99.0f * s), 10.0f * s, couch);
  // Cushion seams
  float cw = w - 56.0f * s;
  draw_line(x + 28.0f * s + cw / 3.0f, y + 78.0f * s, x + 28.0f * s + cw / 3.0f, y + 94.0f * s, couch_dark, 2.0f * s);
  draw_line(x + 28.0f * s + cw * 2.0f / 3.0f, y + 78.0f * s, x + 28.0f * s + cw * 2.0f / 3.0f, y + 94.0f * s, couch_dark, 2.0f * s);
  // Armrests
  fill_round(D2D1::RectF(x + 14.0f * s, y + 59.0f * s, x + 39.0f * s, y + 98.0f * s), 12.0f * s, couch_dark);
  fill_round(D2D1::RectF(x + w - 39.0f * s, y + 59.0f * s, x + w - 14.0f * s, y + 98.0f * s), 12.0f * s, couch_dark);
}

void Renderer::draw_pawn(float cx, float cy, const D2D1_COLOR_F& color, bool is_host, bool is_you, float lift, uint32_t seed, float anim_time) {
  // Exact A-silhouette pawn character from Pawn.tsx (viewBox 48x56) + HostMark.tsx crown + pawn.css living idle motion
  float oy = cy - 28.0f + lift;
  float ox = cx - 24.0f;
  D2D1_COLOR_F person_ink = hex(0x263B43);

  // Deterministic per-participant idle cycle (matching pawn.css lr-person-lean & lr-person-eyes)
  float dur = 7.2f + static_cast<float>(seed % 5) * 1.15f;
  float phase = std::fmod(anim_time + static_cast<float>(seed % 11) * 0.73f, dur) / dur;

  // Gentle body lean around base (24, 48): 36%..43% of cycle
  float lean_dir = (seed & 1) ? 1.0f : -1.0f;
  float lean_deg = 0.0f;
  if (phase >= 0.36f && phase <= 0.43f) {
    float lt = (phase - 0.36f) / 0.07f;
    lean_deg = lean_dir * 3.2f * std::sin(lt * 3.14159265f);
  }

  // Eye blink & subtle glance (matching pawn.css lr-person-eyes)
  float eye_sy = 1.0f;
  if ((phase >= 0.030f && phase <= 0.038f) || (phase >= 0.470f && phase <= 0.478f)) {
    float bt = (phase < 0.1f ? (phase - 0.030f) : (phase - 0.470f)) / 0.008f;
    eye_sy = 1.0f - 0.86f * std::sin(bt * 3.14159265f);
  }
  float eye_dx = 0.0f, eye_dy = 0.0f;
  if (phase >= 0.12f && phase <= 0.16f) {
    float gt = std::sin(((phase - 0.12f) / 0.04f) * 3.14159265f);
    eye_dx = ((seed & 2) ? 1.3f : -1.3f) * gt;
    eye_dy = ((seed & 4) ? -0.6f : 0.4f) * gt;
  } else if (phase >= 0.61f && phase <= 0.67f) {
    float gt = (phase - 0.61f) / 0.06f;
    eye_dx = -1.5f * std::sin(gt * 3.14159265f * 2.0f);
  }

  D2D1_MATRIX_3X2_F saved_xf;
  d2d_ctx_->GetTransform(&saved_xf);
  if (std::fabs(lean_deg) > 0.05f) {
    d2d_ctx_->SetTransform(D2D1::Matrix3x2F::Rotation(lean_deg, D2D1::Point2F(ox + 24.0f, oy + 48.0f)) * saved_xf);
  }

  // Exact body path: M10 47c0-13 5-20 14-20s14 7 14 20q0 3-3 3H13q-3 0-3-3Z
  Microsoft::WRL::ComPtr<ID2D1PathGeometry> body;
  if (SUCCEEDED(d2d_factory_->CreatePathGeometry(&body))) {
    Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
    if (SUCCEEDED(body->Open(&sink))) {
      sink->BeginFigure(D2D1::Point2F(ox + 10.0f, oy + 47.0f), D2D1_FIGURE_BEGIN_FILLED);
      sink->AddBezier(D2D1::BezierSegment(
          D2D1::Point2F(ox + 10.0f, oy + 34.0f),
          D2D1::Point2F(ox + 15.0f, oy + 27.0f),
          D2D1::Point2F(ox + 24.0f, oy + 27.0f)));
      sink->AddBezier(D2D1::BezierSegment(
          D2D1::Point2F(ox + 33.0f, oy + 27.0f),
          D2D1::Point2F(ox + 38.0f, oy + 34.0f),
          D2D1::Point2F(ox + 38.0f, oy + 47.0f)));
      sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(D2D1::Point2F(ox + 38.0f, oy + 50.0f), D2D1::Point2F(ox + 35.0f, oy + 50.0f)));
      sink->AddLine(D2D1::Point2F(ox + 13.0f, oy + 50.0f));
      sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(D2D1::Point2F(ox + 10.0f, oy + 50.0f), D2D1::Point2F(ox + 10.0f, oy + 47.0f)));
      sink->EndFigure(D2D1_FIGURE_END_CLOSED);
      sink->Close();
      brush_->SetColor(color);
      d2d_ctx_->FillGeometry(body.Get(), brush_.Get());
    }
  }
  // Head circle cx=24 cy=14 r=8
  draw_circle(ox + 24.0f, oy + 14.0f, 8.0f, color);
  // Eyes: rx=1.15 ry=1.55 with blink & gaze
  brush_->SetColor(person_ink);
  d2d_ctx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(ox + 21.2f + eye_dx, oy + 14.1f + eye_dy), 1.15f, 1.55f * eye_sy), brush_.Get());
  d2d_ctx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(ox + 26.8f + eye_dx, oy + 14.1f + eye_dy), 1.15f, 1.55f * eye_sy), brush_.Get());
  // HostMark crown (#f7d861 fill, #705025 stroke, #b58a2f base line)
  if (is_host) {
    float kx = ox + 18.0f, ky = oy + 0.0f;
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> crown;
    if (SUCCEEDED(d2d_factory_->CreatePathGeometry(&crown))) {
      Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
      if (SUCCEEDED(crown->Open(&sink))) {
        sink->BeginFigure(D2D1::Point2F(kx + 1.2f, ky + 6.3f), D2D1_FIGURE_BEGIN_FILLED);
        sink->AddLine(D2D1::Point2F(kx + 0.0f, ky + 2.6f));
        sink->AddLine(D2D1::Point2F(kx + 3.0f, ky + 3.6f));
        sink->AddLine(D2D1::Point2F(kx + 6.0f, ky + 1.0f));
        sink->AddLine(D2D1::Point2F(kx + 9.0f, ky + 3.6f));
        sink->AddLine(D2D1::Point2F(kx + 12.0f, ky + 2.6f));
        sink->AddLine(D2D1::Point2F(kx + 10.8f, ky + 6.3f));
        sink->AddLine(D2D1::Point2F(kx + 9.6f, ky + 7.2f));
        sink->AddLine(D2D1::Point2F(kx + 2.4f, ky + 7.2f));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        sink->Close();
        brush_->SetColor(hex(0xF7D861));
        d2d_ctx_->FillGeometry(crown.Get(), brush_.Get());
        brush_->SetColor(hex(0x705025));
        d2d_ctx_->DrawGeometry(crown.Get(), brush_.Get(), 1.0f);
      }
    }
    draw_line(kx + 2.1f, ky + 6.5f, kx + 9.9f, ky + 6.5f, hex(0xB58A2F), 1.0f);
  }
  if (std::fabs(lean_deg) > 0.05f) {
    d2d_ctx_->SetTransform(saved_xf);
  }
  // Exact .lr-pawn.is-you::after green downward pointer triangle above head (clean gap above crown)
  if (is_you) {
    float ty = oy - (is_host ? 15.0f : 10.0f);
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> tri;
    if (SUCCEEDED(d2d_factory_->CreatePathGeometry(&tri))) {
      Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
      if (SUCCEEDED(tri->Open(&sink))) {
        sink->BeginFigure(D2D1::Point2F(cx - 6.5f, ty), D2D1_FIGURE_BEGIN_FILLED);
        sink->AddLine(D2D1::Point2F(cx + 6.5f, ty));
        sink->AddLine(D2D1::Point2F(cx, ty + 10.0f));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        sink->Close();
        brush_->SetColor(hex(0x2FA66A));
        d2d_ctx_->FillGeometry(tri.Get(), brush_.Get());
      }
    }
  }
}

void Renderer::draw_quality_tile_glyph(float cx, float cy, int lines, bool high_fps, const D2D1_COLOR_F& color) {
  // Exact translation of QualityTileGlyph.tsx (viewBox 28x38)
  float ox = cx - 14.0f;
  float oy = cy - 19.0f;
  Microsoft::WRL::ComPtr<ID2D1StrokeStyle> style;
  D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(
      D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
  d2d_factory_->CreateStrokeStyle(&sp, nullptr, 0, &style);
  brush_->SetColor(color);
  d2d_ctx_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(ox + 2.0f, oy + 3.0f, ox + 26.0f, oy + 29.0f), 4.0f, 4.0f), brush_.Get(), 2.1f, style.Get());
  for (int i = 0; i < lines; ++i) {
    float ly = oy + 10.0f + i * 5.0f;
    d2d_ctx_->DrawLine(D2D1::Point2F(ox + 6.0f, ly), D2D1::Point2F(ox + 22.0f, ly), brush_.Get(), 1.6f, style.Get());
  }
  if (high_fps) {
    d2d_ctx_->DrawLine(D2D1::Point2F(ox + 7.0f, oy + 33.5f), D2D1::Point2F(ox + 11.0f, oy + 33.5f), brush_.Get(), 1.6f, style.Get());
    d2d_ctx_->DrawLine(D2D1::Point2F(ox + 14.0f, oy + 33.5f), D2D1::Point2F(ox + 21.0f, oy + 33.5f), brush_.Get(), 1.6f, style.Get());
    d2d_ctx_->DrawLine(D2D1::Point2F(ox + 18.0f, oy + 31.3f), D2D1::Point2F(ox + 21.0f, oy + 33.5f), brush_.Get(), 1.6f, style.Get());
    d2d_ctx_->DrawLine(D2D1::Point2F(ox + 21.0f, oy + 33.5f), D2D1::Point2F(ox + 18.0f, oy + 35.7f), brush_.Get(), 1.6f, style.Get());
  }
}

void Renderer::draw_icon(Icon icon, float cx, float cy, float size, const D2D1_COLOR_F& color, float stroke, float spin_rad) {
  if (icon == Icon::None) return;
  float s = size / 24.0f;
  auto pt = [&](float x, float y) { return D2D1::Point2F(cx + (x - 12.0f) * s, cy + (y - 12.0f) * s); };
  brush_->SetColor(color);
  Microsoft::WRL::ComPtr<ID2D1StrokeStyle> style;
  D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(
      D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
  d2d_factory_->CreateStrokeStyle(&sp, nullptr, 0, &style);
  auto line = [&](float x1, float y1, float x2, float y2) {
    d2d_ctx_->DrawLine(pt(x1, y1), pt(x2, y2), brush_.Get(), stroke, style.Get());
  };
  auto rrect = [&](float x, float y, float w, float h, float r) {
    d2d_ctx_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx + (x - 12) * s, cy + (y - 12) * s, cx + (x + w - 12) * s, cy + (y + h - 12) * s), r * s, r * s), brush_.Get(), stroke, style.Get());
  };
  auto circ = [&](float x, float y, float r) {
    d2d_ctx_->DrawEllipse(D2D1::Ellipse(pt(x, y), r * s, r * s), brush_.Get(), stroke, style.Get());
  };

  switch (icon) {
    case Icon::ArrowRight: line(4, 12, 20, 12); line(13.5f, 5.5f, 20, 12); line(13.5f, 18.5f, 20, 12); break;
    case Icon::ArrowLeft: line(20, 12, 4, 12); line(10.5f, 5.5f, 4, 12); line(10.5f, 18.5f, 4, 12); break;
    case Icon::ChevronLeft: line(15, 6, 9, 12); line(9, 12, 15, 18); break;
    case Icon::ChevronDown: {
      D2D1_MATRIX_3X2_F saved_xf;
      d2d_ctx_->GetTransform(&saved_xf);
      if (std::fabs(spin_rad) > 0.001f) {
        d2d_ctx_->SetTransform(D2D1::Matrix3x2F::Rotation(spin_rad * 57.2957795f, D2D1::Point2F(cx, cy)) * saved_xf);
      }
      line(6, 9, 12, 15);
      line(12, 15, 18, 9);
      if (std::fabs(spin_rad) > 0.001f) {
        d2d_ctx_->SetTransform(saved_xf);
      }
      break;
    }
    case Icon::Plus: line(12, 5, 12, 19); line(5, 12, 19, 12); break;
    case Icon::Close: line(6, 6, 18, 18); line(18, 6, 6, 18); break;
    case Icon::Check: line(5, 12.5f, 10, 17.5f); line(10, 17.5f, 19, 7); break;
    case Icon::Refresh: {
      // Exact two-arc refresh arrows matching icons.tsx
      Microsoft::WRL::ComPtr<ID2D1PathGeometry> g;
      if (SUCCEEDED(d2d_factory_->CreatePathGeometry(&g))) {
        Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(g->Open(&sink))) {
          sink->BeginFigure(pt(3.5f, 11.5f), D2D1_FIGURE_BEGIN_HOLLOW);
          sink->AddArc(D2D1::ArcSegment(pt(20.0f, 8.2f), D2D1::SizeF(8.5f * s, 8.5f * s), 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
          sink->EndFigure(D2D1_FIGURE_END_OPEN);
          sink->BeginFigure(pt(20.5f, 12.5f), D2D1_FIGURE_BEGIN_HOLLOW);
          sink->AddArc(D2D1::ArcSegment(pt(4.0f, 15.8f), D2D1::SizeF(8.5f * s, 8.5f * s), 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
          sink->EndFigure(D2D1_FIGURE_END_OPEN);
          sink->Close();
          d2d_ctx_->DrawGeometry(g.Get(), brush_.Get(), stroke, style.Get());
        }
      }
      line(20.5f, 3.5f, 20.5f, 8.3f); line(15.7f, 8.3f, 20.5f, 8.3f);
      line(3.5f, 20.5f, 3.5f, 15.7f); line(3.5f, 15.7f, 8.3f, 15.7f);
      break;
    }
    case Icon::Link: {
      // Exact rounded chain links from icons.tsx
      D2D1_MATRIX_3X2_F saved_xf;
      d2d_ctx_->GetTransform(&saved_xf);
      d2d_ctx_->SetTransform(D2D1::Matrix3x2F::Rotation(-45.0f, D2D1::Point2F(cx, cy)) * saved_xf);
      rrect(2.5f, 8.5f, 10.5f, 7.0f, 3.5f);
      rrect(11.0f, 8.5f, 10.5f, 7.0f, 3.5f);
      d2d_ctx_->SetTransform(saved_xf);
      break;
    }
    case Icon::User: {
      circ(12, 8.2f, 3.8f);
      Microsoft::WRL::ComPtr<ID2D1PathGeometry> g;
      if (SUCCEEDED(d2d_factory_->CreatePathGeometry(&g))) {
        Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(g->Open(&sink))) {
          sink->BeginFigure(pt(4.5f, 20.0f), D2D1_FIGURE_BEGIN_HOLLOW);
          sink->AddBezier(D2D1::BezierSegment(pt(5.5f, 15.5f), pt(8.5f, 14.5f), pt(12.0f, 14.5f)));
          sink->AddBezier(D2D1::BezierSegment(pt(15.5f, 14.5f), pt(18.5f, 15.5f), pt(19.5f, 20.0f)));
          sink->EndFigure(D2D1_FIGURE_END_OPEN);
          sink->Close();
          d2d_ctx_->DrawGeometry(g.Get(), brush_.Get(), stroke, style.Get());
        }
      }
      break;
    }
    case Icon::Users: {
      // Exact smooth curved shoulders from icons.tsx
      circ(9.0f, 8.0f, 3.5f);
      circ(17.0f, 9.0f, 2.5f);
      Microsoft::WRL::ComPtr<ID2D1PathGeometry> g;
      if (SUCCEEDED(d2d_factory_->CreatePathGeometry(&g))) {
        Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(g->Open(&sink))) {
          sink->BeginFigure(pt(2.5f, 20.0f), D2D1_FIGURE_BEGIN_HOLLOW);
          sink->AddBezier(D2D1::BezierSegment(pt(3.3f, 16.8f), pt(5.9f, 15.0f), pt(9.0f, 15.0f)));
          sink->AddBezier(D2D1::BezierSegment(pt(12.1f, 15.0f), pt(14.7f, 16.8f), pt(15.5f, 20.0f)));
          sink->EndFigure(D2D1_FIGURE_END_OPEN);
          sink->BeginFigure(pt(16.2f, 15.2f), D2D1_FIGURE_BEGIN_HOLLOW);
          sink->AddBezier(D2D1::BezierSegment(pt(18.7f, 15.6f), pt(20.8f, 17.0f), pt(21.5f, 20.0f)));
          sink->EndFigure(D2D1_FIGURE_END_OPEN);
          sink->Close();
          d2d_ctx_->DrawGeometry(g.Get(), brush_.Get(), stroke, style.Get());
        }
      }
      break;
    }
    case Icon::Lock: {
      rrect(4, 11, 16, 10, 2);
      Microsoft::WRL::ComPtr<ID2D1PathGeometry> g;
      if (SUCCEEDED(d2d_factory_->CreatePathGeometry(&g))) {
        Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(g->Open(&sink))) {
          sink->BeginFigure(pt(8, 11), D2D1_FIGURE_BEGIN_HOLLOW);
          sink->AddLine(pt(8, 7));
          sink->AddArc(D2D1::ArcSegment(pt(16, 7), D2D1::SizeF(4 * s, 4 * s), 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
          sink->AddLine(pt(16, 11));
          sink->EndFigure(D2D1_FIGURE_END_OPEN);
          sink->Close();
          d2d_ctx_->DrawGeometry(g.Get(), brush_.Get(), stroke, style.Get());
        }
      }
      break;
    }
    case Icon::Alert: {
      Microsoft::WRL::ComPtr<ID2D1PathGeometry> g;
      if (SUCCEEDED(d2d_factory_->CreatePathGeometry(&g))) {
        Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(g->Open(&sink))) {
          sink->BeginFigure(pt(12.0f, 3.5f), D2D1_FIGURE_BEGIN_HOLLOW);
          sink->AddLine(pt(21.0f, 19.5f));
          sink->AddLine(pt(3.0f, 19.5f));
          sink->EndFigure(D2D1_FIGURE_END_CLOSED);
          sink->Close();
          d2d_ctx_->DrawGeometry(g.Get(), brush_.Get(), stroke, style.Get());
        }
      }
      line(12, 10, 12, 14.5f);
      d2d_ctx_->FillEllipse(D2D1::Ellipse(pt(12, 17.4f), 1.1f * s, 1.1f * s), brush_.Get());
      break;
    }
    case Icon::Tv:
      rrect(2, 5, 20, 14, 2);
      line(8, 2, 12, 5);
      line(12, 5, 16, 2);
      break;
    case Icon::RoomTv: {
      // Exact RoomGlyph from src/app.tsx: TV outline + filled play triangle inside screen
      rrect(2, 5, 20, 14, 2);
      line(8, 2, 12, 5);
      line(12, 5, 16, 2);
      Microsoft::WRL::ComPtr<ID2D1PathGeometry> play_tri;
      if (SUCCEEDED(d2d_factory_->CreatePathGeometry(&play_tri))) {
        Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(play_tri->Open(&sink))) {
          sink->BeginFigure(pt(10.0f, 9.5f), D2D1_FIGURE_BEGIN_FILLED);
          sink->AddLine(pt(10.0f, 14.5f));
          sink->AddLine(pt(14.5f, 12.0f));
          sink->EndFigure(D2D1_FIGURE_END_CLOSED);
          sink->Close();
          d2d_ctx_->FillGeometry(play_tri.Get(), brush_.Get());
        }
      }
      break;
    }
    case Icon::Display:
      rrect(2, 3, 20, 14, 2);
      line(12, 17, 12, 21);
      line(8, 21, 16, 21);
      break;
    case Icon::Window:
      rrect(2, 4, 20, 16, 2);
      line(2, 9, 22, 9);
      d2d_ctx_->FillEllipse(D2D1::Ellipse(pt(6, 6.5f), 0.9f * s, 0.9f * s), brush_.Get());
      d2d_ctx_->FillEllipse(D2D1::Ellipse(pt(9, 6.5f), 0.9f * s, 0.9f * s), brush_.Get());
      break;
    case Icon::Share:
      rrect(2, 4, 20, 13, 2);
      line(12, 17, 12, 10);
      line(9, 13, 12, 10);
      line(12, 10, 15, 13);
      line(8, 21, 16, 21);
      break;
    case Icon::SwitchSource:
      // Exact match to icons.tsx switchSource
      rrect(2, 4, 20, 14, 2);
      line(7, 9, 16, 9);
      line(13.5f, 6.5f, 16, 9); line(16, 9, 13.5f, 11.5f);
      line(17, 13, 8, 13);
      line(10.5f, 10.5f, 8, 13); line(8, 13, 10.5f, 15.5f);
      line(12, 18, 12, 22);
      line(8, 22, 16, 22);
      break;
    case Icon::Pip:
      // Exact match to icons.tsx pip
      rrect(2, 4, 20, 16, 2);
      rrect(12, 12, 7, 5, 1);
      line(6, 8, 9, 11);
      line(6, 11, 9, 11);
      line(9, 11, 9, 8);
      break;
    case Icon::Stop:
      d2d_ctx_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 5.5f * s, cy - 5.5f * s, cx + 5.5f * s, cy + 5.5f * s), 2 * s, 2 * s), brush_.Get());
      break;
    case Icon::Sliders:
      // Exact match to icons.tsx sliders: clean gaps through circles at (14,6), (8,12), (17,18)
      line(3, 6, 12, 6); line(16, 6, 21, 6); circ(14, 6, 2);
      line(3, 12, 6, 12); line(10, 12, 21, 12); circ(8, 12, 2);
      line(3, 18, 15, 18); line(19, 18, 21, 18); circ(17, 18, 2);
      break;
    case Icon::Gauge: {
      // Semicircle gauge arch + needle + baseline (exact match to icons.tsx)
      Microsoft::WRL::ComPtr<ID2D1PathGeometry> g;
      if (SUCCEEDED(d2d_factory_->CreatePathGeometry(&g))) {
        Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(g->Open(&sink))) {
          sink->BeginFigure(pt(4.0f, 14.5f), D2D1_FIGURE_BEGIN_HOLLOW);
          sink->AddArc(D2D1::ArcSegment(pt(20.0f, 14.5f), D2D1::SizeF(8.0f * s, 8.0f * s), 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
          sink->EndFigure(D2D1_FIGURE_END_OPEN);
          sink->Close();
          d2d_ctx_->DrawGeometry(g.Get(), brush_.Get(), stroke, style.Get());
        }
      }
      line(12.0f, 14.0f, 15.5f, 10.0f);
      line(3.5f, 17.5f, 20.5f, 17.5f);
      break;
    }
    case Icon::Pencil:
      line(5, 19, 16.5f, 7.5f);
      line(14, 5, 19, 10);
      line(5, 19, 9.5f, 18);
      line(5, 19, 6, 14.5f);
      break;
    case Icon::Play: {
      Microsoft::WRL::ComPtr<ID2D1PathGeometry> geo;
      if (SUCCEEDED(d2d_factory_->CreatePathGeometry(&geo))) {
        Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(geo->Open(&sink))) {
          sink->BeginFigure(pt(8, 6), D2D1_FIGURE_BEGIN_FILLED);
          sink->AddLine(pt(19, 12));
          sink->AddLine(pt(8, 18));
          sink->EndFigure(D2D1_FIGURE_END_CLOSED);
          sink->Close();
          d2d_ctx_->FillGeometry(geo.Get(), brush_.Get());
        }
      }
      break;
    }
    case Icon::Pause:
      d2d_ctx_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 5.5f * s, cy - 7.5f * s, cx - 1.5f * s, cy + 7.5f * s), 1.2f * s, 1.2f * s), brush_.Get());
      d2d_ctx_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx + 1.5f * s, cy - 7.5f * s, cx + 5.5f * s, cy + 7.5f * s), 1.2f * s, 1.2f * s), brush_.Get());
      break;
    case Icon::Speaker: {
      line(4, 9, 8, 9);
      line(8, 9, 13, 5);
      line(13, 5, 13, 19);
      line(13, 19, 8, 15);
      line(8, 15, 4, 15);
      line(4, 15, 4, 9);
      Microsoft::WRL::ComPtr<ID2D1PathGeometry> g;
      if (SUCCEEDED(d2d_factory_->CreatePathGeometry(&g))) {
        Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(g->Open(&sink))) {
          sink->BeginFigure(pt(16.0f, 9.0f), D2D1_FIGURE_BEGIN_HOLLOW);
          sink->AddArc(D2D1::ArcSegment(pt(16.0f, 15.0f), D2D1::SizeF(4.2f * s, 4.2f * s), 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
          sink->EndFigure(D2D1_FIGURE_END_OPEN);
          sink->BeginFigure(pt(18.5f, 6.5f), D2D1_FIGURE_BEGIN_HOLLOW);
          sink->AddArc(D2D1::ArcSegment(pt(18.5f, 17.5f), D2D1::SizeF(8.0f * s, 8.0f * s), 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
          sink->EndFigure(D2D1_FIGURE_END_OPEN);
          sink->Close();
          d2d_ctx_->DrawGeometry(g.Get(), brush_.Get(), stroke, style.Get());
        }
      }
      break;
    }
    case Icon::SpeakerOff:
      line(4, 9, 8, 9);
      line(8, 9, 13, 5);
      line(13, 5, 13, 19);
      line(13, 19, 8, 15);
      line(8, 15, 4, 15);
      line(4, 15, 4, 9);
      line(17, 9, 22, 15);
      line(22, 9, 17, 15);
      break;
    case Icon::Moon: {
      // Exact Lucide crescent moon: M20.2 14.2A8.5 8.5 0 1 1 9.8 3.8a7 7 0 1 0 10.4 10.4Z
      Microsoft::WRL::ComPtr<ID2D1PathGeometry> geo;
      if (SUCCEEDED(d2d_factory_->CreatePathGeometry(&geo))) {
        Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(geo->Open(&sink))) {
          sink->BeginFigure(pt(20.2f, 14.2f), D2D1_FIGURE_BEGIN_HOLLOW);
          sink->AddArc(D2D1::ArcSegment(pt(9.8f, 3.8f), D2D1::SizeF(8.5f * s, 8.5f * s), 0.0f,
                                        D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_LARGE));
          sink->AddArc(D2D1::ArcSegment(pt(20.2f, 14.2f), D2D1::SizeF(7.0f * s, 7.0f * s), 0.0f,
                                        D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
          sink->EndFigure(D2D1_FIGURE_END_CLOSED);
          sink->Close();
          d2d_ctx_->DrawGeometry(geo.Get(), brush_.Get(), stroke, style.Get());
        }
      }
      break;
    }
    case Icon::Sun:
      circ(12, 12, 4);
      line(12, 3, 12, 5.5f); line(12, 18.5f, 12, 21);
      line(3, 12, 5.5f, 12); line(18.5f, 12, 21, 12);
      line(5.6f, 5.6f, 7.4f, 7.4f); line(16.6f, 16.6f, 18.4f, 18.4f);
      line(18.4f, 5.6f, 16.6f, 7.4f); line(7.4f, 16.6f, 5.6f, 18.4f);
      break;
    case Icon::Help: {
      circ(12, 12, 9);
      Microsoft::WRL::ComPtr<ID2D1PathGeometry> qg;
      if (SUCCEEDED(d2d_factory_->CreatePathGeometry(&qg))) {
        Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(qg->Open(&sink))) {
          sink->BeginFigure(pt(9.5f, 8.7f), D2D1_FIGURE_BEGIN_HOLLOW);
          sink->AddArc(D2D1::ArcSegment(pt(14.5f, 8.8f), D2D1::SizeF(2.5f * s, 2.5f * s), 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
          sink->AddBezier(D2D1::BezierSegment(pt(14.5f, 10.6f), pt(12.0f, 10.8f), pt(12.0f, 12.6f)));
          sink->EndFigure(D2D1_FIGURE_END_OPEN);
          sink->Close();
          d2d_ctx_->DrawGeometry(qg.Get(), brush_.Get(), stroke, style.Get());
        }
      }
      d2d_ctx_->FillEllipse(D2D1::Ellipse(pt(12, 16.5f), 1.0f * s, 1.0f * s), brush_.Get());
      break;
    }
    case Icon::Expand:
      line(4, 9, 4, 4); line(4, 4, 9, 4);
      line(15, 4, 20, 4); line(20, 4, 20, 9);
      line(4, 15, 4, 20); line(4, 20, 9, 20);
      line(15, 20, 20, 20); line(20, 20, 20, 15);
      break;
    case Icon::Contract:
      line(9, 4, 9, 9); line(9, 9, 4, 9);
      line(15, 4, 15, 9); line(15, 9, 20, 9);
      line(9, 20, 9, 15); line(9, 15, 4, 15);
      line(15, 20, 15, 15); line(15, 15, 20, 15);
      break;
    case Icon::Theater:
      rrect(2, 4, 20, 16, 2);
      line(2, 8, 22, 8);
      line(2, 16, 22, 16);
      break;
    case Icon::TheaterExit:
      rrect(2, 4, 20, 16, 2);
      rrect(6, 8, 12, 8, 1);
      break;
    case Icon::Eye: {
      // Smooth curved almond eye matching icons.tsx
      Microsoft::WRL::ComPtr<ID2D1PathGeometry> g;
      if (SUCCEEDED(d2d_factory_->CreatePathGeometry(&g))) {
        Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(g->Open(&sink))) {
          sink->BeginFigure(pt(2.0f, 12.0f), D2D1_FIGURE_BEGIN_HOLLOW);
          sink->AddBezier(D2D1::BezierSegment(pt(5.5f, 5.0f), pt(18.5f, 5.0f), pt(22.0f, 12.0f)));
          sink->AddBezier(D2D1::BezierSegment(pt(18.5f, 19.0f), pt(5.5f, 19.0f), pt(2.0f, 12.0f)));
          sink->EndFigure(D2D1_FIGURE_END_CLOSED);
          sink->Close();
          d2d_ctx_->DrawGeometry(g.Get(), brush_.Get(), stroke, style.Get());
        }
      }
      circ(12, 12, 3.0f);
      break;
    }
    case Icon::Clock:
      circ(12, 12, 9.0f);
      line(12, 7, 12, 12.2f);
      line(12, 12.2f, 15.4f, 14.2f);
      break;
    case Icon::Couch: {
      // Exact couch glyph from icons.tsx
      rrect(5, 5, 14, 10, 3);
      rrect(1.5f, 11.5f, 3.5f, 7.5f, 1.7f);
      rrect(19.0f, 11.5f, 3.5f, 7.5f, 1.7f);
      line(5, 15, 19, 15);
      line(3.5f, 19, 20.5f, 19);
      line(6, 19, 6, 21.5f);
      line(18, 19, 18, 21.5f);
      break;
    }
    case Icon::FitContain:
      rrect(2, 3, 20, 18, 2);
      line(2, 7, 22, 7);
      line(2, 17, 22, 17);
      line(7, 12, 17, 12);
      break;
    case Icon::FitCover:
      rrect(2, 3, 20, 18, 2);
      line(7, 3, 7, 21);
      line(17, 3, 17, 21);
      line(10, 12, 14, 12);
      break;
    case Icon::FitFill:
      rrect(2, 3, 20, 18, 2);
      line(6, 12, 18, 12);
      line(9, 9, 6, 12); line(6, 12, 9, 15);
      line(15, 9, 18, 12); line(18, 12, 15, 15);
      break;
    case Icon::Loader: {
      // Smooth spinning 270-degree open arc matching icons.tsx loader
      D2D1_MATRIX_3X2_F saved_xf;
      d2d_ctx_->GetTransform(&saved_xf);
      d2d_ctx_->SetTransform(D2D1::Matrix3x2F::Rotation(spin_rad * 57.2957795f, D2D1::Point2F(cx, cy)) * saved_xf);
      Microsoft::WRL::ComPtr<ID2D1PathGeometry> g;
      if (SUCCEEDED(d2d_factory_->CreatePathGeometry(&g))) {
        Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(g->Open(&sink))) {
          sink->BeginFigure(pt(21.0f, 12.0f), D2D1_FIGURE_BEGIN_HOLLOW);
          sink->AddArc(D2D1::ArcSegment(pt(14.78f, 3.44f), D2D1::SizeF(9.0f * s, 9.0f * s), 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_LARGE));
          sink->EndFigure(D2D1_FIGURE_END_OPEN);
          sink->Close();
          d2d_ctx_->DrawGeometry(g.Get(), brush_.Get(), stroke, style.Get());
        }
      }
      d2d_ctx_->SetTransform(saved_xf);
      break;
    }
    case Icon::GitHub: {
      // Clean GitHub octocat silhouette (src/app.tsx GitHubMark)
      // Outer circle with cat ears & bottom notch
      d2d_ctx_->FillEllipse(D2D1::Ellipse(pt(12, 11.2f), 6.4f * s, 5.4f * s), brush_.Get());
      Microsoft::WRL::ComPtr<ID2D1PathGeometry> ears;
      if (SUCCEEDED(d2d_factory_->CreatePathGeometry(&ears))) {
        Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(ears->Open(&sink))) {
          sink->BeginFigure(pt(6.2f, 9.2f), D2D1_FIGURE_BEGIN_FILLED);
          sink->AddLine(pt(7.2f, 4.4f));
          sink->AddLine(pt(10.5f, 6.8f));
          sink->EndFigure(D2D1_FIGURE_END_CLOSED);
          sink->BeginFigure(pt(17.8f, 9.2f), D2D1_FIGURE_BEGIN_FILLED);
          sink->AddLine(pt(16.8f, 4.4f));
          sink->AddLine(pt(13.5f, 6.8f));
          sink->EndFigure(D2D1_FIGURE_END_CLOSED);
          // Torso & tail
          sink->BeginFigure(pt(9.0f, 15.8f), D2D1_FIGURE_BEGIN_FILLED);
          sink->AddLine(pt(15.0f, 15.8f));
          sink->AddLine(pt(15.2f, 20.5f));
          sink->AddLine(pt(8.8f, 20.5f));
          sink->EndFigure(D2D1_FIGURE_END_CLOSED);
          sink->Close();
          d2d_ctx_->FillGeometry(ears.Get(), brush_.Get());
        }
      }
      line(5.0f, 16.5f, 8.8f, 18.2f);
      break;
    }
    case Icon::Download:
      line(12, 4, 12, 15);
      line(7.5f, 10.5f, 12, 15);
      line(12, 15, 16.5f, 10.5f);
      line(5, 19.5f, 19, 19.5f);
      break;
    case Icon::Network:
      rrect(9, 2, 6, 6, 1.5f);
      rrect(2, 16, 6, 6, 1.5f);
      rrect(16, 16, 6, 6, 1.5f);
      line(12, 8, 12, 11.5f);
      line(12, 11.5f, 5.5f, 16);
      line(12, 11.5f, 18.5f, 16);
      break;
    case Icon::HeadphonesOff:
      rrect(3, 12, 5, 8.5f, 2);
      rrect(16, 12, 5, 8.5f, 2);
      line(3, 14, 5.5f, 7.5f);
      line(5.5f, 7.5f, 10.5f, 4);
      line(10.5f, 4, 15.5f, 4.8f);
      line(15.5f, 4.8f, 21, 12);
      line(3, 3, 21, 21);
      break;
    default: break;
  }
}

}  // namespace piik::ui
