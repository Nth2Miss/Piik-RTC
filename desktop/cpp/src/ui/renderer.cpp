#include "renderer.hpp"
#include <d3d11_4.h>
#include <d3dcompiler.h>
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
  hr = factory->CreateSwapChainForHwnd(d3d_device_.Get(), hwnd, &sd, nullptr, nullptr, &swap_chain_);
  if (FAILED(hr)) return false;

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
  Microsoft::WRL::ComPtr<ID3DBlob> vsb, ps_i, ps_b, err;
  if (FAILED(D3DCompile(kVideoVS, strlen(kVideoVS), nullptr, nullptr, nullptr, "main", "vs_5_0", 0, 0, &vsb, &err))) return false;
  if (FAILED(D3DCompile(kI420PS, strlen(kI420PS), nullptr, nullptr, nullptr, "main", "ps_5_0", 0, 0, &ps_i, &err))) return false;
  if (FAILED(D3DCompile(kBgraPS, strlen(kBgraPS), nullptr, nullptr, nullptr, "main", "ps_5_0", 0, 0, &ps_b, &err))) return false;

  d3d_device_->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs_);
  d3d_device_->CreatePixelShader(ps_i->GetBufferPointer(), ps_i->GetBufferSize(), nullptr, &ps_i420_);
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
  video_is_i420_ = true;
  video_w_ = frame.width;
  video_h_ = frame.height;
  has_video_ = frame.width > 0 && frame.height > 0;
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
  video_is_i420_ = false;
  video_w_ = width;
  video_h_ = height;
  has_video_ = true;
}

void Renderer::update_local_texture(ID3D11Texture2D* tex, int width, int height) {
  if (!tex || width <= 0 || height <= 0) return;
  D3D11_TEXTURE2D_DESC src_desc{};
  tex->GetDesc(&src_desc);
  if (src_desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) return;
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
  d3d_context_->CopyResource(tex_bgra_.Get(), tex);
  video_is_i420_ = false;
  video_w_ = width;
  video_h_ = height;
  has_video_ = true;
}

void Renderer::clear_video() {
  std::lock_guard<std::mutex> lock(video_gate_);
  has_video_ = false;
  has_pending_i420_ = false;
  video_w_ = video_h_ = 0;
}

void Renderer::draw_video(const D2D1_RECT_F& rect, const std::string& fit, float radius) {
  std::lock_guard<std::mutex> lock(video_gate_);
  if (!has_video_ || !vs_ || !rtv_) return;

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

  if (video_is_i420_ && srv_y_ && srv_u_ && srv_v_) {
    ID3D11ShaderResourceView* srvs[3] = {srv_y_.Get(), srv_u_.Get(), srv_v_.Get()};
    d3d_context_->PSSetShader(ps_i420_.Get(), nullptr, 0);
    d3d_context_->PSSetShaderResources(0, 3, srvs);
    d3d_context_->Draw(4, 0);
  } else if (!video_is_i420_ && srv_bgra_) {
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

IDWriteTextFormat* Renderer::get_format(float size, DWRITE_FONT_WEIGHT weight, TextAlign align, bool wrap, bool mono) {
  uint64_t key = (static_cast<uint64_t>(std::lround(size * 10.0f)) << 32) ^
                 (static_cast<uint64_t>(weight) << 16) ^
                 (static_cast<uint64_t>(align) << 4) ^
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
    fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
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
                         bool mono) {
  if (utf8.empty()) return;
  auto* fmt = get_format(size, weight, align, !single_line, mono);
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

void Renderer::draw_brand_mark(float cx, float cy, float size, const D2D1_COLOR_F& ink) {
  // Exact vector translation of BrandMark (viewBox 0 0 32 32)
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

  // Body rect x=4 y=8 w=24 h=18 rx=4
  d2d_ctx_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(ox + 4 * s, oy + 8 * s, ox + 28 * s, oy + 26 * s), 4 * s, 4 * s), brush_.Get(), sw, style.Get());
  // Antenna m11 4 l5 4 l5 -4
  d2d_ctx_->DrawLine(pt(11, 4), pt(16, 8), brush_.Get(), sw, style.Get());
  d2d_ctx_->DrawLine(pt(16, 8), pt(21, 4), brush_.Get(), sw, style.Get());
  // Legs M10 29 l2 -3 m10 3 l-2 -3
  d2d_ctx_->DrawLine(pt(10, 29), pt(12, 26), brush_.Get(), sw, style.Get());
  d2d_ctx_->DrawLine(pt(22, 29), pt(20, 26), brush_.Get(), sw, style.Get());
  // Left eye dot
  d2d_ctx_->FillEllipse(D2D1::Ellipse(pt(11.5f, 16.5f), 1.35f * s, 1.35f * s), brush_.Get());
  // Right wink arc
  Microsoft::WRL::ComPtr<ID2D1PathGeometry> geo;
  if (SUCCEEDED(d2d_factory_->CreatePathGeometry(&geo))) {
    Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
    if (SUCCEEDED(geo->Open(&sink))) {
      sink->BeginFigure(pt(19.0f, 17.0f), D2D1_FIGURE_BEGIN_HOLLOW);
      sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(pt(21.35f, 14.8f), pt(23.7f, 17.0f)));
      sink->EndFigure(D2D1_FIGURE_END_OPEN);
      sink->Close();
      d2d_ctx_->DrawGeometry(geo.Get(), brush_.Get(), sw, style.Get());
    }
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
    case Icon::Plus: line(12, 5, 12, 19); line(5, 12, 19, 12); break;
    case Icon::Close: line(6, 6, 18, 18); line(18, 6, 6, 18); break;
    case Icon::Check: line(5, 12.5f, 10, 17.5f); line(10, 17.5f, 19, 7); break;
    case Icon::Refresh:
      circ(12, 12, 7.5f);
      line(17, 4, 19, 8.5f);
      line(19, 8.5f, 14.5f, 9.5f);
      break;
    case Icon::Link:
      rrect(3, 8, 9, 8, 4);
      rrect(12, 8, 9, 8, 4);
      line(8.5f, 12, 15.5f, 12);
      break;
    case Icon::User:
      circ(12, 8.2f, 3.8f);
      line(5, 20, 7.5f, 15.5f);
      line(7.5f, 15.5f, 16.5f, 15.5f);
      line(16.5f, 15.5f, 19, 20);
      break;
    case Icon::Users:
      circ(9.5f, 8.5f, 3.2f);
      line(4, 19.5f, 6, 15.5f);
      line(6, 15.5f, 13, 15.5f);
      line(13, 15.5f, 15, 19.5f);
      circ(16.5f, 9.5f, 2.5f);
      line(16, 15.5f, 19.5f, 15.5f);
      line(19.5f, 15.5f, 21, 19.5f);
      break;
    case Icon::Lock:
      rrect(5, 10.5f, 14, 10, 2);
      d2d_ctx_->DrawEllipse(D2D1::Ellipse(pt(12, 8.5f), 4 * s, 3.5f * s), brush_.Get(), stroke);
      break;
    case Icon::Alert:
      line(12, 4, 21, 19.5f);
      line(21, 19.5f, 3, 19.5f);
      line(3, 19.5f, 12, 4);
      line(12, 10, 12, 14);
      d2d_ctx_->FillEllipse(D2D1::Ellipse(pt(12, 16.8f), 1.0f * s, 1.0f * s), brush_.Get());
      break;
    case Icon::Tv:
      rrect(3, 6.5f, 18, 12.5f, 2.5f);
      line(8, 3, 12, 6.5f);
      line(12, 6.5f, 16, 3);
      break;
    case Icon::Display:
      rrect(3, 4.5f, 18, 12.5f, 2);
      line(12, 17, 12, 20);
      line(8, 20, 16, 20);
      break;
    case Icon::Window:
      rrect(3, 5, 18, 14, 2);
      line(3, 9.5f, 21, 9.5f);
      break;
    case Icon::Share:
      rrect(3, 5, 18, 12, 2);
      line(12, 14, 12, 7.5f);
      line(9, 10.5f, 12, 7.5f);
      line(12, 7.5f, 15, 10.5f);
      line(8, 20, 16, 20);
      break;
    case Icon::Stop:
      d2d_ctx_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 5.5f * s, cy - 5.5f * s, cx + 5.5f * s, cy + 5.5f * s), 2 * s, 2 * s), brush_.Get());
      break;
    case Icon::Sliders:
      line(4, 7, 20, 7); circ(9, 7, 2);
      line(4, 12, 20, 12); circ(15, 12, 2);
      line(4, 17, 20, 17); circ(10, 17, 2);
      break;
    case Icon::Gauge:
      circ(12, 13, 8);
      line(12, 13, 16.5f, 8.5f);
      break;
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
      line(9, 6.5f, 9, 17.5f);
      line(15, 6.5f, 15, 17.5f);
      break;
    case Icon::Speaker:
      line(4, 9.5f, 8, 9.5f);
      line(8, 9.5f, 13, 5.5f);
      line(13, 5.5f, 13, 18.5f);
      line(13, 18.5f, 8, 14.5f);
      line(8, 14.5f, 4, 14.5f);
      line(4, 14.5f, 4, 9.5f);
      line(16.5f, 9, 18, 12);
      line(18, 12, 16.5f, 15);
      line(19.5f, 7, 21.5f, 12);
      line(21.5f, 12, 19.5f, 17);
      break;
    case Icon::SpeakerOff:
      line(4, 9.5f, 8, 9.5f);
      line(8, 9.5f, 13, 5.5f);
      line(13, 5.5f, 13, 18.5f);
      line(13, 18.5f, 8, 14.5f);
      line(8, 14.5f, 4, 14.5f);
      line(4, 14.5f, 4, 9.5f);
      line(16, 9, 21, 15);
      line(21, 9, 16, 15);
      break;
    case Icon::Moon:
      circ(12, 12, 7);
      line(12, 5, 16, 9);
      break;
    case Icon::Sun:
      circ(12, 12, 4);
      line(12, 3, 12, 5.5f); line(12, 18.5f, 12, 21);
      line(3, 12, 5.5f, 12); line(18.5f, 12, 21, 12);
      line(5.6f, 5.6f, 7.4f, 7.4f); line(16.6f, 16.6f, 18.4f, 18.4f);
      line(18.4f, 5.6f, 16.6f, 7.4f); line(7.4f, 16.6f, 5.6f, 18.4f);
      break;
    case Icon::Help:
      circ(12, 12, 9);
      line(9.8f, 9.5f, 12, 7.5f);
      line(12, 7.5f, 14.2f, 9.5f);
      line(14.2f, 9.5f, 12, 12.2f);
      line(12, 12.2f, 12, 13.8f);
      d2d_ctx_->FillEllipse(D2D1::Ellipse(pt(12, 16.7f), 1.0f * s, 1.0f * s), brush_.Get());
      break;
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
      rrect(3, 6, 18, 12, 2);
      break;
    case Icon::Eye:
      line(2.5f, 12, 7, 7.5f); line(7, 7.5f, 17, 7.5f); line(17, 7.5f, 21.5f, 12);
      line(21.5f, 12, 17, 16.5f); line(17, 16.5f, 7, 16.5f); line(7, 16.5f, 2.5f, 12);
      circ(12, 12, 2.8f);
      break;
    case Icon::Clock:
      circ(12, 12, 8.5f);
      line(12, 7, 12, 12);
      line(12, 12, 15.5f, 14);
      break;
    case Icon::Couch:
      rrect(4, 7, 16, 8, 3);
      rrect(2, 11, 20, 6, 2);
      line(5, 17, 5, 19.5f);
      line(19, 17, 19, 19.5f);
      break;
    case Icon::FitContain:
      rrect(3, 5, 18, 14, 2);
      rrect(7, 8, 10, 8, 1);
      break;
    case Icon::FitCover:
      rrect(3, 5, 18, 14, 2);
      line(3, 12, 21, 12);
      break;
    case Icon::FitFill:
      rrect(3, 5, 18, 14, 2);
      line(6, 8, 18, 16);
      line(18, 8, 6, 16);
      break;
    case Icon::Loader: {
      float x = std::cos(spin_rad) * 7.5f;
      float y = std::sin(spin_rad) * 7.5f;
      circ(12, 12, 7.5f);
      d2d_ctx_->FillEllipse(D2D1::Ellipse(pt(12 + x, 12 + y), 2.0f * s, 2.0f * s), brush_.Get());
      break;
    }
    case Icon::Download:
      line(12, 4, 12, 15);
      line(7.5f, 10.5f, 12, 15);
      line(12, 15, 16.5f, 10.5f);
      line(5, 19.5f, 19, 19.5f);
      break;
    case Icon::Network:
      circ(12, 5, 2.2f);
      circ(6, 18, 2.2f);
      circ(18, 18, 2.2f);
      line(12, 7.2f, 12, 12);
      line(12, 12, 6, 15.8f);
      line(12, 12, 18, 15.8f);
      break;
    case Icon::HeadphonesOff:
      circ(12, 12, 7);
      line(5, 5, 19, 19);
      break;
    default: break;
  }
}

}  // namespace piik::ui
