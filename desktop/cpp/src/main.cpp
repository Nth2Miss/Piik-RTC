#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <imm.h>
#include <shellapi.h>
#include <objbase.h>
#include <algorithm>
#include <string>
#include "core/config.hpp"
#include "core/util.hpp"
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
        SetCursor(LoadCursorW(nullptr, g_app->is_over_button() ? IDC_HAND : IDC_ARROW));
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
    case WM_IME_STARTCOMPOSITION:
      if (g_app && g_app->wants_text_input()) {
        HIMC imc = ImmGetContext(hwnd);
        if (imc) {
          RECT r = g_app->ime_caret_rect();
          COMPOSITIONFORM cf{};
          cf.dwStyle = CFS_POINT;
          cf.ptCurrentPos.x = r.left;
          cf.ptCurrentPos.y = r.bottom;
          ImmSetCompositionWindow(imc, &cf);
          ImmReleaseContext(hwnd, imc);
        }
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
      if (g_app) g_app->on_command(LOWORD(wp));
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
      else if (arg.rfind(L"--size=", 0) == 0) {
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

}  // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR lpCmdLine, int nCmdShow) {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

  auto args = parse_args(lpCmdLine);
  piik::AppConfig config;
  config.load(args.server);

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
      WS_OVERLAPPEDWINDOW,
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
    MessageBoxW(hwnd, L"无法初始化 Direct3D 11 / Direct2D 渲染引擎。", L"Piik-RTC", MB_OK | MB_ICONERROR);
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
  CoUninitialize();
  return static_cast<int>(msg.wParam);
}
