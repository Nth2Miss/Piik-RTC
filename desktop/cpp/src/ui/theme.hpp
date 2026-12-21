#pragma once
#include <d2d1.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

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
  D2D1_COLOR_F action_deep;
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
    t.muted = mix(t.ink, t.paper, 0.75f);
    t.line = mix(t.ink, t.paper, 0.20f);
    t.primary = hex(0x2765CE);
    t.primary_ink = hex(0xFFFFFF);
    t.action = hex(0x3478E5);
    t.action_deep = hex(0x2765CE);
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
    t.control_edge = mix(t.ink, t.paper, 0.57f);
    t.surface_rim = hex(0xFFFFFF, 0.95f);
    t.surface_shade = hex(0x24354E, 0.18f);
    t.stage = hex(0x17191C);
    t.backdrop = hex(0x111B2C, 0.53f);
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
    t.muted = mix(t.ink, t.paper, 0.75f);
    t.line = mix(t.ink, t.paper, 0.20f);
    t.primary = hex(0x2765CE);
    t.primary_ink = hex(0xFFFFFF);
    t.action = hex(0xF6F3EB);
    t.action_deep = hex(0xF6F3EB);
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
    t.control_edge = mix(t.ink, t.paper, 0.48f);
    t.surface_rim = hex(0xDEEAFF, 0.12f);
    t.surface_shade = hex(0x060C16, 0.38f);
    t.stage = hex(0x141517);
    t.backdrop = hex(0x0B111C, 0.65f);
    t.dot_accent = hex(0xE77D38);
    return t;
  }

  static Theme lerp(const Theme& a, const Theme& b, float t) {
    if (t <= 0.001f) return a;
    if (t >= 0.999f) return b;
    Theme r;
    r.dark = t >= 0.5f;
    r.wall = mix(b.wall, a.wall, t);
    r.wall2 = mix(b.wall2, a.wall2, t);
    r.paper = mix(b.paper, a.paper, t);
    r.ink = mix(b.ink, a.ink, t);
    r.muted = mix(b.muted, a.muted, t);
    r.line = mix(b.line, a.line, t);
    r.primary = mix(b.primary, a.primary, t);
    r.primary_ink = mix(b.primary_ink, a.primary_ink, t);
    r.action = mix(b.action, a.action, t);
    r.action_deep = mix(b.action_deep, a.action_deep, t);
    r.action_ink = mix(b.action_ink, a.action_ink, t);
    r.action_text = mix(b.action_text, a.action_text, t);
    r.idle = mix(b.idle, a.idle, t);
    r.busy = mix(b.busy, a.busy, t);
    r.live = mix(b.live, a.live, t);
    r.warn = mix(b.warn, a.warn, t);
    r.danger = mix(b.danger, a.danger, t);
    r.control_hover = mix(b.control_hover, a.control_hover, t);
    r.control_selected = mix(b.control_selected, a.control_selected, t);
    r.control_selected_ink = mix(b.control_selected_ink, a.control_selected_ink, t);
    r.control_edge = mix(b.control_edge, a.control_edge, t);
    r.surface_rim = mix(b.surface_rim, a.surface_rim, t);
    r.surface_shade = mix(b.surface_shade, a.surface_shade, t);
    r.stage = mix(b.stage, a.stage, t);
    r.backdrop = mix(b.backdrop, a.backdrop, t);
    r.dot_accent = mix(b.dot_accent, a.dot_accent, t);
    return r;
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
  ChevronDown,
  Plus,
  Refresh,
  Close,
  Check,
  Alert,
  Tv,
  RoomTv,
  Display,
  Window,
  Share,
  SwitchSource,
  Pip,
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
  TheaterExit,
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
  GitHub,
};

// Exact port of Piik's identityHash(identity) + participantColor(identity) (OKLCH -> sRGB).
inline uint32_t identity_hash(const std::string& utf8) {
  uint32_t seed = 2166136261u;
  size_t i = 0;
  while (i < utf8.size()) {
    uint32_t cp = 0;
    unsigned char b0 = static_cast<unsigned char>(utf8[i]);
    if (b0 < 0x80) {
      cp = b0;
      i += 1;
    } else if ((b0 & 0xE0) == 0xC0 && i + 1 < utf8.size()) {
      cp = ((b0 & 0x1Fu) << 6) | (static_cast<unsigned char>(utf8[i + 1]) & 0x3Fu);
      i += 2;
    } else if ((b0 & 0xF0) == 0xE0 && i + 2 < utf8.size()) {
      cp = ((b0 & 0x0Fu) << 12) |
           ((static_cast<unsigned char>(utf8[i + 1]) & 0x3Fu) << 6) |
           (static_cast<unsigned char>(utf8[i + 2]) & 0x3Fu);
      i += 3;
    } else if ((b0 & 0xF8) == 0xF0 && i + 3 < utf8.size()) {
      cp = ((b0 & 0x07u) << 18) |
           ((static_cast<unsigned char>(utf8[i + 1]) & 0x3Fu) << 12) |
           ((static_cast<unsigned char>(utf8[i + 2]) & 0x3Fu) << 6) |
           (static_cast<unsigned char>(utf8[i + 3]) & 0x3Fu);
      i += 4;
    } else {
      cp = b0;
      i += 1;
    }
    // JS `for (const char of identity) char.charCodeAt(0)` uses high surrogate for >0xFFFF
    uint32_t code = cp <= 0xFFFF ? cp : (0xD800u + ((cp - 0x10000u) >> 10));
    seed = (seed ^ code) * 16777619u;
  }
  return seed;
}

inline D2D1_COLOR_F participant_color(const std::string& identity) {
  uint32_t seed = identity_hash(identity);
  seed = (seed ^ (seed >> 16)) * 0x85ebca6bu;
  seed = (seed ^ (seed >> 13)) * 0xc2b2ae35u;
  seed = seed ^ (seed >> 16);

  double hue_deg = std::fmod(140.0 + static_cast<double>(seed & 0xFFFFu) / 65535.0 * 250.0, 360.0);
  double L = 0.59 + static_cast<double>((seed >> 16) & 255u) / 255.0 * 0.18;
  double C = 0.11 + static_cast<double>(seed >> 24) / 255.0 * 0.08;
  double h = hue_deg * 3.14159265358979323846 / 180.0;
  double a = C * std::cos(h);
  double b = C * std::sin(h);

  double l_ = L + 0.3963377774 * a + 0.2158037573 * b;
  double m_ = L - 0.1055613458 * a - 0.0638541728 * b;
  double s_ = L - 0.0894841775 * a - 1.2914855480 * b;

  double l = l_ * l_ * l_;
  double m = m_ * m_ * m_;
  double s = s_ * s_ * s_;

  auto to_srgb = [](double lin) -> float {
    double c = std::clamp(lin, 0.0, 1.0);
    double v = c <= 0.0031308 ? 12.92 * c : 1.055 * std::pow(c, 1.0 / 2.4) - 0.055;
    return static_cast<float>(std::clamp(v, 0.0, 1.0));
  };

  float r = to_srgb(+4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s);
  float g = to_srgb(-1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s);
  float bl = to_srgb(-0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s);
  return D2D1::ColorF(r, g, bl, 1.0f);
}

inline D2D1_COLOR_F avatar_color(const std::string& id) {
  return participant_color(id);
}

}  // namespace piik::ui
