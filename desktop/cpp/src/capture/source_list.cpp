#include "source_list.hpp"
#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <algorithm>
#include <map>
#include <set>
#include "core/util.hpp"

namespace piik::capture {

namespace {

constexpr int kThumbW = 360;
constexpr int kThumbH = 203;

const std::set<std::string>& voice_names() {
  static const std::set<std::string> names = {
      "oopz", "kook", "kookvoice", "discord", "discordcanary", "discordptb", "discorddevelopment",
      "qq", "qqnt", "wechat", "weixin", "wechatappex", "wxwork", "yy",
      "ts3client_win64", "ts3client", "teamspeak", "mumble", "skype",
      "zoom", "voov", "wemeetapp", "feishu", "lark", "dingtalk",
      "telegram", "telegramdesktop", "slack", "whatsapp", "line",
      "teams", "ms-teams", "msteams",
  };
  return names;
}

std::string stem_from_path(const std::string& full) {
  size_t slash = full.find_last_of("\\/");
  std::string file = slash == std::string::npos ? full : full.substr(slash + 1);
  size_t dot = file.rfind('.');
  if (dot != std::string::npos) file = file.substr(0, dot);
  return file;
}

std::pair<std::string, std::string> query_process(DWORD pid) {
  std::string name, exe;
  HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (proc) {
    wchar_t buf[MAX_PATH]{};
    DWORD len = MAX_PATH;
    if (QueryFullProcessImageNameW(proc, 0, buf, &len) && len > 0) {
      exe = util::to_utf8(std::wstring(buf, len));
      name = stem_from_path(exe);
    }
    CloseHandle(proc);
  }
  return {name, exe};
}

bool capture_hbitmap_to_bgra(HBITMAP hbm, int dst_w, int dst_h, std::vector<uint8_t>& out, bool force_alpha = true) {
  BITMAPINFO bmi{};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = dst_w;
  bmi.bmiHeader.biHeight = -dst_h;  // top-down
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;
  out.resize(static_cast<size_t>(dst_w) * dst_h * 4);
  HDC dc = GetDC(nullptr);
  int rows = GetDIBits(dc, hbm, 0, static_cast<UINT>(dst_h), out.data(), &bmi, DIB_RGB_COLORS);
  ReleaseDC(nullptr, dc);
  if (rows <= 0) {
    out.clear();
    return false;
  }
  if (force_alpha) {
    for (size_t i = 3; i < out.size(); i += 4) out[i] = 255;
  }
  return true;
}

bool capture_window_thumb(HWND hwnd, std::vector<uint8_t>& out, int& out_w, int& out_h) {
  RECT rc{};
  if (!GetWindowRect(hwnd, &rc)) return false;
  int w = rc.right - rc.left;
  int h = rc.bottom - rc.top;
  if (w <= 1 || h <= 1) return false;

  HDC screen_dc = GetDC(nullptr);
  HDC src_dc = CreateCompatibleDC(screen_dc);
  HDC dst_dc = CreateCompatibleDC(screen_dc);
  HBITMAP src_bmp = CreateCompatibleBitmap(screen_dc, w, h);
  HBITMAP dst_bmp = CreateCompatibleBitmap(screen_dc, kThumbW, kThumbH);
  HGDIOBJ old_src = SelectObject(src_dc, src_bmp);
  HGDIOBJ old_dst = SelectObject(dst_dc, dst_bmp);

  BOOL ok = PrintWindow(hwnd, src_dc, 0x00000002 /* PW_RENDERFULLCONTENT */);
  if (!ok) {
    ok = BitBlt(src_dc, 0, 0, w, h, screen_dc, rc.left, rc.top, SRCCOPY);
  }
  if (ok) {
    SetStretchBltMode(dst_dc, HALFTONE);
    SetBrushOrgEx(dst_dc, 0, 0, nullptr);
    StretchBlt(dst_dc, 0, 0, kThumbW, kThumbH, src_dc, 0, 0, w, h, SRCCOPY);
    if (capture_hbitmap_to_bgra(dst_bmp, kThumbW, kThumbH, out, true)) {
      out_w = kThumbW;
      out_h = kThumbH;
    } else {
      ok = FALSE;
    }
  }

  SelectObject(src_dc, old_src);
  SelectObject(dst_dc, old_dst);
  DeleteObject(src_bmp);
  DeleteObject(dst_bmp);
  DeleteDC(src_dc);
  DeleteDC(dst_dc);
  ReleaseDC(nullptr, screen_dc);
  return ok != FALSE;
}

bool capture_monitor_thumb(const RECT& rc, std::vector<uint8_t>& out, int& out_w, int& out_h) {
  int w = rc.right - rc.left;
  int h = rc.bottom - rc.top;
  if (w <= 1 || h <= 1) return false;

  HDC screen_dc = GetDC(nullptr);
  HDC dst_dc = CreateCompatibleDC(screen_dc);
  HBITMAP dst_bmp = CreateCompatibleBitmap(screen_dc, kThumbW, kThumbH);
  HGDIOBJ old_dst = SelectObject(dst_dc, dst_bmp);

  SetStretchBltMode(dst_dc, HALFTONE);
  SetBrushOrgEx(dst_dc, 0, 0, nullptr);
  BOOL ok = StretchBlt(dst_dc, 0, 0, kThumbW, kThumbH, screen_dc, rc.left, rc.top, w, h, SRCCOPY);
  if (ok && capture_hbitmap_to_bgra(dst_bmp, kThumbW, kThumbH, out, true)) {
    out_w = kThumbW;
    out_h = kThumbH;
  } else {
    ok = FALSE;
  }

  SelectObject(dst_dc, old_dst);
  DeleteObject(dst_bmp);
  DeleteDC(dst_dc);
  ReleaseDC(nullptr, screen_dc);
  return ok != FALSE;
}

bool extract_window_icon(HWND hwnd, const std::string& exe, std::vector<uint8_t>& out, int& out_w, int& out_h) {
  HICON hicon = nullptr;
  bool owned = false;
  if (!exe.empty()) {
    SHFILEINFOW sfi{};
    if (SHGetFileInfoW(util::to_wide(exe).c_str(), 0, &sfi, sizeof(sfi), SHGFI_ICON | SHGFI_SMALLICON)) {
      hicon = sfi.hIcon;
      owned = true;
    }
  }
  if (!hicon && hwnd) {
    hicon = reinterpret_cast<HICON>(SendMessageW(hwnd, WM_GETICON, ICON_SMALL2, 0));
    if (!hicon) hicon = reinterpret_cast<HICON>(SendMessageW(hwnd, WM_GETICON, ICON_SMALL, 0));
    if (!hicon) hicon = reinterpret_cast<HICON>(GetClassLongPtrW(hwnd, GCLP_HICONSM));
    if (!hicon) hicon = reinterpret_cast<HICON>(GetClassLongPtrW(hwnd, GCLP_HICON));
  }
  if (!hicon) return false;

  constexpr int kSz = 24;
  BITMAPINFO bmi{};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = kSz;
  bmi.bmiHeader.biHeight = -kSz;
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;

  void* bits = nullptr;
  HDC dc = CreateCompatibleDC(nullptr);
  HBITMAP bmp = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
  bool ok = false;
  if (bmp && bits) {
    HGDIOBJ old = SelectObject(dc, bmp);
    std::memset(bits, 0, kSz * kSz * 4);
    if (DrawIconEx(dc, 0, 0, hicon, kSz, kSz, 0, nullptr, DI_NORMAL)) {
      out.assign(static_cast<uint8_t*>(bits), static_cast<uint8_t*>(bits) + kSz * kSz * 4);
      // Ensure opaque fallback if driver drew RGB with zero alpha
      bool any_alpha = false;
      for (size_t i = 3; i < out.size(); i += 4) if (out[i] != 0) { any_alpha = true; break; }
      if (!any_alpha) {
        for (size_t i = 0; i < out.size(); i += 4) {
          if (out[i] || out[i + 1] || out[i + 2]) out[i + 3] = 255;
        }
      }
      out_w = kSz;
      out_h = kSz;
      ok = true;
    }
    SelectObject(dc, old);
    DeleteObject(bmp);
  }
  DeleteDC(dc);
  if (owned) DestroyIcon(hicon);
  return ok;
}

bool is_cloaked(HWND hwnd) {
  DWORD cloaked = 0;
  return SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0;
}

struct EnumCtx {
  HWND exclude;
  DWORD self_pid;
  SourceListResult* result;
  std::map<DWORD, DesktopAppInfo> apps;
};

BOOL CALLBACK enum_windows_proc(HWND hwnd, LPARAM lparam) {
  auto* ctx = reinterpret_cast<EnumCtx*>(lparam);
  if (!IsWindowVisible(hwnd) || hwnd == ctx->exclude) return TRUE;
  if (is_cloaked(hwnd)) return TRUE;

  LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
  if (ex & WS_EX_TOOLWINDOW) return TRUE;

  int len = GetWindowTextLengthW(hwnd);
  if (len <= 0) return TRUE;
  std::wstring title_w(static_cast<size_t>(len) + 1, L'\0');
  GetWindowTextW(hwnd, title_w.data(), len + 1);
  std::string title = util::trim(util::to_utf8(title_w.c_str()));
  if (title.empty()) return TRUE;

  DWORD pid = 0;
  GetWindowThreadProcessId(hwnd, &pid);
  if (pid == 0 || pid == ctx->self_pid) return TRUE;

  bool minimized = IsIconic(hwnd) != FALSE;
  if (!minimized) {
    RECT rc{};
    if (!GetWindowRect(hwnd, &rc) || (rc.right - rc.left) < 100 || (rc.bottom - rc.top) < 60) return TRUE;
  }

  // Skip system shell windows
  wchar_t cls[64]{};
  GetClassNameW(hwnd, cls, 64);
  if (wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0 ||
      wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Windows.UI.Core.CoreWindow") == 0) {
    return TRUE;
  }

  auto [app_name, exe] = query_process(pid);
  bool voice = SourceList::is_voice_name(app_name);

  DesktopSource src;
  src.id = "window:" + std::to_string(reinterpret_cast<uintptr_t>(hwnd));
  src.kind = "window";
  src.name = title;
  src.hwnd = hwnd;
  src.pid = pid;
  src.app_name = app_name;
  src.voice = voice;
  src.minimized = minimized;
  if (!minimized) capture_window_thumb(hwnd, src.thumb_bgra, src.thumb_w, src.thumb_h);
  extract_window_icon(hwnd, exe, src.icon_bgra, src.icon_w, src.icon_h);
  ctx->result->sources.push_back(std::move(src));

  auto& info = ctx->apps[pid];
  info.pid = pid;
  if (info.name.empty()) info.name = app_name.empty() ? title : app_name;
  if (info.exe.empty()) info.exe = exe;
  if (info.title.empty()) info.title = title;
  info.voice = voice;
  info.windows++;
  return TRUE;
}

struct MonitorCtx {
  SourceListResult* result;
  int index = 0;
};

BOOL CALLBACK enum_monitors_proc(HMONITOR monitor, HDC, LPRECT, LPARAM lparam) {
  auto* ctx = reinterpret_cast<MonitorCtx*>(lparam);
  MONITORINFOEXW mi{};
  mi.cbSize = sizeof(mi);
  if (!GetMonitorInfoW(monitor, &mi)) return TRUE;

  DesktopSource src;
  src.id = "screen:" + std::to_string(ctx->index);
  src.kind = "screen";
  src.name = t("capture.displayN", {{"index", std::to_string(ctx->index + 1)}});
  src.screen_index = ctx->index;
  src.bounds = mi.rcMonitor;
  capture_monitor_thumb(mi.rcMonitor, src.thumb_bgra, src.thumb_w, src.thumb_h);
  ctx->result->sources.push_back(std::move(src));
  ctx->index++;
  return TRUE;
}

}  // namespace

bool SourceList::is_voice_name(const std::string& exe_stem) {
  if (exe_stem.empty()) return false;
  return voice_names().count(util::to_lower(exe_stem)) > 0;
}

SourceListResult SourceList::enumerate(HWND exclude_hwnd) {
  SourceListResult res;
  res.process_loopback_supported = util::os_build_number() >= 19041;

  EnumCtx wctx{exclude_hwnd, GetCurrentProcessId(), &res, {}};
  EnumWindows(enum_windows_proc, reinterpret_cast<LPARAM>(&wctx));

  for (auto& [pid, app] : wctx.apps) {
    res.apps.push_back(std::move(app));
  }
  std::sort(res.apps.begin(), res.apps.end(), [](const DesktopAppInfo& a, const DesktopAppInfo& b) {
    if (a.voice != b.voice) return a.voice > b.voice;
    return a.name < b.name;
  });

  MonitorCtx mctx{&res, 0};
  EnumDisplayMonitors(nullptr, nullptr, enum_monitors_proc, reinterpret_cast<LPARAM>(&mctx));
  return res;
}

}  // namespace piik::capture
