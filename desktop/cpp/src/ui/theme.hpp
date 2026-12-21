#pragma once
#include <d2d1.h>
#include <cstdint>

namespace piik::ui {

inline D2D1_COLOR_F hex(uint32_t rgb, float a = 1.0f) {
  return D2D1::ColorF(
      static_cast<float>((rgb >> 16) & 0xFF) / 255.0f,
      static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
      static_cast<float>(rgb & 0xFF) / 255.0f,
      a);
}

inline D2D1_COLOR_F mix(const D2D1_COLOR_F& a, const D2D1_COLOR_F& b, float t) {
  return D2D1::ColorF(
      a.r * t + b.r * (1.0f - t),
      a.g * t + b.g * (1.0f - t),
      a.b * t + b.b * (1.0f - t),
      a.a * t + b.a * (1.0f - t));
}

struct Theme {
  bool dark = false;
  D2D1_COLOR_F wall;
  D2D1_COLOR_F wall2;
  D2D1_COLOR_F paper;
  D2D1_COLOR_F ink;
  D2D1_COLOR_F muted;
  D2D1_COLOR_F line;
  D2D1_COLOR_F primary;
  D2D1_COLOR_F primary_ink;
  D2D1_COLOR_F action;
  D2D1_COLOR_F action_ink;
  D2D1_COLOR_F action_text;
  D2D1_COLOR_F idle;
  D2D1_COLOR_F busy;
  D2D1_COLOR_F live;
  D2D1_COLOR_F warn;
  D2D1_COLOR_F danger;
  D2D1_COLOR_F control_hover;
  D2D1_COLOR_F control_selected;
  D2D1_COLOR_F control_selected_ink;
  D2D1_COLOR_F control_edge;
  D2D1_COLOR_F surface_rim;
  D2D1_COLOR_F surface_shade;
  D2D1_COLOR_F stage;
  D2D1_COLOR_F backdrop;
  D2D1_COLOR_F dot_accent;

  static Theme light() {
    Theme t;
    t.dark = false;
    t.wall = hex(0xF3F5F8);
    t.wall2 = hex(0xE5EAF2);
    t.paper = hex(0xFFFEFB);
    t.ink = hex(0x29374A);
    t.muted = mix(t.ink, t.paper, 0.72f);
    t.line = mix(t.ink, t.paper, 0.18f);
    t.primary = hex(0x2765CE);
    t.primary_ink = hex(0xFFFFFF);
    t.action = hex(0x3478E5);
    t.action_ink = hex(0xFFFFFF);
    t.action_text = hex(0x2055B2);
    t.idle = hex(0x8EA3B8);
    t.busy = hex(0x3478E5);
    t.live = hex(0x2FA66A);
    t.warn = hex(0xD98E04);
    t.danger = hex(0xD64541);
    t.control_hover = hex(0xEEF3FF);
    t.control_selected = hex(0xE5EFFF);
    t.control_selected_ink = hex(0x214C9B);
    t.control_edge = mix(t.ink, t.paper, 0.45f);
    t.surface_rim = hex(0xFFFFFF, 0.95f);
    t.surface_shade = hex(0x24354E, 0.16f);
    t.stage = hex(0x0C1320);
    t.backdrop = hex(0x111B2C, 0.52f);
    t.dot_accent = hex(0xE77D38);
    return t;
  }

  static Theme dark_mode() {
    Theme t;
    t.dark = true;
    t.wall = hex(0x242A34);
    t.wall2 = hex(0x2C3543);
    t.paper = hex(0x354153);
    t.ink = hex(0xF6F3EB);
    t.muted = mix(t.ink, t.paper, 0.72f);
    t.line = mix(t.ink, t.paper, 0.22f);
    t.primary = hex(0xF6F3EB);
    t.primary_ink = hex(0x29374A);
    t.action = hex(0xF6F3EB);
    t.action_ink = hex(0x29374A);
    t.action_text = hex(0xF6F3EB);
    t.idle = hex(0x8EA3B8);
    t.busy = hex(0x82B1FF);
    t.live = hex(0x3FB97A);
    t.warn = hex(0xE8A33D);
    t.danger = hex(0xE25A52);
    t.control_hover = hex(0x414F67);
    t.control_selected = hex(0xF6F3EB);
    t.control_selected_ink = hex(0x29374A);
    t.control_edge = mix(t.ink, t.paper, 0.42f);
    t.surface_rim = hex(0xDEEAFF, 0.14f);
    t.surface_shade = hex(0x060C16, 0.38f);
    t.stage = hex(0x0C1320);
    t.backdrop = hex(0x0B111C, 0.65f);
    t.dot_accent = hex(0xE77D38);
    return t;
  }
};

enum class Icon {
  None,
  Link,
  User,
  Lock,
  ArrowRight,
  ArrowLeft,
  ChevronLeft,
  Plus,
  Refresh,
  Close,
  Check,
  Alert,
  Tv,
  Display,
  Window,
  Share,
  Stop,
  Sliders,
  Users,
  Gauge,
  Pencil,
  Play,
  Pause,
  Speaker,
  SpeakerOff,
  Moon,
  Sun,
  Help,
  Expand,
  Contract,
  Theater,
  Eye,
  Clock,
  Couch,
  FitContain,
  FitCover,
  FitFill,
  Loader,
  Download,
  Network,
  HeadphonesOff,
};

inline D2D1_COLOR_F avatar_color(const std::string& id) {
  static constexpr uint32_t kPalette[] = {
      0x3478E5, 0x2FA66A, 0xE77D38, 0x8B5CF6, 0xD9468F, 0x0D9488, 0xD98E04, 0x4F46E5,
  };
  uint32_t h = 2166136261u;
  for (unsigned char c : id) {
    h ^= c;
    h *= 16777619u;
  }
  return hex(kPalette[h % 8]);
}

}  // namespace piik::ui
