#pragma once
#include <d3d11.h>
#include <dxgi1_2.h>
#include <d2d1_1.h>
#include <dcomp.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <atomic>
#include <mutex>
#include <string>
#include <unordered_map>
#include "core/models.hpp"
#include "theme.hpp"

namespace piik::ui {

enum class TextAlign { Left, Center, Right };

class Renderer {
 public:
  Renderer() = default;
  ~Renderer();

  bool init(HWND hwnd, int width, int height);
  void resize(int width, int height);
  void begin_frame(const Theme& theme, bool soft_glow_bg);
  void end_frame();

  ID3D11Device* d3d_device() const { return d3d_device_.Get(); }
  ID3D11DeviceContext* d3d_context() const { return d3d_context_.Get(); }
  ID2D1DeviceContext* d2d() const { return d2d_ctx_.Get(); }
  bool uses_dcomp() const { return dcomp_active_; }

  float dpi_scale() const { return dpi_scale_; }
  float width() const { return width_dip_; }
  float height() const { return height_dip_; }
  void set_dpi(UINT dpi);

  // GPU Video rendering (called between begin_frame and end_frame or via overlay)
  void upload_remote_i420(const RawFrameI420& frame);
  void upload_local_bgra(const uint8_t* data, int stride, int width, int height);
  void update_local_texture(ID3D11Texture2D* tex, int width, int height, bool is_nv12 = false);
  void clear_video();
  bool has_video() const { return has_video_.load(std::memory_order_acquire); }
  // Draws video directly with D3D11 shader inside the given DIP rectangle (call before D2D overlay controls)
  void draw_video(const D2D1_RECT_F& rect, const std::string& fit, float radius);

  // Caching thumbnails & icons as D2D bitmaps
  ID2D1Bitmap* get_bitmap(const std::string& key, const uint8_t* bgra, int w, int h);
  void clear_bitmap_cache();

  // Direct2D UI drawing helpers (in DIPs)
  void set_clip(const D2D1_RECT_F& rect);
  void pop_clip();
  void fill_rect(const D2D1_RECT_F& r, const D2D1_COLOR_F& c);
  void fill_round(const D2D1_RECT_F& r, float radius, const D2D1_COLOR_F& c);
  void stroke_round(const D2D1_RECT_F& r, float radius, const D2D1_COLOR_F& c, float width = 1.0f);
  void draw_panel(const D2D1_RECT_F& r, float radius, const Theme& t, bool shadow = true);
  void draw_shadow_round(const D2D1_RECT_F& r, float radius, float alpha = 0.16f);
  void draw_circle(float cx, float cy, float r, const D2D1_COLOR_F& c);
  void stroke_circle(float cx, float cy, float r, const D2D1_COLOR_F& c, float width = 1.5f);
  void draw_line(float x1, float y1, float x2, float y2, const D2D1_COLOR_F& c, float width = 1.5f);

  void draw_text(const std::string& utf8,
                 const D2D1_RECT_F& rect,
                 const D2D1_COLOR_F& color,
                 float size = 14.0f,
                 DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_NORMAL,
                 TextAlign align = TextAlign::Left,
                 bool single_line = true,
                 bool ellipsis = true,
                 bool mono = false,
                 bool top_align = false);
  float measure_text_width(const std::string& utf8, float size, DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_NORMAL);

  void draw_brand_mark(float cx, float cy, float size, const D2D1_COLOR_F& ink, float anim_sec = -1.0f, bool dark = false);
  void draw_icon(Icon icon, float cx, float cy, float size, const D2D1_COLOR_F& color, float stroke = 1.9f, float spin_rad = 0.0f);
  void draw_quality_tile_glyph(float cx, float cy, int lines, bool high_fps, const D2D1_COLOR_F& color);
  void draw_tv_bezel(const D2D1_RECT_F& outer, const D2D1_RECT_F& screen, const Theme& t, bool live, bool connecting, float anim_time = 0.0f);
  void draw_stage_comic(float cx, float cy, float max_w, bool connecting, float anim_time);
  void draw_tooltip(const D2D1_RECT_F& anchor, const std::string& text, float alpha, bool below, const Theme& t);
  void fill_vertical_gradient(const D2D1_RECT_F& r, const D2D1_COLOR_F& top, const D2D1_COLOR_F& bottom, float radius = 0.0f);
  void fill_diagonal_gradient(const D2D1_RECT_F& r, const D2D1_COLOR_F& c0, const D2D1_COLOR_F& c1, float radius = 0.0f);
  void stroke_dashed_round(const D2D1_RECT_F& r, float radius, const D2D1_COLOR_F& c, float width = 1.5f);
  void draw_couch_bench(float x, float y, float w, float h, bool dark);
  void draw_pawn(float cx, float cy, const D2D1_COLOR_F& color, bool is_host, bool is_you, float lift, uint32_t seed, float anim_time);
  void push_transform(const D2D1::Matrix3x2F& m);
  void pop_transform();
  bool save_backbuffer_png(const std::wstring& path);

 private:
  bool create_video_pipeline();
  bool create_d2d_target();
  IDWriteTextFormat* get_format(float size, DWRITE_FONT_WEIGHT weight, TextAlign align, bool wrap, bool mono, bool top_align = false);
  void flush_d2d();
  void resume_d2d();

  HWND hwnd_ = nullptr;
  int width_px_ = 1280;
  int height_px_ = 860;
  float dpi_scale_ = 1.0f;
  float width_dip_ = 1280.0f;
  float height_dip_ = 860.0f;
  bool d2d_drawing_ = false;

  Microsoft::WRL::ComPtr<ID3D11Device> d3d_device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> d3d_context_;
  Microsoft::WRL::ComPtr<IDXGISwapChain1> swap_chain_;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv_;
  HMODULE dcomp_dll_ = nullptr;
  Microsoft::WRL::ComPtr<IDCompositionDevice> dcomp_device_;
  Microsoft::WRL::ComPtr<IDCompositionTarget> dcomp_target_;
  Microsoft::WRL::ComPtr<IDCompositionVisual> dcomp_visual_;
  bool dcomp_active_ = false;

  Microsoft::WRL::ComPtr<ID2D1Factory1> d2d_factory_;
  Microsoft::WRL::ComPtr<ID2D1Device> d2d_device_;
  Microsoft::WRL::ComPtr<ID2D1DeviceContext> d2d_ctx_;
  Microsoft::WRL::ComPtr<ID2D1Bitmap1> d2d_target_;
  Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
  Microsoft::WRL::ComPtr<IDWriteFactory> dwrite_;

  std::unordered_map<uint64_t, Microsoft::WRL::ComPtr<IDWriteTextFormat>> formats_;
  std::unordered_map<std::string, Microsoft::WRL::ComPtr<ID2D1Bitmap>> bitmaps_;

  // Video shader resources
  Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_i420_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_nv12_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_bgra_;
  Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
  Microsoft::WRL::ComPtr<ID3D11BlendState> blend_;

  std::mutex video_gate_;
  std::atomic<bool> has_video_{false};
  int video_mode_ = 0;  // 0=BGRA, 1=I420, 2=NV12
  int video_w_ = 0;
  int video_h_ = 0;
  RawFrameI420 pending_i420_;
  bool has_pending_i420_ = false;

  Microsoft::WRL::ComPtr<ID3D11Texture2D> tex_y_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> tex_u_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> tex_v_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv_y_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv_u_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv_v_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> tex_nv12_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv_nv12_y_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv_nv12_uv_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> tex_bgra_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv_bgra_;
};

}  // namespace piik::ui
