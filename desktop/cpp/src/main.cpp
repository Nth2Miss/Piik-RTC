#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <objbase.h>
#include <algorithm>
#include <string>
#include <thread>
#include <vector>
#include "core/config.hpp"
#include "core/util.hpp"
#include "rtc/native_runtime.hpp"
#include "ui/app_ui.hpp"

namespace {

piik::ui::AppUI* g_app = nullptr;
constexpr UINT_PTR kTickTimerId = 1;

void apply_dwm_dark_titlebar(HWND hwnd, bool dark) {
  BOOL val = dark ? TRUE : FALSE;
  // DWMWA_USE_IMMERSIVE_DARK_MODE = 20
  DwmSetWindowAttribute(hwnd, 20, &val, sizeof(val));
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_GETMINMAXINFO: {
      auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
      if (mmi) {
        float scale = std::max(1.0f, static_cast<float>(GetDpiForWindow(hwnd)) / 96.0f);
        mmi->ptMinTrackSize.x = static_cast<LONG>(900 * scale);
        mmi->ptMinTrackSize.y = static_cast<LONG>(620 * scale);
      }
      return 0;
    }
    case WM_SIZE:
      if (g_app && wp != SIZE_MINIMIZED) {
        g_app->resize(LOWORD(lp), HIWORD(lp));
      } else if (g_app && wp == SIZE_MINIMIZED) {
        g_app->reposition_native_input();
      }
      return 0;
    case WM_DPICHANGED: {
      if (g_app) {
        g_app->set_dpi(HIWORD(wp));
        auto* prc = reinterpret_cast<RECT*>(lp);
        if (prc) SetWindowPos(hwnd, nullptr, prc->left, prc->top, prc->right - prc->left, prc->bottom - prc->top, SWP_NOZORDER | SWP_NOACTIVATE);
      }
      return 0;
    }
    case WM_TIMER:
      if (wp == kTickTimerId && g_app) {
        g_app->tick();
        if (g_app->is_dirty() && !IsIconic(hwnd)) {
          g_app->render();
        }
      }
      return 0;
    case WM_PAINT: {
      PAINTSTRUCT ps{};
      BeginPaint(hwnd, &ps);
      if (g_app && !IsIconic(hwnd)) g_app->render();
      EndPaint(hwnd, &ps);
      return 0;
    }
    case WM_SETCURSOR:
      if (g_app && LOWORD(lp) == HTCLIENT) {
        LPCWSTR cursor = g_app->is_over_input() ? IDC_IBEAM : (g_app->is_over_button() ? IDC_HAND : IDC_ARROW);
        SetCursor(LoadCursorW(nullptr, cursor));
        return TRUE;
      }
      break;
    case WM_ERASEBKGND:
      return 1;
    case WM_MOUSEMOVE:
      if (g_app) {
        float scale = static_cast<float>(GetDpiForWindow(hwnd)) / 96.0f;
        g_app->on_mouse_move(GET_X_LPARAM(lp) / scale, GET_Y_LPARAM(lp) / scale);
      }
      return 0;
    case WM_LBUTTONDOWN:
      if (g_app) {
        SetCapture(hwnd);
        float scale = static_cast<float>(GetDpiForWindow(hwnd)) / 96.0f;
        g_app->on_mouse_down(GET_X_LPARAM(lp) / scale, GET_Y_LPARAM(lp) / scale);
      }
      return 0;
    case WM_LBUTTONUP:
      if (g_app) {
        ReleaseCapture();
        float scale = static_cast<float>(GetDpiForWindow(hwnd)) / 96.0f;
        g_app->on_mouse_up(GET_X_LPARAM(lp) / scale, GET_Y_LPARAM(lp) / scale);
      }
      return 0;
    case WM_MOUSEWHEEL:
      if (g_app) {
        float delta = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wp)) / WHEEL_DELTA;
        g_app->on_mouse_wheel(delta);
      }
      return 0;
    case WM_ACTIVATE:
      if (g_app) g_app->on_main_activated(wp, reinterpret_cast<HWND>(lp));
      break;
    case WM_SETFOCUS:
      if (g_app) g_app->on_main_focus();
      return 0;
    case WM_MOVE:
      if (g_app) g_app->reposition_native_input();
      break;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
      if (g_app) {
        LRESULT res = g_app->on_ctlcolor_edit(reinterpret_cast<HDC>(wp), reinterpret_cast<HWND>(lp));
        if (res != 0) return res;
      }
      break;
    case WM_CHAR:
      if (g_app) g_app->on_char(static_cast<wchar_t>(wp));
      return 0;
    case WM_KEYDOWN:
      if (g_app) g_app->on_key_down(wp);
      return 0;
    case WM_CONTEXTMENU:
      if (g_app) {
        int x = GET_X_LPARAM(lp);
        int y = GET_Y_LPARAM(lp);
        if (x == -1 && y == -1) {
          RECT rc{};
          GetWindowRect(hwnd, &rc);
          x = rc.left + 80;
          y = rc.top + 80;
        }
        g_app->on_context_menu(x, y);
      }
      return 0;
    case WM_COMMAND:
      if (g_app) {
        if (lp != 0 && HIWORD(wp) == EN_CHANGE) {
          g_app->on_native_edit_change(reinterpret_cast<HWND>(lp));
          return 0;
        }
        g_app->on_command(LOWORD(wp));
      }
      return 0;
    case WM_CLOSE:
      if (g_app) {
        g_app->save_window_bounds();
        g_app->shutdown();
      }
      DestroyWindow(hwnd);
      return 0;
    case WM_DESTROY:
      KillTimer(hwnd, kTickTimerId);
      PostQuitMessage(0);
      return 0;
    default:
      break;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

struct CmdArgs {
  std::wstring server;
  std::wstring demo_view;
  std::wstring screenshot;
  std::wstring lang;
  DWORD restart_after = 0;
  std::wstring delete_old;
  int width = 0;
  int height = 0;
};

CmdArgs parse_args(LPWSTR) {
  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  CmdArgs out;
  if (argv) {
    for (int i = 1; i < argc; ++i) {
      std::wstring arg = argv[i];
      if (arg.rfind(L"--server=", 0) == 0) out.server = arg.substr(9);
      else if (arg.rfind(L"--demo-view=", 0) == 0) out.demo_view = arg.substr(12);
      else if (arg.rfind(L"--screenshot=", 0) == 0) out.screenshot = arg.substr(13);
      else if (arg.rfind(L"--lang=", 0) == 0) out.lang = arg.substr(7);
      else if (arg.rfind(L"--restart-after=", 0) == 0) out.restart_after = static_cast<DWORD>(_wtoi(arg.substr(16).c_str()));
      else if (arg.rfind(L"--delete-old=", 0) == 0) {
        out.delete_old = arg.substr(13);
        if (out.delete_old.size() >= 2 && out.delete_old.front() == L'"' && out.delete_old.back() == L'"') {
          out.delete_old = out.delete_old.substr(1, out.delete_old.size() - 2);
        }
      } else if (arg.rfind(L"--size=", 0) == 0) {
        std::wstring sz = arg.substr(7);
        size_t xp = sz.find(L'x');
        if (xp != std::wstring::npos) {
          out.width = _wtoi(sz.substr(0, xp).c_str());
          out.height = _wtoi(sz.substr(xp + 1).c_str());
        }
      }
    }
    LocalFree(argv);
  }
  return out;
}

void wait_for_previous_process(DWORD pid) {
  if (pid == 0 || pid == GetCurrentProcessId()) return;
  HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
  if (!h) return;
  WaitForSingleObject(h, 120000);
  CloseHandle(h);
}

void schedule_delete_old_exe(const std::wstring& old_path) {
  if (old_path.empty()) return;
  std::wstring self = piik::util::exe_path();
  wchar_t fa[MAX_PATH]{}, fb[MAX_PATH]{};
  GetFullPathNameW(old_path.c_str(), MAX_PATH, fa, nullptr);
  GetFullPathNameW(self.c_str(), MAX_PATH, fb, nullptr);
  if (_wcsicmp(fa, fb) == 0) return;

  std::thread([path = std::wstring(fa)] {
    for (int attempt = 0; attempt < 40; ++attempt) {
      if (!piik::util::file_exists(path)) return;
      if (DeleteFileW(path.c_str())) {
        piik::util::log_write("updater removed old exe: " + piik::util::to_utf8(path));
        return;
      }
      Sleep(250);
    }
    piik::util::log_write("updater could not remove old exe: " + piik::util::to_utf8(path));
  }).detach();
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR lpCmdLine, int nCmdShow) {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

  auto args = parse_args(lpCmdLine);
  if (args.restart_after > 0) wait_for_previous_process(args.restart_after);

  HANDLE single_mutex = nullptr;
  bool headless_inspect = !args.demo_view.empty() || !args.screenshot.empty();
  if (!headless_inspect) {
    single_mutex = CreateMutexW(nullptr, TRUE, L"PiikRTC.SingleInstance");
    if (single_mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
      // Wait briefly in case old instance is finishing shutdown during self-update
      DWORD wait = WaitForSingleObject(single_mutex, args.restart_after > 0 ? 5000 : 150);
      if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
        CloseHandle(single_mutex);
        CoUninitialize();
        return 0;
      }
    }
  }
  schedule_delete_old_exe(args.delete_old);
  if (args.screenshot.empty() && args.demo_view.empty()) {
    std::thread([] { piik::rtc::NativeRuntime::cleanup_stale_caches(); }).detach();
  }

  piik::AppConfig config;
  config.load(args.server);
  if (args.lang == L"en" || args.lang == L"zh") {
    config.lang = piik::util::to_utf8(args.lang);
    piik::set_english(config.lang == "en");
  }

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.style = CS_HREDRAW | CS_VREDRAW;
  wc.lpfnWndProc = wnd_proc;
  wc.hInstance = hInst;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(101));
  wc.hIconSm = LoadIconW(hInst, MAKEINTRESOURCEW(101));
  wc.lpszClassName = L"PiikRtcNativeWindow";
  RegisterClassExW(&wc);

  int w = args.width > 0 ? args.width : std::max(980, config.width);
  int h = args.height > 0 ? args.height : std::max(640, config.height);
  int x = config.x;
  int y = config.y;
  if (x == -2147483647 || y == -2147483647) {
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    x = work.left + std::max(0, static_cast<int>(work.right - work.left - w) / 2);
    y = work.top + std::max(0, static_cast<int>(work.bottom - work.top - h) / 2);
  }

  HWND hwnd = CreateWindowExW(
      0, wc.lpszClassName, L"Piik-RTC",
      WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
      x, y, w, h,
      nullptr, nullptr, hInst, nullptr);
  if (!hwnd) {
    CoUninitialize();
    return 1;
  }

  apply_dwm_dark_titlebar(hwnd, config.dark_theme);

  piik::ui::AppUI app(hwnd, config);
  g_app = &app;

  RECT rc{};
  GetClientRect(hwnd, &rc);
  if (!app.init(rc.right - rc.left, rc.bottom - rc.top, !args.demo_view.empty())) {
    MessageBoxW(hwnd,
                piik::is_english() ? L"Failed to initialize Direct3D 11 / Direct2D renderer."
                                   : L"无法初始化 Direct3D 11 / Direct2D 渲染引擎。",
                L"Piik-RTC", MB_OK | MB_ICONERROR);
    g_app = nullptr;
    DestroyWindow(hwnd);
    CoUninitialize();
    return 1;
  }

  if (!args.demo_view.empty()) {
    app.load_demo_view(piik::util::to_utf8(args.demo_view));
  }

  ShowWindow(hwnd, nCmdShow);
  UpdateWindow(hwnd);

  if (!args.screenshot.empty()) {
    app.save_screenshot(args.screenshot);
    g_app = nullptr;
    DestroyWindow(hwnd);
    CoUninitialize();
    return 0;
  }

  SetTimer(hwnd, kTickTimerId, 8, nullptr);

  MSG msg{};
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }

  g_app = nullptr;
  if (single_mutex) {
    ReleaseMutex(single_mutex);
    CloseHandle(single_mutex);
  }
  CoUninitialize();
  return static_cast<int>(msg.wParam);
}
